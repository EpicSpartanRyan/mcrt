#include "renderer/DlssRR.h"

#include <cstdio>
#include <cstdlib>

#ifdef MCRT_HAS_DLSS
#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_helpers_dlssd_vk.h>
#include <nvsdk_ngx_defs_dlssd.h>
#include <nvsdk_ngx_params_dlssd.h>

#include <glm/gtc/type_ptr.hpp>

#include <filesystem>
#endif

namespace mcrt {

#ifndef MCRT_HAS_DLSS
// ----------------------------------------------------------------------------- sin SDK
bool DlssRR::compiledIn() { return false; }
const char* DlssRR::presetName(int) { return "-"; }
std::vector<std::string> DlssRR::requiredInstanceExtensions() { return {}; }
std::vector<std::string> DlssRR::requiredDeviceExtensions(VkInstance, VkPhysicalDevice) { return {}; }
bool DlssRR::init(VulkanContext& ctx) {
  ctx_ = &ctx;
  available_ = false;
  status_ = "No compilado: configura con -DMCRT_WITH_DLSS=ON y el DLSS SDK (ver README)";
  return false;
}
void DlssRR::destroy() {}
bool DlssRR::ensureFeature(VkExtent2D, VkExtent2D, int) { return false; }
bool DlssRR::evaluate(VkCommandBuffer, RenderTarget&, const glm::mat4&, const glm::mat4&, glm::vec2, bool, float) {
  return false;
}

#else
// ----------------------------------------------------------------------------- con SDK
namespace {
constexpr unsigned long long kAppId = MCRT_NGX_APP_ID;
// GUID propio del proyecto para la identificación por ProjectID de NGX (ENGINE_TYPE_CUSTOM)
constexpr const char* kProjectId = "5d6f0a52-8b0e-4d2c-9a37-6c1b0e7f2a11";

std::string ngxError(NVSDK_NGX_Result r) {
  const wchar_t* w = GetNGXResultAsString(r);
  std::string s;
  if (w)
    for (; *w; ++w) s.push_back(*w < 128 ? char(*w) : '?');
  char buf[32];
  std::snprintf(buf, sizeof(buf), " (0x%08x)", unsigned(r));
  return s + buf;
}

NVSDK_NGX_FeatureDiscoveryInfo discoveryInfo(NVSDK_NGX_FeatureCommonInfo& common) {
  static const std::wstring dataPath = std::filesystem::temp_directory_path().wstring();
  NVSDK_NGX_FeatureDiscoveryInfo info{};
  info.SDKVersion = NVSDK_NGX_Version_API;
  info.FeatureID = NVSDK_NGX_Feature_RayReconstruction;
  info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
  info.Identifier.v.ProjectDesc.EngineType = NVSDK_NGX_ENGINE_TYPE_CUSTOM;
  info.Identifier.v.ProjectDesc.EngineVersion = "0.1";
  info.Identifier.v.ProjectDesc.ProjectId = kProjectId;
  info.ApplicationDataPath = dataPath.c_str();
  info.FeatureInfo = &common;
  return info;
}
}  // namespace

bool DlssRR::compiledIn() { return true; }

const char* DlssRR::presetName(int preset) {
  switch (preset) {
    case NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F: return "preset F, DLSS 4.5";
    case NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E: return "preset E, DLSS 4";
    case NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D: return "preset D, DLSS 4";
    default: return "modelo por defecto del driver";
  }
}

std::vector<std::string> DlssRR::requiredInstanceExtensions() {
  NVSDK_NGX_FeatureCommonInfo common{};
  auto info = discoveryInfo(common);
  uint32_t n = 0;
  VkExtensionProperties* props = nullptr;
  std::vector<std::string> out;
  if (NVSDK_NGX_SUCCEED(NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&info, &n, &props)))
    for (uint32_t i = 0; i < n; ++i) out.push_back(props[i].extensionName);
  return out;
}

std::vector<std::string> DlssRR::requiredDeviceExtensions(VkInstance instance, VkPhysicalDevice physical) {
  NVSDK_NGX_FeatureCommonInfo common{};
  auto info = discoveryInfo(common);
  uint32_t n = 0;
  VkExtensionProperties* props = nullptr;
  std::vector<std::string> out;
  NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(instance, physical, &info, &n, &props);
  if (NVSDK_NGX_SUCCEED(r))
    for (uint32_t i = 0; i < n; ++i) out.push_back(props[i].extensionName);
  else
    std::fprintf(stderr, "[dlss] GetFeatureDeviceExtensionRequirements: %s\n", ngxError(r).c_str());
  return out;
}

