#pragma once
// DLSS Ray Reconstruction (NGX "DLSSD"). Se compila siempre; sin el SDK (MCRT_WITH_DLSS=OFF)
// todas las llamadas devuelven "no disponible" con el motivo, y la app sigue con acumulación/OptiX.
// Integración basada en nvpro-samples/vk_gltf_renderer (src/dlss_wrapper.cpp).
#include "renderer/PathTracer.h"
#include "renderer/VulkanContext.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace mcrt {

class DlssRR {
public:
  static bool compiledIn();
  static std::vector<std::string> requiredInstanceExtensions();
  static std::vector<std::string> requiredDeviceExtensions(VkInstance instance, VkPhysicalDevice physical);

  bool init(VulkanContext& ctx);  // NGX + consulta de capacidades; nunca aborta
  void destroy();
  bool available() const { return available_; }
  const std::string& status() const { return status_; }

  // (Re)crea la feature si cambian los tamaños. Devuelve false (y actualiza status) si falla.
  bool ensureFeature(VkExtent2D renderSize, VkExtent2D outputSize);
  bool evaluate(VkCommandBuffer cmd, RenderTarget& t, const glm::mat4& view, const glm::mat4& proj,
                glm::vec2 jitterPixels, bool reset, float frameMs);

private:
  VulkanContext* ctx_ = nullptr;
  bool           available_ = false;
  std::string    status_ = "no inicializado";
  void*          params_ = nullptr;   // NVSDK_NGX_Parameter*
  void*          handle_ = nullptr;   // NVSDK_NGX_Handle*
  VkExtent2D     featRender_{}, featOutput_{};
  bool           ngxInitialized_ = false;
};

}  // namespace mcrt
