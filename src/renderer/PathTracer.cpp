#include "renderer/PathTracer.h"

#include "convert/Process.h"
#include "renderer/VertexPacking.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace mcrt {

namespace {
std::vector<uint32_t> readSpirv(const std::string& path) {
  std::ifstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary | std::ios::ate);
  if (!f) return {};
  size_t size = size_t(f.tellg());
  std::vector<uint32_t> code(size / 4);
  f.seekg(0);
  f.read(reinterpret_cast<char*>(code.data()), std::streamsize(size));
  return code;
}

VkDescriptorSetLayout makeLayout(VkDevice dev, const std::vector<VkDescriptorSetLayoutBinding>& b) {
  VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  ci.bindingCount = uint32_t(b.size());
  ci.pBindings = b.data();
  VkDescriptorSetLayout l;
  VK_CHECK(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &l));
  return l;
}

VkPipelineLayout makePipeLayout(VkDevice dev, VkDescriptorSetLayout set, uint32_t pushSize) {
  VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize};
  VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  ci.setLayoutCount = 1;
  ci.pSetLayouts = &set;
  ci.pushConstantRangeCount = pushSize ? 1 : 0;
  ci.pPushConstantRanges = &pcr;
  VkPipelineLayout l;
  VK_CHECK(vkCreatePipelineLayout(dev, &ci, nullptr, &l));
  return l;
}

VkDescriptorSetLayoutBinding bind(uint32_t i, VkDescriptorType t, uint32_t count = 1) {
  return {i, t, count, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
}

// Sets de bloom por target: 3 prefiltros (uno por fuente) + bajadas + subidas
constexpr uint32_t kBloomSets = 3 + 2 * (BLOOM_LEVELS - 1);

constexpr VkImageUsageFlags kStorage =
    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
}  // namespace

VkPipeline PathTracer::createComputePipeline(const std::string& spvPath, VkPipelineLayout layout, bool curvedWorld,
                                             bool renderPasses) {
  auto code = readSpirv(spvPath);
  if (code.empty()) return VK_NULL_HANDLE;
  VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  smci.codeSize = code.size() * 4;
  smci.pCode = code.data();
  VkShaderModule mod;
  VK_CHECK(vkCreateShaderModule(ctx_->device, &smci, nullptr, &mod));
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
  ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  ci.stage.module = mod;
  ci.stage.pName = "main";
  // constant_id 0 (kCurvedWorld) y 1 (kRenderPasses) de pathtrace.glsl: los shaders que no los declaran los ignoran
  const VkBool32 values[2] = {curvedWorld ? VK_TRUE : VK_FALSE, renderPasses ? VK_TRUE : VK_FALSE};
  const VkSpecializationMapEntry entries[2] = {{0, 0, sizeof(VkBool32)}, {1, sizeof(VkBool32), sizeof(VkBool32)}};
  const VkSpecializationInfo spec{2, entries, sizeof(values), values};
  if (curvedWorld || renderPasses) ci.stage.pSpecializationInfo = &spec;
  ci.layout = layout;
  VkPipeline pipe;
  VK_CHECK(vkCreateComputePipelines(ctx_->device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe));
  vkDestroyShaderModule(ctx_->device, mod, nullptr);
  return pipe;
}

void PathTracer::buildCurvePipelines() {
  // En paralelo: el driver compila cada pipeline en su hilo (el tiempo total es el del más lento)
  struct Job { VkPipeline* out; const char* file; };
  std::vector<Job> jobs = {{&traceCurvePipe_, "/pathtrace.comp.spv"},
                           {&restirCurvePipes_[0], "/restir_initial.comp.spv"},
                           {&restirCurvePipes_[1], "/restir_temporal.comp.spv"}};
  if (sharcPipe_) {
    jobs.push_back({&sharcCurvePipe_, "/pathtrace_sharc.comp.spv"});
    jobs.push_back({&sharcUpdateCurvePipe_, "/sharc_update.comp.spv"});
  }
  std::vector<std::future<VkPipeline>> fs;
  for (const Job& j : jobs)
    fs.push_back(std::async(std::launch::async, [this, f = shaderDir_ + j.file] {
      return createComputePipeline(f, tracePipeLayout_, true);
    }));
  bool ok = true;
  for (size_t i = 0; i < jobs.size(); ++i) {
    *jobs[i].out = fs[i].get();
    ok = ok && *jobs[i].out != VK_NULL_HANDLE;
  }
  if (!ok) {
    for (const Job& j : jobs) {
      if (*j.out) vkDestroyPipeline(ctx_->device, *j.out, nullptr);
      *j.out = VK_NULL_HANDLE;
    }
    std::fprintf(stderr, "[mcrt] mundo esférico: no se pudieron crear sus pipelines\n");
  }
  curveState_ = ok ? 2 : 3;
}

bool PathTracer::pollCurvePipelines(bool wanted) {
  if (!wanted || curveUsable_) return false;
  int st = curveState_.load();
  if (st == 0) {
    curveState_ = 1;
    curveJob_ = std::async(std::launch::async, [this] { buildCurvePipelines(); });
    return false;
  }
  if (st == 2 || st == 3) {
    if (curveJob_.valid()) curveJob_.get();
    curveUsable_ = st == 2;
    return curveUsable_;
  }
  return false;
}

void PathTracer::preparePassPipelines() {
  if (passJob_.valid() || !tracePipe_) return;
  passJob_ = std::async(std::launch::async, [this] {
    std::future<VkPipeline> sharc;  // los dos a la vez: el driver compila cada uno en su hilo
    if (sharcPipe_)
      sharc = std::async(std::launch::async, [this] {
        return createComputePipeline(shaderDir_ + "/pathtrace_sharc.comp.spv", tracePipeLayout_, false, true);
      });
    passPipes_[0] = createComputePipeline(shaderDir_ + "/pathtrace.comp.spv", tracePipeLayout_, false, true);
    if (sharc.valid()) passPipes_[1] = sharc.get();
  });
}

void PathTracer::waitCurvePipelines() {
  pollCurvePipelines(true);
  if (curveJob_.valid()) curveJob_.wait();
  pollCurvePipelines(true);
}

std::string PathTracer::curveStatus() const {
  switch (curveState_.load()) {
    case 0: return "sin usar";
    case 1: return "compilando sus shaders (solo la primera vez, puede tardar 1-2 min): mientras, la vista es plana";
    case 2: return curveUsable_ ? "activo" : "listo";
    default: return "no se pudieron crear sus pipelines: la vista sale plana";
  }
}