bool DlssRR::init(VulkanContext& ctx) {
  ctx_ = &ctx;
  available_ = false;
  if (!ctx.isNvidia) {
    status_ = "No disponible: la GPU '" + ctx.deviceName + "' no es NVIDIA RTX";
    return false;
  }
  if (!ctx.dlssExtensionsEnabled) {
    status_ = "No disponible: faltan extensiones Vulkan requeridas por NGX (ver consola)";
    return false;
  }
  static const std::wstring dataPath = std::filesystem::temp_directory_path().wstring();
  NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_Init_with_ProjectID(kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.1",
                                                            dataPath.c_str(), ctx.instance, ctx.physical, ctx.device,
                                                            vkGetInstanceProcAddr, vkGetDeviceProcAddr);
  if (NVSDK_NGX_FAILED(r)) {
    // Algunos drivers solo aceptan ApplicationId: segundo intento
    r = NVSDK_NGX_VULKAN_Init(kAppId, dataPath.c_str(), ctx.instance, ctx.physical, ctx.device,
                              vkGetInstanceProcAddr, vkGetDeviceProcAddr);
  }
  if (NVSDK_NGX_FAILED(r)) {
    status_ = "NVSDK_NGX_VULKAN_Init falló: " + ngxError(r);
    return false;
  }
  ngxInitialized_ = true;
  NVSDK_NGX_Parameter* params = nullptr;
  r = NVSDK_NGX_VULKAN_GetCapabilityParameters(&params);
  if (NVSDK_NGX_FAILED(r) || !params) {
    status_ = "GetCapabilityParameters falló: " + ngxError(r);
    return false;
  }
  params_ = params;

  int needsUpdate = 0;
  unsigned int minMajor = 0, minMinor = 0;
  if (NVSDK_NGX_SUCCEED(params->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needsUpdate)) &&
      needsUpdate) {
    params->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMajor, &minMajor);
    params->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMinor, &minMinor);
    status_ = "Driver demasiado antiguo para DLSS-RR: se requiere >= " + std::to_string(minMajor) + "." +
              std::to_string(minMinor);
    return false;
  }
  int supported = 0;
  if (NVSDK_NGX_FAILED(params->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &supported)) || !supported) {
    status_ = "DLSS-RR no disponible en esta GPU/driver (NGX: SuperSamplingDenoising_Available=0)";
    return false;
  }
  int initRes = 0;
  if (NVSDK_NGX_FAILED(params->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &initRes)) || !initRes) {
    status_ = "NGX denegó la inicialización de DLSS-RR (¿falta nvngx_dlssd.dll junto al .exe?)";
    return false;
  }
  available_ = true;
  status_ = "Disponible (sin feature creada aún)";
  return true;
}

void DlssRR::destroy() {
  if (!ctx_) return;
  if (handle_) NVSDK_NGX_VULKAN_ReleaseFeature(static_cast<NVSDK_NGX_Handle*>(handle_));
  if (params_) NVSDK_NGX_VULKAN_DestroyParameters(static_cast<NVSDK_NGX_Parameter*>(params_));
  if (ngxInitialized_) NVSDK_NGX_VULKAN_Shutdown1(ctx_->device);
  handle_ = params_ = nullptr;
  ngxInitialized_ = false;
  available_ = false;
}

bool DlssRR::ensureFeature(VkExtent2D rs, VkExtent2D os, int preset) {
  if (!available_) return false;
  if (handle_ && rs.width == featRender_.width && rs.height == featRender_.height && os.width == featOutput_.width &&
      os.height == featOutput_.height && preset == featPreset_)
    return true;
  vkDeviceWaitIdle(ctx_->device);
  if (handle_) {
    NVSDK_NGX_VULKAN_ReleaseFeature(static_cast<NVSDK_NGX_Handle*>(handle_));
    handle_ = nullptr;
  }
  auto* params = static_cast<NVSDK_NGX_Parameter*>(params_);
  // El hint se aplica por modo de calidad: se fija en todos para que valga sea cual sea la escala
  for (const char* mode : {NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance})
    NVSDK_NGX_Parameter_SetUI(params, mode, unsigned(preset));
  NVSDK_NGX_DLSSD_Create_Params cp{};
  cp.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
  cp.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;   // rugosidad en normal.w
  cp.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_Linear;          // profundidad lineal en espacio vista
  cp.InWidth = rs.width;
  cp.InHeight = rs.height;
  cp.InTargetWidth = os.width;
  cp.InTargetHeight = os.height;
  cp.InPerfQualityValue = NVSDK_NGX_PerfQuality_Value_MaxQuality;
  cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
  VkCommandBuffer cmd = ctx_->beginOneTime();
  NVSDK_NGX_Handle* h = nullptr;
  NVSDK_NGX_Result r = NGX_VULKAN_CREATE_DLSSD_EXT1(ctx_->device, cmd, 1, 1, &h, params, &cp);
  ctx_->endOneTime(cmd);
  if (NVSDK_NGX_FAILED(r)) {
    status_ = "Crear feature DLSS-RR falló: " + ngxError(r);
    available_ = false;
    return false;
  }
  handle_ = h;
  featRender_ = rs;
  featOutput_ = os;
  featPreset_ = preset;
  status_ = std::string("Activo (") + presetName(preset) + "): " + std::to_string(rs.width) + "x" + std::to_string(rs.height) + " -> " +
            std::to_string(os.width) + "x" + std::to_string(os.height);
  return true;
}

