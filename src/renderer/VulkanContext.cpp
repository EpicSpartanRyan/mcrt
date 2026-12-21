#include "renderer/VulkanContext.h"

#include "renderer/DlssRR.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

namespace mcrt {

VkExt vkx;

const char* vkResultName(VkResult r) {
  switch (r) {
#define C(x) case x: return #x;
    C(VK_SUCCESS) C(VK_NOT_READY) C(VK_TIMEOUT) C(VK_INCOMPLETE) C(VK_ERROR_OUT_OF_HOST_MEMORY)
    C(VK_ERROR_OUT_OF_DEVICE_MEMORY) C(VK_ERROR_INITIALIZATION_FAILED) C(VK_ERROR_DEVICE_LOST)
    C(VK_ERROR_MEMORY_MAP_FAILED) C(VK_ERROR_LAYER_NOT_PRESENT) C(VK_ERROR_EXTENSION_NOT_PRESENT)
    C(VK_ERROR_FEATURE_NOT_PRESENT) C(VK_ERROR_INCOMPATIBLE_DRIVER) C(VK_ERROR_TOO_MANY_OBJECTS)
    C(VK_ERROR_FORMAT_NOT_SUPPORTED) C(VK_ERROR_SURFACE_LOST_KHR) C(VK_SUBOPTIMAL_KHR)
    C(VK_ERROR_OUT_OF_DATE_KHR) C(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
#undef C
    default: return "VK_ERROR_?";
  }
}

// Nombres para el log del swapchain: solo los formatos/espacios que pueden salir en una
// superficie de ventana; el resto se imprime con su numero.
static const char* surfaceFormatName(VkFormat f) {
  switch (f) {
    case VK_FORMAT_UNDEFINED: return "VK_FORMAT_UNDEFINED";
    case VK_FORMAT_B8G8R8A8_UNORM: return "VK_FORMAT_B8G8R8A8_UNORM";
    case VK_FORMAT_R8G8B8A8_UNORM: return "VK_FORMAT_R8G8B8A8_UNORM";
    case VK_FORMAT_B8G8R8A8_SRGB: return "VK_FORMAT_B8G8R8A8_SRGB";
    case VK_FORMAT_R8G8B8A8_SRGB: return "VK_FORMAT_R8G8B8A8_SRGB";
    case VK_FORMAT_R16G16B16A16_SFLOAT: return "VK_FORMAT_R16G16B16A16_SFLOAT (scRGB FP16)";
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "VK_FORMAT_A2B10G10R10_UNORM_PACK32 (HDR10)";
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return "VK_FORMAT_A2R10G10B10_UNORM_PACK32 (HDR10)";
    default: return "VK_FORMAT_?";
  }
}
static const char* colorSpaceName(VkColorSpaceKHR c) {
  switch (c) {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR: return "VK_COLOR_SPACE_SRGB_NONLINEAR_KHR (SDR)";
#ifdef VK_EXT_swapchain_colorspace
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return "VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT (scRGB HDR)";
    case VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT: return "VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT (HDR)";
    case VK_COLOR_SPACE_HDR10_ST2084_EXT: return "VK_COLOR_SPACE_HDR10_ST2084_EXT (HDR10 PQ)";
    case VK_COLOR_SPACE_HDR10_HLG_EXT: return "VK_COLOR_SPACE_HDR10_HLG_EXT (HDR)";
    case VK_COLOR_SPACE_BT2020_LINEAR_EXT: return "VK_COLOR_SPACE_BT2020_LINEAR_EXT (HDR)";
#endif
    default: return "VK_COLOR_SPACE_?";
  }
}

static thread_local int g_vkThrow = 0;
VkThrowScope::VkThrowScope() { ++g_vkThrow; }
VkThrowScope::~VkThrowScope() { --g_vkThrow; }

void vkFail(VkResult r, const char* expr, const char* file, int line) {
  std::fprintf(stderr, "[vulkan] %s falló con %s (%d) en %s:%d\n", expr, vkResultName(r), int(r), file, line);
  std::fflush(stderr);
  if (g_vkThrow > 0) throw VkError(r, std::string(vkResultName(r)) + " en " + expr);
  std::abort();
}

uint64_t VulkanContext::deviceMemoryTotal() const {
  uint64_t total = 0;
  for (uint32_t h = 0; h < memProps.memoryHeapCount; ++h)
    if (memProps.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) total = std::max<uint64_t>(total, memProps.memoryHeaps[h].size);
  return total;
}

// Uso y presupuesto (VK_EXT_memory_budget) del heap DEVICE_LOCAL más grande: la VRAM (el BAR
// pequeño no cuenta). heapUsage es el uso de este proceso.
static bool vramBudget(const VulkanContext& c, uint64_t& budgetBytes, uint64_t& usageBytes) {
  if (!c.memoryBudget) return false;
  VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
  VkPhysicalDeviceMemoryProperties2 mp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
  mp.pNext = &budget;
  vkGetPhysicalDeviceMemoryProperties2(c.physical, &mp);
  uint64_t bestSize = 0;
  for (uint32_t h = 0; h < mp.memoryProperties.memoryHeapCount; ++h) {
    if (!(mp.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
    if (mp.memoryProperties.memoryHeaps[h].size <= bestSize) continue;
    bestSize = mp.memoryProperties.memoryHeaps[h].size;
    budgetBytes = budget.heapBudget[h];
    usageBytes = budget.heapUsage[h];
  }
  return bestSize > 0;
}

uint64_t VulkanContext::freeDeviceMemory() const {
  // Pruebas: MCRT_VRAM_LIMIT_MB fija la VRAM libre que se usa en los chequeos de presupuesto
  if (const char* e = std::getenv("MCRT_VRAM_LIMIT_MB"); e && *e) return uint64_t(std::atoll(e)) << 20;
  uint64_t budget = 0, usage = 0;
  if (!vramBudget(*this, budget, usage)) return 0;
  return budget > usage ? budget - usage : 0;
}

uint64_t VulkanContext::deviceMemoryUsage() const {
  uint64_t budget = 0, usage = 0;
  return vramBudget(*this, budget, usage) ? usage : 0;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                    VkDebugUtilsMessageTypeFlagsEXT,
                                                    const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
  if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
    std::fprintf(stderr, "[validation] %s\n", data->pMessage);
  return VK_FALSE;
}

static bool hasExtension(const std::vector<VkExtensionProperties>& list, const char* name) {
  for (auto& e : list)
    if (std::strcmp(e.extensionName, name) == 0) return true;
  return false;
}

bool VulkanContext::init(const ContextCreateInfo& info, std::string& error) {
  // ---------------- Instancia ----------------
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "mcrt";
  app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
  app.pEngineName = "mcrt";
  app.apiVersion = VK_API_VERSION_1_3;

  uint32_t count = 0;
  vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> instAvail(count);
  vkEnumerateInstanceExtensionProperties(nullptr, &count, instAvail.data());

  std::vector<std::string> instExtStr;
  for (auto* e : info.instanceExtensions) instExtStr.push_back(e);
  bool validation = info.validation;
  if (validation && hasExtension(instAvail, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
    instExtStr.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
  else
    validation = false;
#ifdef MCRT_HAS_DLSS
  if (info.requestDlssExtensions) {
    for (auto& e : DlssRR::requiredInstanceExtensions())
      if (hasExtension(instAvail, e.c_str())) instExtStr.push_back(e);
  }
#endif
  if (info.requestExternalMemory && hasExtension(instAvail, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME))
    instExtStr.push_back(VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME);
  // PARA CLAUDE (2026-12-21, Bryan, ronda final): VK_EXT_swapchain_colorspace SI se
  // habilita, pero solo para pedir scRGB FP16 a proposito (ver Swapchain::create):
  // el swapchain SDR de 8 bits recortaba las altas luces tras escalar por W/180
  // (slider 50: todo codigo >209/255 a 255, lava menos roja, tronco/tierra lavados).
  // En scRGB lineal el valor maximo es W/80 (6.0 a slider 100) y FP16 lo guarda sin
  // recorte: preview identica al PNG en todo el rango. Sin formato scRGB ofrecido
  // (pantalla SDR) se cae al camino SDR anterior, intacto.
  if (hasExtension(instAvail, "VK_EXT_swapchain_colorspace"))
    instExtStr.push_back("VK_EXT_swapchain_colorspace");
  // (Historico) VK_EXT_swapchain_colorspace NO se habilitaba nunca,
  // aunque la pida NGX/GLFW. Con ella el driver expone superficies HDR (FP16 scRGB,
  // A2B10 HDR10) y puede respaldar la ventana como HDR en DWM: la preview salia x1.333
  // mas brillante que el PNG y el slider de brillo SDR de Windows no la movia ni un
  // pixel, mientras el visor del PNG si respondia. Sin la extension la superficie es
  // SDR sRGB, el mismo camino de DWM que el PNG. DLSS-RR no presenta: no la necesita
  // (es frame generation quien la usa); si NGX dejara de iniciar sin ella, su estado
  // se ve en la UI y habra que revisarlo, pero no a costa del color de la preview.
  for (size_t i = 0; i < instExtStr.size();) {
    // (literal = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)
    if (false && instExtStr[i] == "VK_EXT_swapchain_colorspace") {
      std::printf("[vulkan] %s pedida pero NO habilitada: swapchain SDR sRGB a la fuerza\n",
                  instExtStr[i].c_str());
      instExtStr.erase(instExtStr.begin() + std::ptrdiff_t(i));
    } else {
      ++i;
    }
  }
  std::sort(instExtStr.begin(), instExtStr.end());
  instExtStr.erase(std::unique(instExtStr.begin(), instExtStr.end()), instExtStr.end());
  // Log de diagnostico (preview HDR, 2026-12-21): que extensiones de instancia van
  // habilitadas de verdad. En el log de Bryan no salio la linea de filtrado de
  // VK_EXT_swapchain_colorspace, o sea que nadie la pidio y nunca estuvo activa;
  // los formatos HDR enumerados no prueban lo contrario (el driver los lista
  // aunque la extension no este habilitada).
  std::printf("[vulkan] extensiones de instancia habilitadas:");
  for (auto& s : instExtStr) std::printf(" %s", s.c_str());
  std::printf("\n");
  std::vector<const char*> instExt;
  for (auto& s : instExtStr) instExt.push_back(s.c_str());

  const char* layer = "VK_LAYER_KHRONOS_validation";
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  ici.enabledExtensionCount = uint32_t(instExt.size());
  ici.ppEnabledExtensionNames = instExt.data();
  if (validation) {
    uint32_t lc = 0;
    vkEnumerateInstanceLayerProperties(&lc, nullptr);
    std::vector<VkLayerProperties> layers(lc);
    vkEnumerateInstanceLayerProperties(&lc, layers.data());
    bool found = std::any_of(layers.begin(), layers.end(), [&](auto& l) { return std::strcmp(l.layerName, layer) == 0; });
    if (found) {
      ici.enabledLayerCount = 1;
      ici.ppEnabledLayerNames = &layer;
    } else {
      std::fprintf(stderr, "[vulkan] capa de validación no instalada; continúo sin ella\n");
    }
  }
  VkResult r = vkCreateInstance(&ici, nullptr, &instance);
  if (r != VK_SUCCESS) {
    error = std::string("vkCreateInstance: ") + vkResultName(r) + " (¿driver Vulkan 1.3 instalado?)";
    return false;
  }
  if (validation) {
    auto fn = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
    VkDebugUtilsMessengerCreateInfoEXT dci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                      VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dci.pfnUserCallback = debugCallback;
    if (fn) fn(instance, &dci, nullptr, &messenger);
  }

  // ---------------- Dispositivo físico ----------------
  vkEnumeratePhysicalDevices(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  vkEnumeratePhysicalDevices(instance, &count, devices.data());
  const char* required[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
  int bestScore = -1;
  std::string rejected;
  for (auto pd : devices) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(pd, &p);
    uint32_t ec = 0;
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &ec, nullptr);
    std::vector<VkExtensionProperties> ext(ec);
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &ec, ext.data());
    bool ok = p.apiVersion >= VK_API_VERSION_1_3;
    for (auto* e : required) ok = ok && hasExtension(ext, e);
    if (info.swapchain) ok = ok && hasExtension(ext, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (!ok) {
      rejected += std::string(" ") + p.deviceName + " (sin ray query/AS o Vulkan<1.3);";
      continue;
    }
    int score = 1;
    if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 100;
    if (p.vendorID == 0x10DE) score += 50;  // NVIDIA
    if (!info.preferredDevice.empty() && std::string(p.deviceName).find(info.preferredDevice) != std::string::npos)
      score += 1000;
    if (score > bestScore) {
      bestScore = score;
      physical = pd;
    }
  }
  if (!physical) {
    error = "No hay GPU con Vulkan 1.3 + VK_KHR_ray_query + VK_KHR_acceleration_structure." + rejected;
    return false;
  }
  vkGetPhysicalDeviceProperties(physical, &props);
  vkGetPhysicalDeviceMemoryProperties(physical, &memProps);
  deviceName = props.deviceName;
  isNvidia = props.vendorID == 0x10DE;

  VkPhysicalDeviceAccelerationStructurePropertiesKHR asp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
  VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  p2.pNext = &asp;
  vkGetPhysicalDeviceProperties2(physical, &p2);
  asScratchAlignment = std::max(1u, asp.minAccelerationStructureScratchOffsetAlignment);

  // ---------------- Cola ----------------
  vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> qf(count);
  vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, qf.data());
  queueFamily = UINT32_MAX;
  for (uint32_t i = 0; i < count; ++i)
    if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
      queueFamily = i;
      break;
    }
  if (queueFamily == UINT32_MAX) {
    error = "No hay cola gráfica+compute";
    return false;
  }

  // ---------------- Extensiones de dispositivo ----------------
  uint32_t ec = 0;
  vkEnumerateDeviceExtensionProperties(physical, nullptr, &ec, nullptr);
  std::vector<VkExtensionProperties> devAvail(ec);
  vkEnumerateDeviceExtensionProperties(physical, nullptr, &ec, devAvail.data());
  std::vector<std::string> devExt(std::begin(required), std::end(required));
  if (info.swapchain) devExt.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  if (hasExtension(devAvail, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
    devExt.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    memoryBudget = true;
  }
#ifdef MCRT_HAS_DLSS
  if (info.requestDlssExtensions && isNvidia) {
    auto ngxExt = DlssRR::requiredDeviceExtensions(instance, physical);
    bool all = !ngxExt.empty();
    for (auto& e : ngxExt) {
      if (hasExtension(devAvail, e.c_str())) devExt.push_back(e);
      else {
        std::fprintf(stderr, "[dlss] extensión requerida por NGX no disponible: %s\n", e.c_str());
        all = false;
      }
    }
    dlssExtensionsEnabled = all;
  }
#endif
  if (info.requestExternalMemory) {
#ifdef _WIN32
    const char* extMem = VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME;
#else
    const char* extMem = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
#endif
    if (hasExtension(devAvail, extMem)) {
      devExt.push_back(extMem);
      externalMemoryEnabled = true;
    }
  }
  std::sort(devExt.begin(), devExt.end());
  devExt.erase(std::unique(devExt.begin(), devExt.end()), devExt.end());
  enabledDeviceExtensions = devExt;
  std::vector<const char*> devExtC;
  for (auto& s : devExt) devExtC.push_back(s.c_str());

  // ---------------- Features ----------------
  VkPhysicalDeviceRayQueryFeaturesKHR rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
  rq.rayQuery = VK_TRUE;
  VkPhysicalDeviceAccelerationStructureFeaturesKHR as{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
  as.accelerationStructure = VK_TRUE;
  as.pNext = &rq;
  VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  f13.dynamicRendering = VK_TRUE;
  f13.synchronization2 = VK_TRUE;
  f13.maintenance4 = VK_TRUE;
  f13.pNext = &as;
  VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  f12.bufferDeviceAddress = VK_TRUE;
  f12.descriptorIndexing = VK_TRUE;
  f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
  f12.runtimeDescriptorArray = VK_TRUE;
  f12.scalarBlockLayout = VK_TRUE;
  f12.timelineSemaphore = VK_TRUE;
  f12.pNext = &f13;
  VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
  f11.pNext = &f12;
  VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  f2.features.shaderInt64 = VK_TRUE;
  f2.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
  f2.pNext = &f11;

  // Comprobar soporte real de las features pedidas
  {
    VkPhysicalDeviceRayQueryFeaturesKHR qrq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR qas{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    qas.pNext = &qrq;
    VkPhysicalDeviceVulkan13Features q13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    q13.pNext = &qas;
    VkPhysicalDeviceVulkan12Features q12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    q12.pNext = &q13;
    VkPhysicalDeviceFeatures2 q2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    q2.pNext = &q12;
    vkGetPhysicalDeviceFeatures2(physical, &q2);
    std::string missing;
    if (!qrq.rayQuery) missing += " rayQuery";
    if (!qas.accelerationStructure) missing += " accelerationStructure";
    if (!q13.dynamicRendering) missing += " dynamicRendering";
    if (!q13.synchronization2) missing += " synchronization2";
    if (!q12.bufferDeviceAddress) missing += " bufferDeviceAddress";
    if (!q12.shaderSampledImageArrayNonUniformIndexing) missing += " nonUniformIndexing";
    if (!missing.empty()) {
      error = "La GPU " + deviceName + " no soporta:" + missing;
      return false;
    }
    f12.scalarBlockLayout = q12.scalarBlockLayout;
    f12.timelineSemaphore = q12.timelineSemaphore;
    // Opcionales para la caché de radiancia SHaRC (atomics de 64 bits y float16 en buffers)
    VkPhysicalDeviceVulkan11Features q11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 q2b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    q2b.pNext = &q11;
    vkGetPhysicalDeviceFeatures2(physical, &q2b);
    sharcFeatures = q12.shaderBufferInt64Atomics && q12.shaderFloat16 && q11.storageBuffer16BitAccess &&
                    q2.features.shaderInt64;
    if (sharcFeatures) {
      f12.shaderBufferInt64Atomics = VK_TRUE;
      f12.shaderFloat16 = VK_TRUE;
      f11.storageBuffer16BitAccess = VK_TRUE;
    }
    f2.features.shaderInt64 = q2.features.shaderInt64;
    f2.features.shaderStorageImageWriteWithoutFormat = q2.features.shaderStorageImageWriteWithoutFormat;
    // PARA CLAUDE (ray cones + BC7, 2026-12-20): anisotropía para los gradientes manuales del
    // shader y compresión BC para el atlas; ambas opcionales con fallback (sin anisotropía el
    // sampler filtra isótropo; sin BC el atlas sube RGBA8 con mips).
    samplerAnisotropy = q2.features.samplerAnisotropy;
    bcCompression = q2.features.textureCompressionBC;
    f2.features.samplerAnisotropy = samplerAnisotropy;
    f2.features.textureCompressionBC = bcCompression;
  }

  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = queueFamily;
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.pNext = &f2;
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = uint32_t(devExtC.size());
  dci.ppEnabledExtensionNames = devExtC.data();
  r = vkCreateDevice(physical, &dci, nullptr, &device);
  if (r != VK_SUCCESS) {
    error = std::string("vkCreateDevice: ") + vkResultName(r);
    return false;
  }
  vkGetDeviceQueue(device, queueFamily, 0, &queue);

  vkx.createAS = (PFN_vkCreateAccelerationStructureKHR)vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR");
  vkx.destroyAS = (PFN_vkDestroyAccelerationStructureKHR)vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR");
  vkx.getASBuildSizes = (PFN_vkGetAccelerationStructureBuildSizesKHR)vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR");
  vkx.cmdBuildAS = (PFN_vkCmdBuildAccelerationStructuresKHR)vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR");
  vkx.getASAddress = (PFN_vkGetAccelerationStructureDeviceAddressKHR)vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR");
  vkx.cmdWriteASProperties = (PFN_vkCmdWriteAccelerationStructuresPropertiesKHR)vkGetDeviceProcAddr(device, "vkCmdWriteAccelerationStructuresPropertiesKHR");
  vkx.cmdCopyAS = (PFN_vkCmdCopyAccelerationStructureKHR)vkGetDeviceProcAddr(device, "vkCmdCopyAccelerationStructureKHR");
#ifdef _WIN32
  vkx.getMemoryWin32Handle = (PFN_vkGetMemoryWin32HandleKHR)vkGetDeviceProcAddr(device, "vkGetMemoryWin32HandleKHR");
#else
  vkx.getMemoryFd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR");
#endif

  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pci.queueFamilyIndex = queueFamily;
  VK_CHECK(vkCreateCommandPool(device, &pci, nullptr, &commandPool));

  std::printf("[vulkan] GPU: %s (driver %u.%u, API %u.%u.%u)%s\n", deviceName.c_str(),
              VK_VERSION_MAJOR(props.driverVersion), VK_VERSION_MINOR(props.driverVersion),
              VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
              VK_API_VERSION_PATCH(props.apiVersion), isNvidia ? " [NVIDIA]" : "");
  return true;
}

void VulkanContext::destroy() {
  if (device) {
    vkDeviceWaitIdle(device);
    if (commandPool) vkDestroyCommandPool(device, commandPool, nullptr);
    vkDestroyDevice(device, nullptr);
  }
  if (messenger) {
    auto fn = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
    if (fn) fn(instance, messenger, nullptr);
  }
  if (instance) vkDestroyInstance(instance, nullptr);
  device = VK_NULL_HANDLE;
  instance = VK_NULL_HANDLE;
}

uint32_t VulkanContext::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags flags) const {
  for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i)
    if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & flags) == flags) return i;
  // Sin coincidencia exacta: aceptar cualquier tipo compatible (p.ej. host-visible sin coherent)
  for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i)
    if (typeBits & (1u << i)) return i;
  return 0;
}

VkCommandBuffer VulkanContext::beginOneTime() const {
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = commandPool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cmd;
  VK_CHECK(vkAllocateCommandBuffers(device, &ai, &cmd));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
  return cmd;
}

void VulkanContext::endOneTime(VkCommandBuffer cmd) const {
  VK_CHECK(vkEndCommandBuffer(cmd));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  VK_CHECK(vkCreateFence(device, &fci, nullptr, &fence));
  VK_CHECK(vkQueueSubmit(queue, 1, &si, fence));
  VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
  vkDestroyFence(device, fence, nullptr);
  vkFreeCommandBuffers(device, commandPool, 1, &cmd);
}

// ---------------------------------------------------------------------------
bool Swapchain::create(VulkanContext& ctx, VkSurfaceKHR surface, uint32_t width, uint32_t height, bool vsync) {
  VkSurfaceCapabilitiesKHR caps;
  VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx.physical, surface, &caps));
  VkBool32 presentOk = VK_FALSE;
  vkGetPhysicalDeviceSurfaceSupportKHR(ctx.physical, ctx.queueFamily, surface, &presentOk);
  if (!presentOk) {
    std::fprintf(stderr, "[vulkan] la cola elegida no puede presentar en la ventana\n");
    return false;
  }
  uint32_t n = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(ctx.physical, surface, &n, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(n);
  vkGetPhysicalDeviceSurfaceFormatsKHR(ctx.physical, surface, &n, formats.data());
  // SDR sRGB a la fuerza (ver la nota en VulkanContext.h): UNORM porque el pase de post
  // ya aplica la gamma de salida, igual que al cuantizar el PNG. NUNCA formats[0] a
  // ciegas: en una pantalla HDR ese puede ser FP16 scRGB o A2B10 HDR10 y la preview
  // deja de coincidir con el PNG (x1.333 medido, slider SDR sin efecto). Si no hay
  // ningun formato SDR de 8 bits se rechaza con la lista en consola en vez de
  // presentar en HDR en silencio.
  const VkFormat kSdrPreference[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                                     VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB};
  VkSurfaceFormatKHR chosen{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
#ifdef VK_EXT_swapchain_colorspace
  // Preferir scRGB FP16 lineal: post.comp escribe lin*(W/80), DWM lo muestra a
  // valor absoluto (1.0 = 80 nits) y el PNG SDR compuesto se muestra a W nits
  // para codigo 1.0: identicos a cualquier slider, sin recorte de 8 bits.
  for (auto f : formats)
    if (f.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
        f.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
      chosen = f;
#endif
  if (formats.size() == 1 && formats[0].format == VK_FORMAT_UNDEFINED) {
    chosen.format = VK_FORMAT_B8G8R8A8_UNORM;  // la superficie acepta cualquiera
  } else if (chosen.format == VK_FORMAT_UNDEFINED) {
    for (VkFormat want : kSdrPreference) {
      for (auto f : formats)
        if (f.format == want && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) chosen = f;
      if (chosen.format != VK_FORMAT_UNDEFINED) break;
    }
  }
  if (chosen.format == VK_FORMAT_UNDEFINED) {
    std::fprintf(stderr, "[vulkan] sin formato SDR sRGB de 8 bits; formatos ofrecidos:\n");
    for (auto f : formats)
      std::fprintf(stderr, "  %s (%d) + %s (%d)\n", surfaceFormatName(f.format), int(f.format),
                   colorSpaceName(f.colorSpace), int(f.colorSpace));
    std::fprintf(stderr, "[vulkan] no presento en HDR en silencio: la preview no coincidiria con el PNG\n");
    return false;
  }
  if (chosen.format == VK_FORMAT_B8G8R8A8_SRGB || chosen.format == VK_FORMAT_R8G8B8A8_SRGB)
    std::fprintf(stderr,
                 "[vulkan] AVISO: solo hay swapchain _SRGB; el blit codificara sRGB otra vez "
                 "sobre la gamma del post (preview mas clara que el PNG)\n");
  const bool changed = !handle || format != chosen.format || colorSpace != chosen.colorSpace;
  format = chosen.format;
  colorSpace = chosen.colorSpace;
  scRgb = format == VK_FORMAT_R16G16B16A16_SFLOAT;
  sdr = !scRgb;
  info = std::string(scRgb ? "scRGB FP16 lineal (" : "SDR sRGB (") + surfaceFormatName(format) + ")";
  if (changed) {
    std::printf("[vulkan] swapchain %s: %s + %s (ofrecidos:", scRgb ? "scRGB" : "SDR", surfaceFormatName(format),
                colorSpaceName(colorSpace));
    for (auto f : formats) std::printf(" %s/%d", surfaceFormatName(f.format), int(f.colorSpace));
    std::printf(")\n");
  }

  vkGetPhysicalDeviceSurfacePresentModesKHR(ctx.physical, surface, &n, nullptr);
  std::vector<VkPresentModeKHR> modes(n);
  vkGetPhysicalDeviceSurfacePresentModesKHR(ctx.physical, surface, &n, modes.data());
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  if (!vsync)
    for (auto m : modes)
      if (m == VK_PRESENT_MODE_MAILBOX_KHR || m == VK_PRESENT_MODE_IMMEDIATE_KHR) {
        mode = m;
        if (m == VK_PRESENT_MODE_MAILBOX_KHR) break;
      }

  extent = caps.currentExtent;
  if (extent.width == UINT32_MAX) {
    extent.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
    extent.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
  }
  if (extent.width == 0 || extent.height == 0) return false;

  uint32_t imageCount = std::max(caps.minImageCount + 1, 3u);
  if (caps.maxImageCount) imageCount = std::min(imageCount, caps.maxImageCount);

  VkSwapchainKHR old = handle;
  VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  sci.surface = surface;
  sci.minImageCount = imageCount;
  sci.imageFormat = chosen.format;
  sci.imageColorSpace = chosen.colorSpace;
  sci.imageExtent = extent;
  sci.imageArrayLayers = 1;
  sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  sci.preTransform = caps.currentTransform;
  // PARA CLAUDE (2026-12-21, Bryan, segunda vuelta): con el swapchain ya SDR
  // (B8G8R8A8_UNORM + SRGB_NONLINEAR confirmado en su log) el slider de brillo SDR
  // de Windows seguia sin mover la preview ni un pixel, solo el marco. Formal:
  // UNORM+SRGB_NONLINEAR es el swapchain SDR canonico y cambiar el tier a _SRGB
  // NO esta apoyado: el blit a un formato _SRGB codifica sRGB sobre la gamma 2.2
  // que ya aplica post.comp (doble gamma, preview distinta del PNG). La extension
  // VK_EXT_swapchain_colorspace tampoco era la causa: en su log no aparece la linea
  // de filtrado (nadie la pidio; ni NGX ni GLFW) y el driver enumera formatos HDR
  // aunque la extension no este habilitada (solo usarlos exige habilitarla).
  // Lo que queda: la ventana salta la composicion de DWM (MPO / independent flip:
  // compositeAlpha OPAQUE + FIFO + alfa=1 en todo el frame la hacen elegible) y con
  // ella el escalado al nivel de blanco SDR que si recibe el visor del PNG; o un
  // filtro RTX HDR de la NVIDIA App sobre mcrt.exe, cuya firma es identica (slider
  // sin efecto) y que ningun codigo puede apagar. PRE_MULTIPLIED obliga a DWM a
  // componer la ventana (no puede asumir opaca): con alfa=1 el resultado es el
  // mismo pixel, pero por el camino SDR compuesto. Si aun asi el slider no la
  // mueve, es RTX HDR/filtro externo, no el swapchain.
  if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR)
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
  else
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  sci.presentMode = mode;
  if (changed)
    std::printf("[vulkan] present: modo %d, compositeAlpha 0x%x (soportados 0x%x), imagenes %u\n",
                int(mode), unsigned(sci.compositeAlpha), unsigned(caps.supportedCompositeAlpha),
                imageCount);
  sci.clipped = VK_TRUE;
  sci.oldSwapchain = old;
  VK_CHECK(vkCreateSwapchainKHR(ctx.device, &sci, nullptr, &handle));
  if (old) {
    for (auto v : views) vkDestroyImageView(ctx.device, v, nullptr);
    for (auto s : renderDone) vkDestroySemaphore(ctx.device, s, nullptr);
    vkDestroySwapchainKHR(ctx.device, old, nullptr);
  }

  vkGetSwapchainImagesKHR(ctx.device, handle, &n, nullptr);
  images.resize(n);
  vkGetSwapchainImagesKHR(ctx.device, handle, &n, images.data());
  views.resize(n);
  renderDone.resize(n);
  for (uint32_t i = 0; i < n; ++i) {
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = images[i];
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VK_CHECK(vkCreateImageView(ctx.device, &vci, nullptr, &views[i]));
    VkSemaphoreCreateInfo sci2{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VK_CHECK(vkCreateSemaphore(ctx.device, &sci2, nullptr, &renderDone[i]));
  }
  return true;
}

void Swapchain::destroy(VulkanContext& ctx) {
  for (auto v : views) vkDestroyImageView(ctx.device, v, nullptr);
  for (auto s : renderDone) vkDestroySemaphore(ctx.device, s, nullptr);
  views.clear();
  renderDone.clear();
  images.clear();
  if (handle) vkDestroySwapchainKHR(ctx.device, handle, nullptr);
  handle = VK_NULL_HANDLE;
}

}  // namespace mcrt