bool PathTracer::init(VulkanContext& ctx, const std::string& shaderDir, std::string& error) {
  ctx_ = &ctx;
  shaderDir_ = shaderDir;
  VkDevice dev = ctx.device;

  traceLayout_ = makeLayout(dev, {
      bind(0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR),
      bind(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), bind(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
      bind(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), bind(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
      bind(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
      bind(7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_TEXTURES),
      bind(8, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),
      bind(9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), bind(10, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
      bind(11, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), bind(12, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
      bind(13, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), bind(14, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
      bind(15, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
      bind(16, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER), bind(17, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
      bind(18, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), bind(19, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)});
  postLayout_ = makeLayout(dev, {bind(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER), bind(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                                 bind(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)});
  bloomLayout_ = makeLayout(dev, {bind(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER), bind(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                                  bind(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)});
  packLayout_ = makeLayout(dev, {bind(0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), bind(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                                 bind(2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), bind(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
                                 bind(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), bind(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)});
  tracePipeLayout_ = makePipeLayout(dev, traceLayout_, sizeof(uint32_t));  // fila inicial de la franja
  postPipeLayout_ = makePipeLayout(dev, postLayout_, sizeof(gpu::PostParams));
  bloomPipeLayout_ = makePipeLayout(dev, bloomLayout_, sizeof(gpu::BloomParams));
  packPipeLayout_ = makePipeLayout(dev, packLayout_, sizeof(glm::mat4) + sizeof(glm::uvec2));

  tracePipe_ = createComputePipeline(shaderDir + "/pathtrace.comp.spv", tracePipeLayout_);
  postPipe_ = createComputePipeline(shaderDir + "/post.comp.spv", postPipeLayout_);
  bloomPipe_ = createComputePipeline(shaderDir + "/bloom.comp.spv", bloomPipeLayout_);
  packPipe_ = createComputePipeline(shaderDir + "/optix_pack.comp.spv", packPipeLayout_);
  restirPipes_[0] = createComputePipeline(shaderDir + "/restir_initial.comp.spv", tracePipeLayout_);
  restirPipes_[1] = createComputePipeline(shaderDir + "/restir_temporal.comp.spv", tracePipeLayout_);
  restirPipes_[2] = createComputePipeline(shaderDir + "/restir_spatial.comp.spv", tracePipeLayout_);
  if (!tracePipe_ || !postPipe_ || !bloomPipe_ || !packPipe_ || !restirPipes_[0] || !restirPipes_[1] || !restirPipes_[2]) {
    error = "No se encontraron los shaders SPIR-V en " + shaderDir + " (¿se compiló el target mcrt_shaders?)";
    return false;
  }

  // SHaRC: solo si se compiló (existen sus SPIR-V) y la GPU tiene atomics de 64 bits y float16
  {
    std::error_code ec;
    bool built = std::filesystem::exists(u8path(shaderDir + "/sharc_update.comp.spv"), ec);
    if (!built) {
      sharcStatus_ = "no incluida en esta compilación (MCRT_WITH_SHARC=OFF)";
    } else if (!ctx.sharcFeatures) {
      sharcStatus_ = "la GPU no soporta atomics de 64 bits / float16 en buffers";
    } else {
      sharcPipe_ = createComputePipeline(shaderDir + "/pathtrace_sharc.comp.spv", tracePipeLayout_);
      sharcUpdatePipe_ = createComputePipeline(shaderDir + "/sharc_update.comp.spv", tracePipeLayout_);
      sharcResolvePipe_ = createComputePipeline(shaderDir + "/sharc_resolve.comp.spv", tracePipeLayout_);
      if (!sharcPipe_ || !sharcUpdatePipe_ || !sharcResolvePipe_) {
        for (VkPipeline* pp : {&sharcPipe_, &sharcUpdatePipe_, &sharcResolvePipe_}) {
          if (*pp) vkDestroyPipeline(dev, *pp, nullptr);
          *pp = VK_NULL_HANDLE;
        }
        sharcStatus_ = "no se pudieron crear sus pipelines";
      } else {
        // 2^22 vóxeles x 40 bytes = 160 MiB (valor base que recomienda NVIDIA)
        sharcCapacity_ = 1u << 22;
        const VkBufferUsageFlags u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        AllocTag tag(AllocCategory::Passes);  // caché SHaRC
        sharcHash_ = createBuffer(ctx, VkDeviceSize(sharcCapacity_) * 8, u, MemoryUsage::GpuOnly);
        sharcAccum_ = createBuffer(ctx, VkDeviceSize(sharcCapacity_) * 16, u, MemoryUsage::GpuOnly);
        sharcResolved_ = createBuffer(ctx, VkDeviceSize(sharcCapacity_) * 16, u, MemoryUsage::GpuOnly);
        sharcNeedsClear_ = true;
        sharcStatus_ = "disponible (" + std::to_string(sharcCapacity_ >> 20) + " M vóxeles, 160 MiB)";
      }
    }
  }

  const uint32_t maxTargets = 8;
  VkDescriptorPoolSize sizes[] = {
      {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, maxTargets},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, maxTargets * 12},
      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxTargets * (MAX_TEXTURES + 8 + 2 * kBloomSets)},
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, maxTargets},
      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, maxTargets * (14 + kBloomSets)}};
  VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
  pci.maxSets = maxTargets * (5 + kBloomSets);
  pci.poolSizeCount = uint32_t(std::size(sizes));
  pci.pPoolSizes = sizes;
  VK_CHECK(vkCreateDescriptorPool(dev, &pci, nullptr, &pool_));

  VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  // PARA CLAUDE (ray cones + BC7, 2026-12-20): mag NEAREST conserva el pixel art de cerca;
  // min LINEAR + mips + anisotropía filtran de lejos según los gradientes manuales del shader
  // (textureGrad). Antes era NEAREST con maxLod 0: aliasing a distancia y lecturas del atlas
  // completo sin coherencia. El atlas ahora va en BC7 con mips (Resources.cpp).
  sci.magFilter = VK_FILTER_NEAREST;
  sci.minFilter = VK_FILTER_LINEAR;
  sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  sci.anisotropyEnable = ctx.samplerAnisotropy ? VK_TRUE : VK_FALSE;
  sci.maxAnisotropy = std::min(16.0f, ctx.props.limits.maxSamplerAnisotropy);
  sci.maxLod = VK_LOD_CLAMP_NONE;
  VK_CHECK(vkCreateSampler(dev, &sci, nullptr, &nearestSampler_));
  sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
  sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sci.anisotropyEnable = VK_FALSE;
  sci.maxLod = 0.0f;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  VK_CHECK(vkCreateSampler(dev, &sci, nullptr, &linearSampler_));
  sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;  // HDRI: envuelve en longitud, recorta en latitud
  VK_CHECK(vkCreateSampler(dev, &sci, nullptr, &envSampler_));
  setEnvironment(nullptr);

  VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
  qci.queryCount = 8;  // por buffer de franja (2): par de la franja (4s+0..1) y de los pases previos (4s+2..3)
  VK_CHECK(vkCreateQueryPool(dev, &qci, nullptr, &queryPool_));
  timestampPeriod_ = ctx.props.limits.timestampPeriod;

  return true;
}

void PathTracer::destroy() {
  if (!ctx_) return;
  if (curveJob_.valid()) curveJob_.wait();  // no destruir nada mientras se compilan los del mundo esférico
  if (passJob_.valid()) passJob_.wait();
  VkDevice dev = ctx_->device;
  vkDeviceWaitIdle(dev);
  clearScene();
  destroyEnvironment();
  vkDestroySampler(dev, envSampler_, nullptr);
  destroyBuffer(*ctx_, probeBuffer_);
  vkDestroyQueryPool(dev, queryPool_, nullptr);
  vkDestroySampler(dev, nearestSampler_, nullptr);
  vkDestroySampler(dev, linearSampler_, nullptr);
  vkDestroyDescriptorPool(dev, pool_, nullptr);
  for (auto p : {tracePipe_, postPipe_, bloomPipe_, packPipe_, restirPipes_[0], restirPipes_[1], restirPipes_[2], sharcPipe_,
                 sharcUpdatePipe_, sharcResolvePipe_, traceCurvePipe_, sharcCurvePipe_, sharcUpdateCurvePipe_,
                 restirCurvePipes_[0], restirCurvePipes_[1], probePipe_, probeCurvePipe_, passPipes_[0], passPipes_[1],
                 passPipes_[2], passPipes_[3]})
    if (p) vkDestroyPipeline(dev, p, nullptr);
  for (Buffer* b : {&sharcHash_, &sharcAccum_, &sharcResolved_}) destroyBuffer(*ctx_, *b);
  for (auto l : {tracePipeLayout_, postPipeLayout_, bloomPipeLayout_, packPipeLayout_}) vkDestroyPipelineLayout(dev, l, nullptr);
  for (auto l : {traceLayout_, postLayout_, bloomLayout_, packLayout_}) vkDestroyDescriptorSetLayout(dev, l, nullptr);
  ctx_ = nullptr;
}

// ---------------------------------------------------------------------------
void PathTracer::clearScene() {
  if (!ctx_) return;
  vkDeviceWaitIdle(ctx_->device);
  accel_.destroy(*ctx_);
  for (Buffer* b : {&vertices_, &indices_, &triMaterial_, &materials_, &lights_, &tileRects_}) destroyBuffer(*ctx_, *b);
  for (auto& t : textures_) destroyImage(*ctx_, t);
  textures_.clear();
  sceneLoaded_ = false;
  ++sceneVersion_;
  sharcNeedsClear_ = true;
}

void PathTracer::destroyEnvironment() {
  destroyImage(*ctx_, envImage_);
  for (Buffer* b : {&envMarginal_, &envConditional_, &envPdf_}) destroyBuffer(*ctx_, *b);
  envLoaded_ = false;
}

void PathTracer::setEnvironment(const EnvironmentData* env) {
  AllocTag tag(AllocCategory::Environment);
  vkDeviceWaitIdle(ctx_->device);
  destroyEnvironment();
  const VkBufferUsageFlags u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  if (env && env->width && env->height) {
    envImage_ = createImage2D(*ctx_, env->width, env->height, VK_FORMAT_R32G32B32A32_SFLOAT,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VkDeviceSize size = VkDeviceSize(env->rgba.size()) * sizeof(float);
    Buffer staging = createBuffer(*ctx_, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::CpuToGpu);
    std::memcpy(staging.mapped, env->rgba.data(), size_t(size));
    VkCommandBuffer cmd = ctx_->beginOneTime();
    transition(cmd, envImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {env->width, env->height, 1};
    vkCmdCopyBufferToImage(cmd, staging.buffer, envImage_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    transition(cmd, envImage_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    ctx_->endOneTime(cmd);
    destroyBuffer(*ctx_, staging);
    envMarginal_ = createDeviceBuffer(*ctx_, env->marginalCdf.data(), env->marginalCdf.size() * sizeof(float), u);
    envConditional_ = createDeviceBuffer(*ctx_, env->conditionalCdf.data(), env->conditionalCdf.size() * sizeof(float), u);
    envPdf_ = createDeviceBuffer(*ctx_, env->pdfUV.data(), env->pdfUV.size() * sizeof(float), u);
    envDist_ = {float(env->distW), float(env->distH)};
    envLoaded_ = true;
  } else {
    const float black[4] = {0, 0, 0, 1};
    envImage_ = createImage2D(*ctx_, 1, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Buffer staging = createBuffer(*ctx_, sizeof(black), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::CpuToGpu);
    std::memcpy(staging.mapped, black, sizeof(black));
    VkCommandBuffer cmd = ctx_->beginOneTime();
    transition(cmd, envImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {1, 1, 1};
    vkCmdCopyBufferToImage(cmd, staging.buffer, envImage_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    transition(cmd, envImage_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    ctx_->endOneTime(cmd);
    destroyBuffer(*ctx_, staging);
    const float cdf[2] = {0.0f, 1.0f}, pdf[1] = {1.0f};
    envMarginal_ = createDeviceBuffer(*ctx_, cdf, sizeof(cdf), u);
    envConditional_ = createDeviceBuffer(*ctx_, cdf, sizeof(cdf), u);
    envPdf_ = createDeviceBuffer(*ctx_, pdf, sizeof(pdf), u);
    envDist_ = {1.0f, 1.0f};
  }
  ++sceneVersion_;  // reescribe descriptores y reinicia la acumulación
  sharcNeedsClear_ = true;
}

uint64_t PathTracer::estimateSceneBytes(const SceneData& s) {
  uint64_t texBytes = 0;
  // BC7+mips (1 B/px) solo en color HD; vanilla y mapas de datos van RGBA8+mips (4 B/px)
  for (auto& t : s.textures)
    texBytes += uint64_t(t.width) * t.height * ((t.srgb && t.tileTexels > 16) ? 4 : 16) / 3;
  return uint64_t(s.vertices.size()) * sizeof(gpu::PackedVertex) + uint64_t(s.indices.size()) * 4 +
         uint64_t(s.triMaterial.size()) * 4 + texBytes +
         SceneAccel::estimateBytes(s.triangleCount(), uint32_t(s.vertices.size()));
}

bool PathTracer::setScene(const SceneData& s, std::string& error, uint64_t reserveBytes) {
  clearScene();
  auto gb = [](uint64_t b) { char buf[32]; std::snprintf(buf, sizeof(buf), "%.1f GB", double(b) / 1e9); return std::string(buf); };
  // Posiciones en enteros de 1/2^k bloque (vértices de 12 bytes)
  const int posBits = packedPositionBits(s.vertices);
  if (posBits < 0) {
    error = "La escena es demasiado grande para las posiciones de 22 bits (más de 131072 bloques desde el centro).";
    return false;
  }
  const float posScale = std::ldexp(1.0f, posBits);
  // Comprobación previa de VRAM (si el driver informa del presupuesto): mejor un aviso claro que
  // quedarse sin memoria a mitad de la subida.
  uint64_t texBytes = 0;
  // BC7+mips (1 B/px) solo en color HD; vanilla y mapas de datos van RGBA8+mips (4 B/px)
  for (auto& t : s.textures)
    texBytes += uint64_t(t.width) * t.height * ((t.srgb && t.tileTexels > 16) ? 4 : 16) / 3;
  const uint64_t need = estimateSceneBytes(s);
  const uint64_t avail = ctx_->freeDeviceMemory();
  std::printf("[escena] %u triángulos: ~%s de VRAM necesarios%s%s; posiciones a 1/%d de bloque\n", s.triangleCount(),
              gb(need).c_str(), reserveBytes ? (" + " + gb(reserveBytes) + " para la imagen").c_str() : "",
              avail ? (", " + gb(avail) + " libres").c_str() : "", 1 << posBits);
  if (avail && need + reserveBytes > avail) {
    error = "La escena no cabe en la VRAM: necesita ~" + gb(need) +
            (reserveBytes ? " (+" + gb(reserveBytes) + " para la imagen a la resolución mínima)" : std::string()) +
            " y hay " + gb(avail) + " libres (" + std::to_string(s.triangleCount() / 1000000) +
            " M triángulos). Reduce la zona o el rango de altura.";
    return false;
  }
  const uint64_t usageBefore = ctx_->deviceMemoryUsage();
  VkThrowScope throwOnFailure;
  try {
    const VkBufferUsageFlags geomUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    AllocTag geomTag(AllocCategory::Geometry);
    vertices_ = createDeviceBufferFilled(*ctx_, s.vertices.size() * sizeof(gpu::PackedVertex), sizeof(gpu::PackedVertex),
                                         geomUsage, [&](uint8_t* dst, VkDeviceSize off, VkDeviceSize n) {
                                           auto* out = reinterpret_cast<gpu::PackedVertex*>(dst);
                                           const size_t first = size_t(off / sizeof(gpu::PackedVertex));
                                           const size_t count = size_t(n / sizeof(gpu::PackedVertex));
                                           for (size_t i = 0; i < count; ++i) out[i] = packVertex(s.vertices[first + i], posScale);
                                         });
    indices_ = createDeviceBuffer(*ctx_, s.indices.data(), s.indices.size() * sizeof(uint32_t), geomUsage);
    triMaterial_ = createDeviceBuffer(*ctx_, s.triMaterial.data(), s.triMaterial.size() * sizeof(uint32_t),
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    materials_ = createDeviceBuffer(*ctx_, s.materials.data(), s.materials.size() * sizeof(gpu::Material),
                                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    lights_ = createDeviceBuffer(*ctx_, s.lights.empty() ? nullptr : s.lights.data(),
                                 s.lights.size() * sizeof(gpu::LightTri), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    tileRects_ = createDeviceBuffer(*ctx_, s.tileRects.empty() ? nullptr : s.tileRects.data(),
                                    s.tileRects.size() * sizeof(glm::vec4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    { AllocTag texTag(AllocCategory::Textures);
      // Atlas con mips; BC7 solo en color HD, vanilla RGBA8 (la llave de cierre va
      // fuera del comentario: dentro, el bloque quedaba abierto y el catch de abajo
      // no emparejaba con su try)
      for (auto& t : s.textures)
        // PARA CLAUDE (brillo PBR, 2026-12-21): BC7 solo para color. Los mapas de datos
        // LabPBR (_n/_s, srgb=false) llevan centinelas (alfa _s 255 = sin emisión,
        // verde >= 230 = metal) que un bloque BC7 mezcla con el fondo a 0 del atlas:
        // emisión fantasma en todo bloque. Crudos con mips, el texel exacto es exacto.
        textures_.push_back(createTextureRGBA8(*ctx_, t.rgba.data(), t.width, t.height, t.srgb, t.srgb, t.tileTexels));
    }
    accel_.build(*ctx_, s.vertices, s.indices, posScale, s.triangleCount(), s.opaqueTriCount);
  } catch (const VkError& e) {
    vkDeviceWaitIdle(ctx_->device);
    clearScene();
    error = std::string("Sin memoria de GPU al subir la escena (") + e.what() + "). Necesita ~" + gb(need) +
            "; reduce la zona o el rango de altura.";
    return false;
  }
  lightCount_ = uint32_t(s.lights.size());
  posScale_ = 1.0f / posScale;
  {  // Desglose real (MB) para calibrar estimateBytes y ver qué ocupa la VRAM
    const double tris = std::max(1.0, double(s.triangleCount()));
    auto mb = [](uint64_t b) { return double(b) / double(1 << 20); };
    const uint64_t usageAfter = ctx_->deviceMemoryUsage();
    std::printf("[escena] VRAM: vértices %.0f MB (%.1f B/tri), índices %.0f MB, material %.0f MB, texturas %.0f MB, "
                "%zu BLAS compactados %.0f MB (%.1f B/tri; estimado %.1f), pico de construcción %.0f MB (+%.0f MB de entradas en RAM); "
                "uso del proceso %+.0f MB (%.1f B/tri)\n",
                mb(vertices_.size), double(vertices_.size) / tris, mb(indices_.size), mb(triMaterial_.size), mb(texBytes),
                accel_.blas.size(), mb(accel_.blasBytes), double(accel_.blasBytes) / tris,
                double(SceneAccel::estimateBytes(s.triangleCount(), 0) -
                       std::min<uint64_t>(s.triangleCount(), SceneAccel::kTrisPerBlas) * 96) / tris,
                mb(accel_.buildPeakBytes), mb(accel_.buildInputBytes), usageAfter >= usageBefore ? mb(usageAfter - usageBefore) : -mb(usageBefore - usageAfter),
                usageAfter >= usageBefore ? double(usageAfter - usageBefore) / tris : 0.0);
  }

  sceneCopyLite_ = SceneData{};
  sceneCopyLite_.boundsMin = s.boundsMin;
  sceneCopyLite_.boundsMax = s.boundsMax;
  sceneCopyLite_.sourcePath = s.sourcePath;
  sceneCopyLite_.blockCount = s.blockCount;
  sceneCopyLite_.texelsPerBlock = s.texelsPerBlock;
  sceneCopyLite_.packSummary = s.packSummary;
  sceneCopyLite_.emissiveBlockCount = s.emissiveBlockCount;
  sceneCopyLite_.materialNames = s.materialNames;
  sceneCopyLite_.tileNames = s.tileNames;
  sceneCopyLite_.opaqueTriCount = s.opaqueTriCount;
  sceneCopyLite_.lights.resize(s.lights.size());
  sceneCopyLite_.indices.resize(s.indices.size());  // solo para contar triángulos (sin datos útiles)
  sceneLoaded_ = true;
  ++sceneVersion_;
  sharcNeedsClear_ = true;
  return true;
}

// ---------------------------------------------------------------------------
namespace {
// Imágenes de un RenderTarget: una sola lista para crearlas, destruirlas y estimar su tamaño.
struct TargetImage {
  Image RenderTarget::*member;
  VkFormat format;
  uint32_t bytesPerPixel;
  bool     outputSized;   // tamaño de salida (si no, tamaño de render)
  bool     readBack;      // se copia a CPU (PNG)
  AllocCategory category = AllocCategory::Passes;  // nerd statistics
};
constexpr TargetImage kTargetImages[] = {
    {&RenderTarget::accum, VK_FORMAT_R32G32B32A32_SFLOAT, 16, false, false, AllocCategory::Accumulation},
    {&RenderTarget::color, VK_FORMAT_R16G16B16A16_SFLOAT, 8, false, false},
    {&RenderTarget::albedo, VK_FORMAT_R16G16B16A16_SFLOAT, 8, false, false},
    {&RenderTarget::normal, VK_FORMAT_R16G16B16A16_SFLOAT, 8, false, false},
    {&RenderTarget::depth, VK_FORMAT_R32_SFLOAT, 4, false, false},
    {&RenderTarget::motion, VK_FORMAT_R16G16_SFLOAT, 4, false, false},
    {&RenderTarget::specAlbedo, VK_FORMAT_R16G16B16A16_SFLOAT, 8, false, false},
    {&RenderTarget::dlssOut, VK_FORMAT_R16G16B16A16_SFLOAT, 8, true, false, AllocCategory::Denoiser},
    {&RenderTarget::optixOut, VK_FORMAT_R32G32B32A32_SFLOAT, 16, false, false, AllocCategory::Denoiser},
    {&RenderTarget::ldr, VK_FORMAT_R16G16B16A16_SFLOAT, 8, true, true},  // final tonemapeado en half: el 8 bits con dither se hace en CPU al exportar
};
constexpr VkDeviceSize kRestirBytesPerPixel = 32;  // Reservoir / GSurface en pathtrace.glsl
constexpr VkFormat kBloomFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr uint64_t kBloomBytesPerPixel = 8;

// Tamaño del nivel i de bloom (0 = mitad de la salida), mínimo 1x1
VkExtent2D bloomExtent(VkExtent2D out, int level) {
  return {std::max(1u, out.width >> (level + 1)), std::max(1u, out.height >> (level + 1))};
}
uint64_t bloomBytes(VkExtent2D out) {
  uint64_t b = 0;
  for (int i = 0; i < BLOOM_LEVELS; ++i) {
    VkExtent2D e = bloomExtent(out, i);
    b += uint64_t(e.width) * e.height * kBloomBytesPerPixel * (i < BLOOM_LEVELS - 1 ? 2 : 1);  // bajada + subida
  }
  return b;
}

// Buffers de ReSTIR que existen en cada modo, en el orden en que se reservan
std::vector<Buffer*> restirBuffers(RenderTarget& t, RestirMemory m) {
  switch (m) {
    case RestirMemory::Full: return {&t.resInit, &t.resTemporal, &t.resFinal[0], &t.resFinal[1], &t.gsurf[0], &t.gsurf[1]};
    case RestirMemory::Reduced: return {&t.resInit, &t.resFinal[0], &t.gsurf[0]};
    case RestirMemory::Off: return {};
  }
  return {};
}
}  // namespace

namespace {
std::vector<Image*> bloomImages(RenderTarget& t) {
  std::vector<Image*> v;
  for (int i = 0; i < BLOOM_LEVELS; ++i) v.push_back(&t.bloomDown[i]);
  for (int i = 0; i < BLOOM_LEVELS - 1; ++i) v.push_back(&t.bloomUp[i]);
  return v;
}
}  // namespace

uint32_t restirBufferCount(RestirMemory m) {
  RenderTarget t;
  return uint32_t(restirBuffers(t, m).size());
}

uint64_t PathTracer::estimateTargetBytes(VkExtent2D rs, VkExtent2D os, RestirMemory restir) {
  const uint64_t renderPx = uint64_t(std::max(1u, rs.width)) * std::max(1u, rs.height);
  const uint64_t outputPx = uint64_t(os.width) * os.height;
  uint64_t bytes = sizeof(gpu::FrameUniforms);
  for (const TargetImage& ti : kTargetImages) bytes += (ti.outputSized ? outputPx : renderPx) * ti.bytesPerPixel;
  return bytes + renderPx * kRestirBytesPerPixel * restirBufferCount(restir) + bloomBytes(os);
}

void PathTracer::createTarget(RenderTarget& t, VkExtent2D rs, VkExtent2D os, RestirMemory restir) {
  destroyTarget(t);
  rs.width = std::max(1u, rs.width);
  rs.height = std::max(1u, rs.height);
  t.renderSize = rs;
  t.outputSize = os;
  t.restirMemory = restir;
  try {
    for (const TargetImage& ti : kTargetImages) {
      const VkExtent2D e = ti.outputSized ? os : rs;
      const VkImageUsageFlags usage = ti.readBack ? VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : kStorage;
      AllocTag tag(ti.category);
      t.*ti.member = createImage2D(*ctx_, e.width, e.height, ti.format, usage);
    }
    AllocTag passTag(AllocCategory::Passes);  // bloom + ReSTIR (uniforms es host, no cuenta)
    for (int i = 0; i < BLOOM_LEVELS; ++i) {
      const VkExtent2D e = bloomExtent(os, i);
      t.bloomDown[i] = createImage2D(*ctx_, e.width, e.height, kBloomFormat, kStorage);
      if (i < BLOOM_LEVELS - 1) t.bloomUp[i] = createImage2D(*ctx_, e.width, e.height, kBloomFormat, kStorage);
    }
    t.uniforms = createBuffer(*ctx_, sizeof(gpu::FrameUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, MemoryUsage::CpuToGpu);
    const VkDeviceSize n = VkDeviceSize(rs.width) * rs.height * kRestirBytesPerPixel;
    const VkBufferUsageFlags u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    for (Buffer* b : restirBuffers(t, restir)) *b = createBuffer(*ctx_, n, u, MemoryUsage::GpuOnly);
    t.restirParity = 0;
    t.restirHistory = false;
    t.hasPrevCam = false;

    VkCommandBuffer cmd = ctx_->beginOneTime();
    for (const TargetImage& ti : kTargetImages) {
      Image& img = t.*ti.member;
      transition(cmd, img, VK_IMAGE_LAYOUT_GENERAL);
      if (!ti.readBack) {
        VkClearColorValue zero{};
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, img.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
      }
    }
    for (Image* img : bloomImages(t)) {
      transition(cmd, *img, VK_IMAGE_LAYOUT_GENERAL);
      VkClearColorValue zero{};
      VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdClearColorImage(cmd, img->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    }
    ctx_->endOneTime(cmd);

    VkDescriptorSetLayout layouts[5] = {traceLayout_, postLayout_, postLayout_, postLayout_, packLayout_};
    VkDescriptorSet sets[5];
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 5;
    ai.pSetLayouts = layouts;
    VK_CHECK(vkAllocateDescriptorSets(ctx_->device, &ai, sets));
    t.traceSet = sets[0];
    t.postSets[0] = sets[1];
    t.postSets[1] = sets[2];
    t.postSets[2] = sets[3];
    t.packSet = sets[4];

    std::vector<VkDescriptorSetLayout> bl(kBloomSets, bloomLayout_);
    std::vector<VkDescriptorSet> bs(kBloomSets);
    ai.descriptorSetCount = kBloomSets;
    ai.pSetLayouts = bl.data();
    VK_CHECK(vkAllocateDescriptorSets(ctx_->device, &ai, bs.data()));
    for (int i = 0; i < 3; ++i) t.bloomPrefilterSets[i] = bs[i];
    for (int i = 0; i < BLOOM_LEVELS - 1; ++i) {
      t.bloomDownSets[i] = bs[3 + i];
      t.bloomUpSets[i] = bs[3 + BLOOM_LEVELS - 1 + i];
    }
  } catch (...) {
    // Sin target a medias: lo reservado hasta el fallo se libera aquí
    destroyTarget(t);
    t = RenderTarget{};
    throw;
  }

  // Sets de post: entrada (acumulada / DLSS / OptiX) + bloom -> salida LDR.
  // Sets de bloom: fuente (sampler) -> destino (storage) [+ base (sampler) en las subidas].
  auto writeSet = [&](VkDescriptorSet set, const Image& in, const Image& out, const Image& extra) {
    VkDescriptorImageInfo a{linearSampler_, in.view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo b{VK_NULL_HANDLE, out.view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo c{linearSampler_, extra.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    w[0].dstSet = w[1].dstSet = w[2].dstSet = set;
    w[0].dstBinding = 0; w[0].descriptorCount = 1; w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[0].pImageInfo = &a;
    w[1].dstBinding = 1; w[1].descriptorCount = 1; w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; w[1].pImageInfo = &b;
    w[2].dstBinding = 2; w[2].descriptorCount = 1; w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[2].pImageInfo = &c;
    vkUpdateDescriptorSets(ctx_->device, 3, w, 0, nullptr);
  };
  Image* inputs[3] = {&t.accum, &t.dlssOut, &t.optixOut};
  for (int i = 0; i < 3; ++i) {
    writeSet(t.postSets[i], *inputs[i], t.ldr, t.bloomUp[0]);
    writeSet(t.bloomPrefilterSets[i], *inputs[i], t.bloomDown[0], t.bloomDown[BLOOM_MEAN_LEVEL]);  // base = media local
  }
  for (int i = 0; i < BLOOM_LEVELS - 1; ++i) {
    writeSet(t.bloomDownSets[i], t.bloomDown[i], t.bloomDown[i + 1], t.bloomDown[i + 1]);  // base sin uso
    // subida i: (subida i+1, o la última bajada) -> subida i, mezclada con la bajada i
    const Image& from = i + 1 < BLOOM_LEVELS - 1 ? t.bloomUp[i + 1] : t.bloomDown[BLOOM_LEVELS - 1];
    writeSet(t.bloomUpSets[i], from, t.bloomUp[i], t.bloomDown[i]);
  }
  t.sceneVersion = 0;
  t.accumulated = 0;
  t.frameIndex = 0;
}

void PathTracer::destroyTarget(RenderTarget& t) {
  if (!t.valid() || !ctx_) return;
  vkDeviceWaitIdle(ctx_->device);
  VkDescriptorSet sets[5] = {t.traceSet, t.postSets[0], t.postSets[1], t.postSets[2], t.packSet};
  if (t.traceSet) vkFreeDescriptorSets(ctx_->device, pool_, 5, sets);
  if (t.bloomPrefilterSets[0]) {
    std::vector<VkDescriptorSet> bs(t.bloomPrefilterSets, t.bloomPrefilterSets + 3);
    bs.insert(bs.end(), t.bloomDownSets, t.bloomDownSets + BLOOM_LEVELS - 1);
    bs.insert(bs.end(), t.bloomUpSets, t.bloomUpSets + BLOOM_LEVELS - 1);
    vkFreeDescriptorSets(ctx_->device, pool_, uint32_t(bs.size()), bs.data());
  }
  for (const TargetImage& ti : kTargetImages) destroyImage(*ctx_, t.*ti.member);
  for (Image* img : bloomImages(t)) destroyImage(*ctx_, *img);
  destroyBuffer(*ctx_, t.uniforms);
  destroyBuffer(*ctx_, t.passes);
  for (Buffer* b : restirBuffers(t, RestirMemory::Full)) destroyBuffer(*ctx_, *b);  // los no reservados están vacíos
  t = RenderTarget{};
}

void PathTracer::writeTraceDescriptors(RenderTarget& t) {
  VkWriteDescriptorSetAccelerationStructureKHR asw{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
  asw.accelerationStructureCount = 1;
  asw.pAccelerationStructures = &accel_.tlas.handle;
  VkDescriptorBufferInfo bufs[5] = {{vertices_.buffer, 0, VK_WHOLE_SIZE}, {indices_.buffer, 0, VK_WHOLE_SIZE},
                                    {triMaterial_.buffer, 0, VK_WHOLE_SIZE}, {materials_.buffer, 0, VK_WHOLE_SIZE},
                                    {lights_.buffer, 0, VK_WHOLE_SIZE}};
  VkDescriptorImageInfo texInfos[MAX_TEXTURES];
  for (uint32_t i = 0; i < MAX_TEXTURES; ++i)
    texInfos[i] = {nearestSampler_, textures_[std::min<size_t>(i, textures_.size() - 1)].view,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorBufferInfo ubo{t.uniforms.buffer, 0, sizeof(gpu::FrameUniforms)};
  Image* imgs[7] = {&t.accum, &t.color, &t.albedo, &t.normal, &t.depth, &t.motion, &t.specAlbedo};
  VkDescriptorImageInfo imgInfos[7];
  for (int i = 0; i < 7; ++i) imgInfos[i] = {VK_NULL_HANDLE, imgs[i]->view, VK_IMAGE_LAYOUT_GENERAL};

  std::vector<VkWriteDescriptorSet> w;
  auto add = [&](uint32_t binding, VkDescriptorType type, uint32_t count) -> VkWriteDescriptorSet& {
    VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    x.dstSet = t.traceSet;
    x.dstBinding = binding;
    x.descriptorCount = count;
    x.descriptorType = type;
    w.push_back(x);
    return w.back();
  };
  add(0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1).pNext = &asw;
  for (uint32_t i = 0; i < 5; ++i) add(1 + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1).pBufferInfo = &bufs[i];
  add(7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_TEXTURES).pImageInfo = texInfos;
  add(8, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1).pBufferInfo = &ubo;
  for (uint32_t i = 0; i < 7; ++i) add(9 + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1).pImageInfo = &imgInfos[i];
  VkDescriptorImageInfo envInfo{envSampler_, envImage_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorBufferInfo envBufs[3] = {{envMarginal_.buffer, 0, VK_WHOLE_SIZE}, {envConditional_.buffer, 0, VK_WHOLE_SIZE},
                                       {envPdf_.buffer, 0, VK_WHOLE_SIZE}};
  add(16, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1).pImageInfo = &envInfo;
  for (uint32_t i = 0; i < 3; ++i) add(17 + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1).pBufferInfo = &envBufs[i];
  vkUpdateDescriptorSets(ctx_->device, uint32_t(w.size()), w.data(), 0, nullptr);
  t.sceneVersion = sceneVersion_;
}

// ---------------------------------------------------------------------------
void PathTracer::recordTrace(VkCommandBuffer cmd, RenderTarget& t, gpu::FrameUniforms fu) {
  if (!sceneLoaded_) return;
  recordTraceBegin(cmd, t, fu);
  recordTraceRows(cmd, t, 0, t.renderSize.height);
  finishTrace(t);
}

void PathTracer::recordTraceRows(VkCommandBuffer cmd, RenderTarget& t, uint32_t row0, uint32_t rows, bool barrierAfter) {
  if (!traceInProgressValid(t) || rows == 0) return;
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, t.slicePipe);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tracePipeLayout_, 0, 1, &t.traceSet, 0, nullptr);
  vkCmdPushConstants(cmd, tracePipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t), &row0);
  vkCmdDispatch(cmd, (t.renderSize.width + 7) / 8, (rows + 7) / 8, 1);
  if (barrierAfter) memoryBarrier(cmd);
}

void PathTracer::finishTrace(RenderTarget& t) {
  if (t.slicePipe == VK_NULL_HANDLE) return;
  if (t.sliceRestir) {
    t.restirParity ^= 1u;  // los reservorios finales de este frame son la historia del siguiente
    t.restirHistory = true;
  } else {
    t.restirHistory = false;
  }
  t.hasPrevCam = true;
  ++t.frameIndex;
  if (t.sliceAccumulate) t.accumulated += t.sliceSpp;
  else t.accumulated = t.sliceSpp;
  t.slicePipe = VK_NULL_HANDLE;
}

void PathTracer::recordTraceBegin(VkCommandBuffer cmd, RenderTarget& t, gpu::FrameUniforms fu) {
  t.slicePipe = VK_NULL_HANDLE;
  if (!sceneLoaded_) return;
  if (t.sceneVersion != sceneVersion_) {
    writeTraceDescriptors(t);
    t.accumulated = 0;
    t.restirHistory = false;  // los índices de luces del frame anterior ya no valen
  }
  auto addr = [](const Buffer& b) { return glm::uvec2(uint32_t(b.address), uint32_t(b.address >> 32)); };
  auto pack = [](glm::uvec2 a, glm::uvec2 b) { return glm::uvec4(a.x, a.y, b.x, b.y); };

  const bool useSharc = (fu.flags & FLAG_SHARC) && sharcAvailable();
  if (!useSharc) fu.flags &= ~FLAG_SHARC;
  const bool useRestir = (fu.flags & FLAG_RESTIR) && (fu.flags & FLAG_EMISSIVES) && lightCount_ > 0 &&
                         t.restirMemory != RestirMemory::Off;
  if (!useRestir) fu.flags &= ~FLAG_RESTIR;
  if (useRestir && t.restirHistory) fu.flags |= FLAG_RESTIR_HISTORY;
  // Reduced: sin reuso temporal no se lee la historia (resPrev/gPrev), así que cur y prev comparten
  // buffer, y el pase temporal copia resInit[idx] en sí mismo (mismo hilo, mismo índice).
  const bool full = t.restirMemory == RestirMemory::Full;
  if (!full) fu.restirParams.z = 0u;
  const uint32_t cur = full ? t.restirParity : 0u, prev = full ? cur ^ 1u : 0u;
  fu.restirAddr0 = pack(addr(t.resInit), addr(full ? t.resTemporal : t.resInit));
  fu.restirAddr1 = pack(addr(t.resFinal[cur]), addr(t.resFinal[prev]));
  fu.restirAddr2 = pack(addr(t.gsurf[cur]), addr(t.gsurf[prev]));
  if (sharcAvailable()) {
    fu.sharcAddr0 = pack(addr(sharcHash_), addr(sharcAccum_));
    fu.sharcAddr1 = glm::uvec4(addr(sharcResolved_), sharcCapacity_, 0u);
  }
  fu.prevCamPos = glm::vec4(t.hasPrevCam ? t.prevCamPos : glm::vec3(fu.camPos), 0.0f);
  fu.renderSize = {t.renderSize.width, t.renderSize.height};
  fu.frameIndex = t.frameIndex;
  fu.accumulated = (fu.flags & FLAG_ACCUMULATE) ? t.accumulated : 0;
  fu.lightCount = lightCount_;
  fu.instanceCount = uint32_t(accel_.blas.size());
  fu.posScale = posScale_;
  fu.sceneAddr = glm::uvec4(uint32_t(accel_.instanceBase.address), uint32_t(accel_.instanceBase.address >> 32),
                            uint32_t(tileRects_.address), uint32_t(tileRects_.address >> 32));

  // Mundo esférico: pipelines con la constante de especialización, cuando ya están compilados (hasta
  // entonces, o si fallaron, la vista sale plana y curveStatus() lo dice)
  const bool curve = (fu.flags & FLAG_CURVE) != 0u && curveUsable_;
  if (!curve) fu.flags &= ~FLAG_CURVE;
  // Pases de render: variantes con constant_id 1 (se compilan la primera vez que se piden)
  VkPipeline passTrace = VK_NULL_HANDLE, passSharc = VK_NULL_HANDLE;
  if (t.passes.buffer) {
    if (passJob_.valid()) passJob_.wait();  // los de segundo plano (si la exportación empezó antes de acabar)
    const int base = curve ? 2 : 0;
    if (!passPipes_[base])
      passPipes_[base] = createComputePipeline(shaderDir_ + "/pathtrace.comp.spv", tracePipeLayout_, curve, true);
    if (useSharc && !passPipes_[base + 1])
      passPipes_[base + 1] = createComputePipeline(shaderDir_ + "/pathtrace_sharc.comp.spv", tracePipeLayout_, curve, true);
    passTrace = passPipes_[base];
    passSharc = passPipes_[base + 1];
    const uint32_t np = t.renderSize.width * t.renderSize.height;
    if (passTrace && (!useSharc || passSharc))
      fu.passAddr = glm::uvec4(uint32_t(t.passes.address), uint32_t(t.passes.address >> 32), np, 0u);
  }
  std::memcpy(t.uniforms.mapped, &fu, sizeof(fu));
  const bool passOn = fu.passAddr.z > 0u;
  VkPipeline tracePipe = passOn ? passTrace : curve ? traceCurvePipe_ : tracePipe_;
  VkPipeline sharcPipe = passOn ? passSharc : curve ? sharcCurvePipe_ : sharcPipe_;
  VkPipeline sharcUpdatePipe = curve ? sharcUpdateCurvePipe_ : sharcUpdatePipe_;
  const VkPipeline restirPipes[3] = {curve ? restirCurvePipes_[0] : restirPipes_[0],
                                     curve ? restirCurvePipes_[1] : restirPipes_[1], restirPipes_[2]};

  memoryBarrier(cmd);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tracePipeLayout_, 0, 1, &t.traceSet, 0, nullptr);
  const uint32_t row0 = 0;  // los pases previos van enteros: solo el trazado principal va por franjas
  vkCmdPushConstants(cmd, tracePipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t), &row0);
  const uint32_t gx = (t.renderSize.width + 7) / 8, gy = (t.renderSize.height + 7) / 8;

  if (useSharc) {
    if (sharcNeedsClear_) {  // la spec de SHaRC exige buffers a cero al empezar
      for (Buffer* b : {&sharcHash_, &sharcAccum_, &sharcResolved_}) vkCmdFillBuffer(cmd, b->buffer, 0, VK_WHOLE_SIZE, 0);
      memoryBarrier(cmd);
      sharcNeedsClear_ = false;
    }
    // 1) caminos dispersos (1 de cada 5x5 píxeles) rellenan la caché; 2) se combina con frames previos
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sharcUpdatePipe);
    vkCmdDispatch(cmd, ((t.renderSize.width + 4) / 5 + 7) / 8, ((t.renderSize.height + 4) / 5 + 7) / 8, 1);
    memoryBarrier(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sharcResolvePipe_);
    vkCmdDispatch(cmd, (sharcCapacity_ + 255) / 256, 1, 1);
    memoryBarrier(cmd);
  }
  if (useRestir) {  // ReSTIR DI: candidatos -> reuso temporal -> reuso espacial
    for (int i = 0; i < 3; ++i) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, restirPipes[i]);
      vkCmdDispatch(cmd, gx, gy, 1);
      memoryBarrier(cmd);
    }
  }
  // El trazado principal: recordTraceRows (por franjas) y, al acabar, finishTrace
  t.slicePipe = useSharc ? sharcPipe : tracePipe;
  t.sliceRestir = useRestir;
  t.sliceAccumulate = (fu.flags & FLAG_ACCUMULATE) != 0u;
  t.sliceSpp = std::max(1u, fu.samplesPerFrame);
  t.prevCamPos = glm::vec3(fu.camPos);  // los uniforms de este frame ya la copiaron
}

void PathTracer::recordBloom(VkCommandBuffer cmd, RenderTarget& t, const gpu::PostParams& pp, PostSource src,
                             gpu::BloomParams bp) {
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomPipe_);
  auto pass = [&](VkDescriptorSet set, uint32_t mode, VkExtent2D srcSize, VkExtent2D dstSize) {
    bp.mode = mode;
    bp.srcTexel = glm::vec2(1.0f / float(srcSize.width), 1.0f / float(srcSize.height));
    bp.dstTexel = glm::vec2(1.0f / float(dstSize.width), 1.0f / float(dstSize.height));
    bp.dstSize = glm::uvec2(dstSize.width, dstSize.height);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomPipeLayout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, bloomPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(bp), &bp);
    vkCmdDispatch(cmd, (dstSize.width + 7) / 8, (dstSize.height + 7) / 8, 1);
    memoryBarrier(cmd);
  };
  bp.inputScale = pp.inputScale;
  bp.exposure = pp.exposure;
  const Image* inputs[3] = {&t.accum, &t.dlssOut, &t.optixOut};
  if (bp.localContrast > 0.0f) {  // media local: la misma cadena sin umbral hasta BLOOM_MEAN_LEVEL
    pass(t.bloomPrefilterSets[int(src)], BLOOM_RAW, inputs[int(src)]->extent, bloomExtent(t.outputSize, 0));
    for (int i = 0; i < BLOOM_MEAN_LEVEL; ++i)
      pass(t.bloomDownSets[i], BLOOM_DOWN, bloomExtent(t.outputSize, i), bloomExtent(t.outputSize, i + 1));
  }
  pass(t.bloomPrefilterSets[int(src)], BLOOM_PREFILTER, inputs[int(src)]->extent, bloomExtent(t.outputSize, 0));
  for (int i = 0; i < BLOOM_LEVELS - 1; ++i)
    pass(t.bloomDownSets[i], BLOOM_DOWN, bloomExtent(t.outputSize, i), bloomExtent(t.outputSize, i + 1));
  for (int i = BLOOM_LEVELS - 2; i >= 0; --i)
    pass(t.bloomUpSets[i], BLOOM_UP, bloomExtent(t.outputSize, i + 1), bloomExtent(t.outputSize, i));
}

void PathTracer::recordPost(VkCommandBuffer cmd, RenderTarget& t, const gpu::PostParams& ppIn, PostSource src,
                            const gpu::BloomParams& bloom) {
  gpu::PostParams pp = ppIn;
  pp.outWidth = t.outputSize.width;
  pp.outHeight = t.outputSize.height;
  if (t.ldr.layout != VK_IMAGE_LAYOUT_GENERAL) transition(cmd, t.ldr, VK_IMAGE_LAYOUT_GENERAL);
  memoryBarrier(cmd);
  if (pp.bloomIntensity > 0.0f) recordBloom(cmd, t, pp, src, bloom);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, postPipe_);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, postPipeLayout_, 0, 1, &t.postSets[int(src)], 0, nullptr);
  vkCmdPushConstants(cmd, postPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pp), &pp);
  vkCmdDispatch(cmd, (t.outputSize.width + 7) / 8, (t.outputSize.height + 7) / 8, 1);
  memoryBarrier(cmd);
}

void PathTracer::recordOptixPack(VkCommandBuffer cmd, RenderTarget& t, const glm::mat4& view, const Buffer& color,
                                 const Buffer& albedo, const Buffer& normal) {
  VkDescriptorImageInfo imgs[3] = {{VK_NULL_HANDLE, t.accum.view, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, t.albedo.view, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, t.normal.view, VK_IMAGE_LAYOUT_GENERAL}};
  VkDescriptorBufferInfo bufs[3] = {{color.buffer, 0, VK_WHOLE_SIZE}, {albedo.buffer, 0, VK_WHOLE_SIZE},
                                    {normal.buffer, 0, VK_WHOLE_SIZE}};
  VkWriteDescriptorSet w[6];
  for (int i = 0; i < 6; ++i) {
    w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w[i].dstSet = t.packSet;
    w[i].dstBinding = uint32_t(i);
    w[i].descriptorCount = 1;
    w[i].descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    if (i < 3) w[i].pImageInfo = &imgs[i];
    else w[i].pBufferInfo = &bufs[i - 3];
  }
  vkUpdateDescriptorSets(ctx_->device, 6, w, 0, nullptr);
  struct { glm::mat4 view; glm::uvec2 size; } push{view, {t.renderSize.width, t.renderSize.height}};
  memoryBarrier(cmd);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, packPipe_);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, packPipeLayout_, 0, 1, &t.packSet, 0, nullptr);
  vkCmdPushConstants(cmd, packPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
  vkCmdDispatch(cmd, (t.renderSize.width + 7) / 8, (t.renderSize.height + 7) / 8, 1);
  memoryBarrier(cmd);
}

void PathTracer::recordCopyOptixOutput(VkCommandBuffer cmd, RenderTarget& t, const Buffer& output) {
  memoryBarrier(cmd);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {t.renderSize.width, t.renderSize.height, 1};
  vkCmdCopyBufferToImage(cmd, output.buffer, t.optixOut.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  memoryBarrier(cmd);
}

bool PathTracer::probe(RenderTarget& t, const std::vector<glm::vec2>& pixels, std::vector<ProbeHit>& out,
                       std::string& error) {
  out.clear();
  if (pixels.empty()) return true;
  if (!sceneLoaded_ || !t.valid() || t.traceSet == VK_NULL_HANDLE || t.sceneVersion != sceneVersion_ ||
      t.frameIndex == 0) {
    error = "la vista aún no tiene un frame trazado con esta escena";
    return false;
  }
  VkDevice dev = ctx_->device;
  VK_CHECK(vkDeviceWaitIdle(dev));
  // Los uniforms del último frame grabado: misma cámara, clip y mundo esférico que la vista
  gpu::FrameUniforms fu;
  std::memcpy(&fu, t.uniforms.mapped, sizeof(fu));
  const bool curve = (fu.flags & FLAG_CURVE) != 0u;
  VkPipeline& pipe = curve ? probeCurvePipe_ : probePipe_;
  if (!pipe) pipe = createComputePipeline(shaderDir_ + "/probe.comp.spv", tracePipeLayout_, curve);
  if (!pipe) {
    error = "falta el shader de la sonda (probe.comp.spv)";
    return false;
  }
  const VkDeviceSize bytes = VkDeviceSize(pixels.size()) * 48u;
  if (probeBuffer_.size < bytes) {
    destroyBuffer(*ctx_, probeBuffer_);
    probeBuffer_ = createBuffer(*ctx_, std::max<VkDeviceSize>(bytes, 48u * 4096u), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                MemoryUsage::GpuToCpu);
  }
  float* d = static_cast<float*>(probeBuffer_.mapped);
  for (size_t i = 0; i < pixels.size(); ++i) {
    d[i * 12 + 0] = pixels[i].x;
    d[i * 12 + 1] = pixels[i].y;
  }
  // Solo cambia probeAddr (el siguiente frame reescribe los uniforms enteros)
  const glm::uvec4 pa(uint32_t(probeBuffer_.address), uint32_t(probeBuffer_.address >> 32), uint32_t(pixels.size()), 0u);
  std::memcpy(static_cast<char*>(t.uniforms.mapped) + offsetof(gpu::FrameUniforms, probeAddr), &pa, sizeof(pa));

  VkCommandBuffer cmd = ctx_->beginOneTime();
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tracePipeLayout_, 0, 1, &t.traceSet, 0, nullptr);
  const uint32_t row0 = 0;
  vkCmdPushConstants(cmd, tracePipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(row0), &row0);
  vkCmdDispatch(cmd, uint32_t((pixels.size() + 63) / 64), 1, 1);
  VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  mb.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
  mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
  mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.memoryBarrierCount = 1;
  di.pMemoryBarriers = &mb;
  vkCmdPipelineBarrier2(cmd, &di);
  ctx_->endOneTime(cmd);

  out.resize(pixels.size());
  for (size_t i = 0; i < pixels.size(); ++i) {
    const float* r = d + i * 12;
    ProbeHit& h = out[i];
    h.type = int(r[0] + 0.5f);
    h.depth = r[1];
    h.material = int(std::lround(r[2]));
    h.texture = int(std::lround(r[3]));
    h.pos = glm::vec3(r[4], r[5], r[6]);
    std::memcpy(&h.triangle, &r[7], sizeof(uint32_t));
    h.uv = glm::vec2(r[8], r[9]);
  }
  return true;
}

uint64_t PathTracer::passBytes(VkExtent2D s) {
  return uint64_t(s.width) * s.height * PASS_COUNT * 32u;  // acumulado + muestra en curso
}

bool PathTracer::enablePasses(RenderTarget& t, bool on, std::string& error) {
  if (!on) {
    if (t.passes.buffer) {
      vkDeviceWaitIdle(ctx_->device);
      destroyBuffer(*ctx_, t.passes);
    }
    return true;
  }
  if (t.passes.buffer) return true;
  if (!t.valid()) {
    error = "sin imagen de render";
    return false;
  }
  AllocTag tag(AllocCategory::Passes);
  t.passes = createBuffer(*ctx_, passBytes(t.renderSize), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          MemoryUsage::GpuOnly);
  if (!t.passes.buffer) {
    error = "no hay VRAM para el buffer de pases";
    return false;
  }
  return true;
}

bool PathTracer::readPasses(RenderTarget& t, std::vector<float>& rgb, std::string& error) {
  if (!t.passes.buffer) {
    error = "los pases no estaban activos";
    return false;
  }
  VkDevice dev = ctx_->device;
  VK_CHECK(vkDeviceWaitIdle(dev));
  gpu::FrameUniforms fu;
  std::memcpy(&fu, t.uniforms.mapped, sizeof(fu));
  if (fu.passAddr.z == 0u) {
    error = "no se pudieron compilar los shaders de pases";
    return false;
  }
  const VkDeviceSize bytes = t.passes.size / 2;  // solo la mitad acumulada
  Buffer staging = createBuffer(*ctx_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuToCpu);
  if (!staging.mapped) {
    destroyBuffer(*ctx_, staging);
    error = "sin memoria para leer los pases";
    return false;
  }
  VkCommandBuffer cmd = ctx_->beginOneTime();
  memoryBarrier(cmd);
  const VkBufferCopy region{0, 0, bytes};
  vkCmdCopyBuffer(cmd, t.passes.buffer, staging.buffer, 1, &region);
  memoryBarrier(cmd);
  ctx_->endOneTime(cmd);
  const size_t np = size_t(t.renderSize.width) * t.renderSize.height;
  const float* src = static_cast<const float*>(staging.mapped);
  rgb.assign(np * PASS_COUNT * 3, 0.0f);
  for (size_t i = 0; i < np * PASS_COUNT; ++i) {
    const float* v = src + i * 4;
    const float n = v[3] > 0.0f ? 1.0f / v[3] : 0.0f;
    rgb[i * 3 + 0] = v[0] * n;
    rgb[i * 3 + 1] = v[1] * n;
    rgb[i * 3 + 2] = v[2] * n;
  }
  destroyBuffer(*ctx_, staging);
  return true;
}

void PathTracer::recordTimestamp(VkCommandBuffer cmd, uint32_t index) {
  if ((index & 1u) == 0u) vkCmdResetQueryPool(cmd, queryPool_, index, 2);
  vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queryPool_, index);
}

float PathTracer::lastTraceMs(uint32_t pair) {
  uint64_t ts[2] = {0, 0};
  if (vkGetQueryPoolResults(ctx_->device, queryPool_, pair * 2u, 2, sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
    return -1.0f;
  return float(double(ts[1] - ts[0]) * timestampPeriod_ * 1e-6);
}

}  // namespace mcrt
