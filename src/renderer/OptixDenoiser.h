#pragma once
// Denoiser OptiX (modelo HDR con guías de albedo y normal) mediante interop Vulkan -> CUDA.
// El driver CUDA (nvcuda.dll / libcuda.so.1) y OptiX (nvoptix) se cargan en runtime, así que
// solo hacen falta headers para compilar. Sin MCRT_WITH_OPTIX las llamadas informan el motivo.
// Enfoque tomado de nvpro-samples/vk_gltf_renderer (src/optix_denoiser.cpp), simplificado:
// sincronización por espera de cola en vez de semáforos compartidos.
#include "renderer/Resources.h"

#include <string>

namespace mcrt {

class OptixDenoiser {
public:
  static bool compiledIn();
  bool init(VulkanContext& ctx);
  void destroy();
  bool available() const { return available_; }
  const std::string& status() const { return status_; }

  // Buffers exportables + importación CUDA + setup del denoiser. Si no hay memoria (dentro de un
  // VkThrowScope o en cuMemAlloc) libera lo reservado, deja el motivo en status() y devuelve false.
  bool ensureSize(VkExtent2D size);
  // VRAM que ocupa el denoiser a ese tamaño (4 buffers compartidos, que cuentan doble, + estado +
  // scratch); 0 sin OptiX
  uint64_t bytesFor(VkExtent2D size) const;
  VkExtent2D size() const { return size_; }
  bool denoise();                     // síncrono: la cola Vulkan debe estar ociosa
  float lastMs() const { return lastMs_; }

  const Buffer& colorBuffer() const { return color_; }
  const Buffer& albedoBuffer() const { return albedo_; }
  const Buffer& normalBuffer() const { return normal_; }
  const Buffer& outputBuffer() const { return output_; }

private:
  void releaseBuffers();
  VulkanContext* ctx_ = nullptr;
  bool available_ = false;
  std::string status_ = "no inicializado";
  VkExtent2D size_{};
  Buffer color_, albedo_, normal_, output_;
  float lastMs_ = 0.0f;
  struct Impl;
  Impl* impl_ = nullptr;
};

}  // namespace mcrt
