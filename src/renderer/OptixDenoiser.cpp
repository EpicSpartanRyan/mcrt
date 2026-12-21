#include "renderer/OptixDenoiser.h"

#include <chrono>
#include <cstdio>
#include <cstring>

#ifdef MCRT_HAS_OPTIX
#include <cuda.h>
#include <optix.h>
#include <optix_function_table_definition.h>
#include <optix_stubs.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif
#endif

namespace mcrt {

#ifndef MCRT_HAS_OPTIX
struct OptixDenoiser::Impl {};
bool OptixDenoiser::compiledIn() { return false; }
bool OptixDenoiser::init(VulkanContext& ctx) {
  ctx_ = &ctx;
  status_ = "No compilado: configura con -DMCRT_WITH_OPTIX=ON (headers OptiX + cuda.h, ver README)";
  return false;
}
void OptixDenoiser::destroy() {}
bool OptixDenoiser::ensureSize(VkExtent2D) { return false; }
uint64_t OptixDenoiser::bytesFor(VkExtent2D) const { return 0; }
bool OptixDenoiser::denoise() { return false; }
void OptixDenoiser::releaseBuffers() {}

#else
// ---------------------------------------------------------------------------------------------
namespace {
// Funciones del driver CUDA usadas (cargadas dinámicamente; sin enlazar contra cuda.lib)
struct CudaApi {
  CUresult (*cuInit)(unsigned int) = nullptr;
  CUresult (*cuDeviceGetCount)(int*) = nullptr;
  CUresult (*cuDeviceGet)(CUdevice*, int) = nullptr;
  CUresult (*cuDeviceGetUuid)(CUuuid*, CUdevice) = nullptr;
  CUresult (*cuCtxCreate)(CUcontext*, unsigned int, CUdevice) = nullptr;
  CUresult (*cuCtxDestroy)(CUcontext) = nullptr;
  CUresult (*cuCtxSetCurrent)(CUcontext) = nullptr;
  CUresult (*cuStreamCreate)(CUstream*, unsigned int) = nullptr;
  CUresult (*cuStreamDestroy)(CUstream) = nullptr;
  CUresult (*cuStreamSynchronize)(CUstream) = nullptr;
  CUresult (*cuMemAlloc)(CUdeviceptr*, size_t) = nullptr;
  CUresult (*cuMemFree)(CUdeviceptr) = nullptr;
  CUresult (*cuImportExternalMemory)(CUexternalMemory*, const CUDA_EXTERNAL_MEMORY_HANDLE_DESC*) = nullptr;
  CUresult (*cuExternalMemoryGetMappedBuffer)(CUdeviceptr*, CUexternalMemory, const CUDA_EXTERNAL_MEMORY_BUFFER_DESC*) = nullptr;
  CUresult (*cuDestroyExternalMemory)(CUexternalMemory) = nullptr;
  void* lib = nullptr;

