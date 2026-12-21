#include "renderer/AccelStructure.h"

#include "renderer/VertexPacking.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace mcrt {

static VkDeviceSize alignUp(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

static void createAS(const VulkanContext& ctx, AccelStructure& as, VkAccelerationStructureTypeKHR type, VkDeviceSize size) {
  AllocTag tag(AllocCategory::Accel);
  as.buffer = createBuffer(ctx, size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, MemoryUsage::GpuOnly);
  VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
  ci.buffer = as.buffer.buffer;
  ci.size = size;
  ci.type = type;
  VK_CHECK(vkx.createAS(ctx.device, &ci, nullptr, &as.handle));
  VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
  ai.accelerationStructure = as.handle;
  as.address = vkx.getASAddress(ctx.device, &ai);
}

static void destroyAS(const VulkanContext& ctx, AccelStructure& as) {
  if (as.handle) vkx.destroyAS(ctx.device, as.handle, nullptr);
  destroyBuffer(ctx, as.buffer);
  as = AccelStructure{};
}

static void asBarrier(VkCommandBuffer cmd) {
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
  mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                       VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

uint64_t SceneAccel::estimateBytes(uint32_t triCount, uint32_t vertexCount) {
  // Medido en una RTX 3060 (driver 621) con mundos reales (MD.zip, 4.4 M y 24 M triángulos): 20.5-20.6
  // B/triángulo compactado; construir un bloque de 2 M necesita 182 MB (BLAS sin compactar + temporal).
  (void)vertexCount;
  uint64_t chunk = std::min<uint64_t>(triCount, kTrisPerBlas);
  return uint64_t(triCount) * 21 + chunk * 96;
}

void SceneAccel::build(const VulkanContext& ctx, const std::vector<gpu::Vertex>& vertices,
                       const std::vector<uint32_t>& indices, float positionScale, uint32_t triCount, uint32_t opaqueTris) {
  AllocTag tag(AllocCategory::Accel);  // BLAS/TLAS, instancias y scratch (nerd statistics)
  // --- Bloques de triángulos contiguos, sin mezclar opacos y alpha test --------------------
  // vmin/vmax: rango de vértices que usa el bloque (compactVertices los numera por primer uso, así
  // que es casi contiguo); la copia temporal de posiciones cubre solo ese rango.
  struct Part { uint32_t first, count; bool opaque; uint32_t vmin = 0, vmax = 0; };
  std::vector<Part> parts;
  uint32_t perBlas = kTrisPerBlas;
  if (const char* e = std::getenv("MCRT_BLAS_TRIS")) perBlas = std::max(1024u, uint32_t(std::atoi(e)));  // pruebas
  for (Part range : {Part{0, opaqueTris, true}, Part{opaqueTris, triCount - opaqueTris, false}})
    for (uint32_t f = 0; f < range.count; f += perBlas)
      parts.push_back({range.first + f, std::min(perBlas, range.count - f), range.opaque});
  for (Part& p : parts) {
    p.vmin = UINT32_MAX;
    for (size_t i = size_t(p.first) * 3; i < size_t(p.first + p.count) * 3; ++i) {
      p.vmin = std::min(p.vmin, indices[i]);
      p.vmax = std::max(p.vmax, indices[i]);
    }
    if (p.vmin > p.vmax) p.vmin = p.vmax = 0;
  }
  const float invScale = 1.0f / positionScale;
  constexpr VkBufferUsageFlags inputUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
  // Posiciones (float) e índices locales del bloque, en memoria visible por CPU
  auto makeInputs = [&](const Part& part, Buffer& vbuf, Buffer& ibuf) {
    const uint32_t nv = part.vmax - part.vmin + 1;
    vbuf = createBuffer(ctx, VkDeviceSize(nv) * 12, inputUsage, MemoryUsage::CpuToGpu);
    float* pos = static_cast<float*>(vbuf.mapped);
    for (uint32_t v = 0; v < nv; ++v) {
      const glm::vec3 p = unpackPosition(packVertex(vertices[part.vmin + v], positionScale), invScale);
      pos[v * 3 + 0] = p.x;
      pos[v * 3 + 1] = p.y;
      pos[v * 3 + 2] = p.z;
    }
    ibuf = createBuffer(ctx, VkDeviceSize(part.count) * 12, inputUsage, MemoryUsage::CpuToGpu);
    uint32_t* idx = static_cast<uint32_t*>(ibuf.mapped);
    for (size_t i = 0; i < size_t(part.count) * 3; ++i) idx[i] = indices[size_t(part.first) * 3 + i] - part.vmin;
  };

  auto geometryFor = [&](const Part& part, VkDeviceAddress vertexAddr = 0, VkDeviceAddress indexAddr = 0) {
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    g.flags = part.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
    auto& t = g.geometry.triangles;
    t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    t.vertexData.deviceAddress = vertexAddr;
    t.vertexStride = 12;
    t.maxVertex = part.vmax - part.vmin;
    t.indexType = VK_INDEX_TYPE_UINT32;
    t.indexData.deviceAddress = indexAddr;
    return g;
  };
  auto buildInfo = [](const VkAccelerationStructureGeometryKHR* g) {
    VkAccelerationStructureBuildGeometryInfoKHR bi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
               VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bi.geometryCount = 1;
    bi.pGeometries = g;
    return bi;
  };

  // Memoria temporal: la del bloque más exigente, reutilizada por todos
  VkDeviceSize maxScratch = 0;
  std::vector<VkDeviceSize> asSizes(parts.size());
  for (size_t i = 0; i < parts.size(); ++i) {
    auto g = geometryFor(parts[i]);
    auto bi = buildInfo(&g);
    VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkx.getASBuildSizes(ctx.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, &parts[i].count, &sizes);
    asSizes[i] = sizes.accelerationStructureSize;
    maxScratch = std::max(maxScratch, sizes.buildScratchSize);
  }
  buildPeakBytes = maxScratch + (asSizes.empty() ? 0 : *std::max_element(asSizes.begin(), asSizes.end()));
  size_t maxInput = 0;  // las entradas temporales van a la RAM del sistema (CpuToGpu grande), no a la VRAM
  for (const Part& p : parts) maxInput = std::max(maxInput, size_t(p.vmax - p.vmin + 1) * 12 + size_t(p.count) * 12);
  buildInputBytes = maxInput;

  VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qci.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
  qci.queryCount = 1;
  VkQueryPool query = VK_NULL_HANDLE;
  VK_CHECK(vkCreateQueryPool(ctx.device, &qci, nullptr, &query));
  Buffer scratch, vin, iin;
  AccelStructure tmp;
  try {
    scratch = createBuffer(ctx, maxScratch + ctx.asScratchAlignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::GpuOnly);
    std::vector<VkAccelerationStructureInstanceKHR> insts;
    std::vector<uint32_t> bases;
    blasBytes = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
      // 1) construir sin compactar
      createAS(ctx, tmp, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, asSizes[i]);
      makeInputs(parts[i], vin, iin);
      auto g = geometryFor(parts[i], vin.address, iin.address);
      auto bi = buildInfo(&g);
      bi.dstAccelerationStructure = tmp.handle;
      bi.scratchData.deviceAddress = alignUp(scratch.address, ctx.asScratchAlignment);
      VkAccelerationStructureBuildRangeInfoKHR range{};
      range.primitiveCount = parts[i].count;
      const VkAccelerationStructureBuildRangeInfoKHR* pr = &range;
      VkCommandBuffer cmd = ctx.beginOneTime();
      vkCmdResetQueryPool(cmd, query, 0, 1);
      vkx.cmdBuildAS(cmd, 1, &bi, &pr);
      asBarrier(cmd);
      vkx.cmdWriteASProperties(cmd, 1, &tmp.handle, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, query, 0);
      ctx.endOneTime(cmd);  // síncrono: las entradas ya no hacen falta
      destroyBuffer(ctx, vin);
      destroyBuffer(ctx, iin);
      VkDeviceSize compact = 0;
      VK_CHECK(vkGetQueryPoolResults(ctx.device, query, 0, 1, sizeof(compact), &compact, sizeof(compact),
                                     VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
      // 2) copiar compactado y liberar el original
      AccelStructure compacted;
      createAS(ctx, compacted, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, compact ? compact : asSizes[i]);
      blas.push_back(compacted);
      VkCopyAccelerationStructureInfoKHR copy{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
      copy.src = tmp.handle;
      copy.dst = compacted.handle;
      copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
      cmd = ctx.beginOneTime();
      vkx.cmdCopyAS(cmd, &copy);
      ctx.endOneTime(cmd);
      destroyAS(ctx, tmp);
      blasBytes += compacted.buffer.size;

      VkAccelerationStructureInstanceKHR inst{};
      inst.transform.matrix[0][0] = inst.transform.matrix[1][1] = inst.transform.matrix[2][2] = 1.0f;
      inst.mask = 0xFF;
      inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
      inst.accelerationStructureReference = compacted.address;
      insts.push_back(inst);
      bases.push_back(parts[i].first);
    }
    destroyBuffer(ctx, scratch);

    // --- TLAS: una instancia por BLAS ----------------------------------------------------
    instances = createDeviceBuffer(ctx, insts.data(), insts.size() * sizeof(insts[0]),
                                   VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
    instanceBase = createDeviceBuffer(ctx, bases.data(), bases.size() * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkAccelerationStructureGeometryKHR tg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tg.geometry.instances.data.deviceAddress = instances.address;
    VkAccelerationStructureBuildGeometryInfoKHR tbi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    tbi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tbi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    tbi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tbi.geometryCount = 1;
    tbi.pGeometries = &tg;
    uint32_t count = uint32_t(insts.size());
    VkAccelerationStructureBuildSizesInfoKHR tsizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkx.getASBuildSizes(ctx.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tbi, &count, &tsizes);
    createAS(ctx, tlas, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, tsizes.accelerationStructureSize);
    scratch = createBuffer(ctx, tsizes.buildScratchSize + ctx.asScratchAlignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                           MemoryUsage::GpuOnly);
    tbi.dstAccelerationStructure = tlas.handle;
    tbi.scratchData.deviceAddress = alignUp(scratch.address, ctx.asScratchAlignment);
    VkAccelerationStructureBuildRangeInfoKHR tr{};
    tr.primitiveCount = count;
    const VkAccelerationStructureBuildRangeInfoKHR* ptr = &tr;
    VkCommandBuffer cmd = ctx.beginOneTime();
    vkx.cmdBuildAS(cmd, 1, &tbi, &ptr);
    ctx.endOneTime(cmd);
    destroyBuffer(ctx, scratch);
  } catch (...) {
    vkDeviceWaitIdle(ctx.device);
    destroyAS(ctx, tmp);
    destroyBuffer(ctx, scratch);
    destroyBuffer(ctx, vin);
    destroyBuffer(ctx, iin);
    vkDestroyQueryPool(ctx.device, query, nullptr);
    destroy(ctx);
    throw;
  }
  vkDestroyQueryPool(ctx.device, query, nullptr);
}

void SceneAccel::destroy(const VulkanContext& ctx) {
  destroyAS(ctx, tlas);
  for (auto& b : blas) destroyAS(ctx, b);
  blas.clear();
  destroyBuffer(ctx, instances);
  destroyBuffer(ctx, instanceBase);
  blasBytes = 0;
}

}  // namespace mcrt