bool DlssRR::evaluate(VkCommandBuffer cmd, RenderTarget& t, const glm::mat4& view, const glm::mat4& proj,
                      glm::vec2 jitter, bool reset, float frameMs) {
  if (!available_ || !handle_) return false;
  VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  auto res = [&](Image& img, VkExtent2D e, bool rw) {
    return NVSDK_NGX_Create_ImageView_Resource_VK(img.view, img.image, range, img.format, e.width, e.height, rw);
  };
  NVSDK_NGX_Resource_VK color = res(t.color, t.renderSize, false);
  NVSDK_NGX_Resource_VK out = res(t.dlssOut, t.outputSize, true);
  NVSDK_NGX_Resource_VK albedo = res(t.albedo, t.renderSize, false);
  NVSDK_NGX_Resource_VK spec = res(t.specAlbedo, t.renderSize, false);
  NVSDK_NGX_Resource_VK normal = res(t.normal, t.renderSize, false);
  NVSDK_NGX_Resource_VK depth = res(t.depth, t.renderSize, false);
  NVSDK_NGX_Resource_VK motion = res(t.motion, t.renderSize, false);

  // NGX espera matrices en fila mayor
  glm::mat4 viewRM = glm::transpose(view), projRM = glm::transpose(proj);
  NVSDK_NGX_VK_DLSSD_Eval_Params ep{};
  ep.pInColor = &color;
  ep.pInOutput = &out;
  ep.pInDiffuseAlbedo = &albedo;
  ep.pInSpecularAlbedo = &spec;
  ep.pInNormals = &normal;
  ep.pInRoughness = &normal;  // modo Packed
  ep.pInDepth = &depth;
  ep.pInMotionVectors = &motion;
  // Convención: la muestra se toma en (píxel + 0.5 + jitter), en píxeles de render, y NGX
  // espera el offset con el signo contrario (igual que vk_gltf_renderer). Verificado en una
  // RTX 3060: con el signo positivo la imagen "tiembla". MCRT_DLSS_JITTER_SIGN=1 lo revierte.
  static const float jsign = [] {
    const char* e = std::getenv("MCRT_DLSS_JITTER_SIGN");
    return (e && std::atof(e) > 0.0) ? 1.0f : -1.0f;
  }();
  ep.InJitterOffsetX = jitter.x * jsign;
  ep.InJitterOffsetY = jitter.y * jsign;
  ep.InMVScaleX = 1.0f;
  ep.InMVScaleY = 1.0f;
  ep.InRenderSubrectDimensions = {t.renderSize.width, t.renderSize.height};
  ep.InReset = reset ? 1 : 0;
  ep.InFrameTimeDeltaInMsec = frameMs;
  ep.pInWorldToViewMatrix = glm::value_ptr(viewRM);
  ep.pInViewToClipMatrix = glm::value_ptr(projRM);
  memoryBarrier(cmd);
  NVSDK_NGX_Result r = NGX_VULKAN_EVALUATE_DLSSD_EXT(cmd, static_cast<NVSDK_NGX_Handle*>(handle_),
                                                     static_cast<NVSDK_NGX_Parameter*>(params_), &ep);
  memoryBarrier(cmd);
  if (NVSDK_NGX_FAILED(r)) {
    status_ = "Evaluate DLSS-RR falló: " + ngxError(r);
    return false;
  }
  return true;
}
#endif

}  // namespace mcrt