  void* sym(const char* name) {
#ifdef _WIN32
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
#else
    return dlsym(lib, name);
#endif
  }
  bool load(std::string& err) {
#ifdef _WIN32
    lib = LoadLibraryA("nvcuda.dll");
#else
    lib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
#endif
    if (!lib) {
      err = "no se encontró el driver CUDA (nvcuda.dll / libcuda.so.1)";
      return false;
    }
#define L(field, name)                                   \
  field = reinterpret_cast<decltype(field)>(sym(name));  \
  if (!field) {                                          \
    err = std::string("símbolo CUDA ausente: ") + name;  \
    return false;                                        \
  }
    L(cuInit, "cuInit") L(cuDeviceGetCount, "cuDeviceGetCount") L(cuDeviceGet, "cuDeviceGet")
    L(cuDeviceGetUuid, "cuDeviceGetUuid") L(cuCtxCreate, "cuCtxCreate_v2") L(cuCtxDestroy, "cuCtxDestroy_v2")
    L(cuCtxSetCurrent, "cuCtxSetCurrent") L(cuStreamCreate, "cuStreamCreate") L(cuStreamDestroy, "cuStreamDestroy_v2")
    L(cuStreamSynchronize, "cuStreamSynchronize") L(cuMemAlloc, "cuMemAlloc_v2") L(cuMemFree, "cuMemFree_v2")
    L(cuImportExternalMemory, "cuImportExternalMemory")
    L(cuExternalMemoryGetMappedBuffer, "cuExternalMemoryGetMappedBuffer")
    L(cuDestroyExternalMemory, "cuDestroyExternalMemory")
#undef L
    return true;
  }
};

struct Imported {
  CUexternalMemory mem = nullptr;
  CUdeviceptr ptr = 0;
};
}  // namespace

struct OptixDenoiser::Impl {
  CudaApi cu;
  CUcontext cuCtx = nullptr;
  CUstream stream = nullptr;
  OptixDeviceContext optix = nullptr;
  ::OptixDenoiser denoiser = nullptr;  // tipo de OptiX (no la clase mcrt::OptixDenoiser)
  CUdeviceptr state = 0, scratch = 0, intensity = 0;
  size_t stateSize = 0, scratchSize = 0;
  Imported color, albedo, normal, output;
};

bool OptixDenoiser::compiledIn() { return true; }

bool OptixDenoiser::init(VulkanContext& ctx) {
  ctx_ = &ctx;
  available_ = false;
  if (!ctx.isNvidia) {
    status_ = "No disponible: requiere GPU NVIDIA (actual: " + ctx.deviceName + ")";
    return false;
  }
  if (!ctx.externalMemoryEnabled) {
    status_ = "No disponible: el dispositivo Vulkan no tiene memoria externa (interop CUDA)";
    return false;
  }
  impl_ = new Impl();
  std::string err;
  if (!impl_->cu.load(err)) {
    status_ = "CUDA: " + err;
    return false;
  }
  if (impl_->cu.cuInit(0) != CUDA_SUCCESS) {
    status_ = "cuInit falló";
    return false;
  }
  // Emparejar el dispositivo CUDA con el VkPhysicalDevice por UUID
  VkPhysicalDeviceIDProperties idp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
  VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  p2.pNext = &idp;
  vkGetPhysicalDeviceProperties2(ctx.physical, &p2);
  int count = 0;
  impl_->cu.cuDeviceGetCount(&count);
  CUdevice dev = -1;
  for (int i = 0; i < count; ++i) {
    CUdevice d;
    CUuuid uuid;
    if (impl_->cu.cuDeviceGet(&d, i) == CUDA_SUCCESS && impl_->cu.cuDeviceGetUuid(&uuid, d) == CUDA_SUCCESS &&
        std::memcmp(uuid.bytes, idp.deviceUUID, VK_UUID_SIZE) == 0)
      dev = d;
  }
  if (dev < 0) {
    status_ = "No hay dispositivo CUDA que coincida con la GPU Vulkan";
    return false;
  }
  if (impl_->cu.cuCtxCreate(&impl_->cuCtx, 0, dev) != CUDA_SUCCESS || impl_->cu.cuStreamCreate(&impl_->stream, 0) != CUDA_SUCCESS) {
    status_ = "No se pudo crear el contexto/stream CUDA";
    return false;
  }
  OptixResult r = optixInit();
  if (r != OPTIX_SUCCESS) {
    status_ = std::string("optixInit falló (") + std::to_string(int(r)) + "): driver sin OptiX o demasiado antiguo";
    return false;
  }
  OptixDeviceContextOptions opts{};
  if (optixDeviceContextCreate(impl_->cuCtx, &opts, &impl_->optix) != OPTIX_SUCCESS) {
    status_ = "optixDeviceContextCreate falló";
    return false;
  }
  OptixDenoiserOptions dopts{};
  dopts.guideAlbedo = 1;
  dopts.guideNormal = 1;
  if (optixDenoiserCreate(impl_->optix, OPTIX_DENOISER_MODEL_KIND_HDR, &dopts, &impl_->denoiser) != OPTIX_SUCCESS) {
    status_ = "optixDenoiserCreate falló";
    return false;
  }
  available_ = true;
  status_ = "Disponible";
  return true;
}

void OptixDenoiser::releaseBuffers() {
  if (!impl_ || !ctx_) return;
  for (Imported* im : {&impl_->color, &impl_->albedo, &impl_->normal, &impl_->output}) {
    if (im->mem) impl_->cu.cuDestroyExternalMemory(im->mem);
    *im = Imported{};
  }
  for (CUdeviceptr* p : {&impl_->state, &impl_->scratch, &impl_->intensity})
    if (*p) {
      impl_->cu.cuMemFree(*p);
      *p = 0;
    }
  for (Buffer* b : {&color_, &albedo_, &normal_, &output_}) destroyBuffer(*ctx_, *b);
  size_ = {};
}

bool OptixDenoiser::ensureSize(VkExtent2D size) {
  AllocTag tag(AllocCategory::Denoiser);
  if (!available_) return false;
  if (size.width == size_.width && size.height == size_.height) return true;
  vkDeviceWaitIdle(ctx_->device);
  impl_->cu.cuCtxSetCurrent(impl_->cuCtx);
  releaseBuffers();
  VkDeviceSize bytes = VkDeviceSize(size.width) * size.height * 16;
  auto makeShared = [&](Buffer& b, Imported& im) -> bool {
    b = createBuffer(*ctx_, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, true);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(ctx_->device, b.buffer, &req);
    CUDA_EXTERNAL_MEMORY_HANDLE_DESC hd{};
#ifdef _WIN32
    hd.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
    hd.handle.win32.handle = exportMemoryWin32(*ctx_, b);
    if (!hd.handle.win32.handle) return false;
#else
    hd.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
    hd.handle.fd = exportMemoryFd(*ctx_, b);
    if (hd.handle.fd < 0) return false;
#endif
    hd.size = req.size;
    if (impl_->cu.cuImportExternalMemory(&im.mem, &hd) != CUDA_SUCCESS) return false;
    CUDA_EXTERNAL_MEMORY_BUFFER_DESC bd{};
    bd.size = bytes;
    return impl_->cu.cuExternalMemoryGetMappedBuffer(&im.ptr, im.mem, &bd) == CUDA_SUCCESS;
  };
  const std::string sizeText = std::to_string(size.width) + "x" + std::to_string(size.height);
  try {
    if (!makeShared(color_, impl_->color) || !makeShared(albedo_, impl_->albedo) ||
        !makeShared(normal_, impl_->normal) || !makeShared(output_, impl_->output)) {
      status_ = "Interop Vulkan->CUDA falló al importar memoria";
      available_ = false;
      return false;
    }
  } catch (const VkError& e) {  // sin memoria: OptiX sigue disponible para tamaños que quepan
    releaseBuffers();
    status_ = "Sin memoria de GPU para OptiX a " + sizeText + " (" + e.what() + ")";
    return false;
  }
  OptixDenoiserSizes ds{};
  optixDenoiserComputeMemoryResources(impl_->denoiser, size.width, size.height, &ds);
  impl_->stateSize = ds.stateSizeInBytes;
  impl_->scratchSize = ds.withoutOverlapScratchSizeInBytes;
  if (impl_->cu.cuMemAlloc(&impl_->state, impl_->stateSize) != CUDA_SUCCESS ||
      impl_->cu.cuMemAlloc(&impl_->scratch, impl_->scratchSize) != CUDA_SUCCESS ||
      impl_->cu.cuMemAlloc(&impl_->intensity, sizeof(float)) != CUDA_SUCCESS) {
    releaseBuffers();
    status_ = "Sin memoria CUDA para el estado de OptiX a " + sizeText;
    return false;
  }
  if (optixDenoiserSetup(impl_->denoiser, impl_->stream, size.width, size.height, impl_->state, impl_->stateSize,
                         impl_->scratch, impl_->scratchSize) != OPTIX_SUCCESS) {
    status_ = "optixDenoiserSetup falló";
    available_ = false;
    return false;
  }
  size_ = size;
  status_ = "Activo " + std::to_string(size.width) + "x" + std::to_string(size.height);
  return true;
}

uint64_t OptixDenoiser::bytesFor(VkExtent2D size) const {
  if (!available_ || !size.width || !size.height) return 0;
  OptixDenoiserSizes ds{};
  optixDenoiserComputeMemoryResources(impl_->denoiser, size.width, size.height, &ds);
  // Cada buffer compartido cuenta dos veces en el uso de VRAM del proceso (VK_EXT_memory_budget):
  // la reserva de Vulkan y su importación en CUDA. Medido en RTX 3060 (driver 621.188): 126 MiB
  // por buffer a 3840x2160, +253 MiB de uso tras importarlo y mapearlo.
  const uint64_t shared = 4ull * size.width * size.height * 16;
  return 2 * shared + ds.stateSizeInBytes + ds.withoutOverlapScratchSizeInBytes;
}

bool OptixDenoiser::denoise() {
  if (!available_ || !size_.width) return false;
  auto t0 = std::chrono::high_resolution_clock::now();
  impl_->cu.cuCtxSetCurrent(impl_->cuCtx);
  OptixImage2D img{};
  img.width = size_.width;
  img.height = size_.height;
  img.rowStrideInBytes = size_.width * 16;
  img.pixelStrideInBytes = 16;
  img.format = OPTIX_PIXEL_FORMAT_FLOAT4;
  OptixDenoiserLayer layer{};
  layer.input = img;
  layer.input.data = impl_->color.ptr;
  layer.output = img;
  layer.output.data = impl_->output.ptr;
  OptixDenoiserGuideLayer guide{};
  guide.albedo = img;
  guide.albedo.data = impl_->albedo.ptr;
  guide.normal = img;
  guide.normal.data = impl_->normal.ptr;
  if (optixDenoiserComputeIntensity(impl_->denoiser, impl_->stream, &layer.input, impl_->intensity, impl_->scratch,
                                    impl_->scratchSize) != OPTIX_SUCCESS) {
    status_ = "optixDenoiserComputeIntensity falló";
    return false;
  }
  OptixDenoiserParams params{};
  params.hdrIntensity = impl_->intensity;
  params.blendFactor = 0.0f;
  OptixResult r = optixDenoiserInvoke(impl_->denoiser, impl_->stream, &params, impl_->state, impl_->stateSize, &guide,
                                      &layer, 1, 0, 0, impl_->scratch, impl_->scratchSize);
  impl_->cu.cuStreamSynchronize(impl_->stream);
  lastMs_ = std::chrono::duration<float, std::milli>(std::chrono::high_resolution_clock::now() - t0).count();
  if (r != OPTIX_SUCCESS) {
    status_ = "optixDenoiserInvoke falló (" + std::to_string(int(r)) + ")";
    return false;
  }
  return true;
}

void OptixDenoiser::destroy() {
  if (!impl_) return;
  if (ctx_) vkDeviceWaitIdle(ctx_->device);
  if (impl_->cuCtx) impl_->cu.cuCtxSetCurrent(impl_->cuCtx);
  releaseBuffers();
  if (impl_->denoiser) optixDenoiserDestroy(impl_->denoiser);
  if (impl_->optix) optixDeviceContextDestroy(impl_->optix);
  if (impl_->stream) impl_->cu.cuStreamDestroy(impl_->stream);
  if (impl_->cuCtx) impl_->cu.cuCtxDestroy(impl_->cuCtx);
  delete impl_;
  impl_ = nullptr;
  available_ = false;
}
#endif

}  // namespace mcrt
