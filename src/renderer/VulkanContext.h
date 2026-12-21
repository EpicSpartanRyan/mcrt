#pragma once
// Instancia, dispositivo, cola y swapchain de Vulkan. Requiere VK_KHR_acceleration_structure
// + VK_KHR_ray_query (RT cores en NVIDIA RTX; también funciona en Mesa lavapipe por software).
#include <vulkan/vulkan.h>

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#define VK_CHECK(x)                                                                         \
  do {                                                                                      \
    VkResult r_ = (x);                                                                      \
    if (r_ != VK_SUCCESS) ::mcrt::vkFail(r_, #x, __FILE__, __LINE__);                        \
  } while (0)

namespace mcrt {

[[noreturn]] void vkFail(VkResult r, const char* expr, const char* file, int line);

// Mientras exista, un fallo de Vulkan lanza VkError en vez de cerrar la app (p. ej. al subir una
// escena que no cabe en la VRAM: se libera lo creado y se muestra el error).
struct VkError : std::runtime_error {
  VkResult result;
  VkError(VkResult r, const std::string& what) : std::runtime_error(what), result(r) {}
};
struct VkThrowScope {
  VkThrowScope();
  ~VkThrowScope();
};
const char* vkResultName(VkResult r);

// Punteros de extensión cargados tras crear el dispositivo.
struct VkExt {
  PFN_vkCreateAccelerationStructureKHR              createAS = nullptr;
  PFN_vkDestroyAccelerationStructureKHR             destroyAS = nullptr;
  PFN_vkGetAccelerationStructureBuildSizesKHR       getASBuildSizes = nullptr;
  PFN_vkCmdBuildAccelerationStructuresKHR           cmdBuildAS = nullptr;
  PFN_vkGetAccelerationStructureDeviceAddressKHR    getASAddress = nullptr;
  PFN_vkCmdWriteAccelerationStructuresPropertiesKHR cmdWriteASProperties = nullptr;
  PFN_vkCmdCopyAccelerationStructureKHR             cmdCopyAS = nullptr;
#ifdef _WIN32
  PFN_vkGetMemoryWin32HandleKHR                     getMemoryWin32Handle = nullptr;
#else
  PFN_vkGetMemoryFdKHR                              getMemoryFd = nullptr;
#endif
};
extern VkExt vkx;

struct ContextCreateInfo {
  std::vector<const char*> instanceExtensions;   // p.ej. las que pide GLFW
  bool                     swapchain = false;
  bool                     validation = false;
  bool                     requestDlssExtensions = false;   // pedir a NGX sus extensiones
  bool                     requestExternalMemory = false;   // interop CUDA para OptiX
  std::string              preferredDevice;                 // subcadena del nombre (opcional)
};

class VulkanContext {
public:
  bool init(const ContextCreateInfo& info, std::string& error);
  void destroy();

  uint32_t        findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags flags) const;
  VkCommandBuffer beginOneTime() const;
  void            endOneTime(VkCommandBuffer cmd) const;   // submit + wait

  VkInstance                       instance = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT         messenger = VK_NULL_HANDLE;
  VkPhysicalDevice                 physical = VK_NULL_HANDLE;
  VkDevice                         device = VK_NULL_HANDLE;
  VkQueue                          queue = VK_NULL_HANDLE;
  uint32_t                         queueFamily = 0;
  VkCommandPool                    commandPool = VK_NULL_HANDLE;
  VkPhysicalDeviceProperties       props{};
  VkPhysicalDeviceMemoryProperties memProps{};
  uint32_t                         asScratchAlignment = 256;
  std::string                      deviceName;
  bool                             isNvidia = false;
  bool                             externalMemoryEnabled = false;
  bool                             dlssExtensionsEnabled = false;
  bool                             sharcFeatures = false;   // int64 atomics + float16 (SHaRC)
  bool                             samplerAnisotropy = false;  // filtrado anisotrópico (ray cones)
  bool                             bcCompression = false;      // BC7 para el atlas de texturas
  bool                             memoryBudget = false;    // VK_EXT_memory_budget
  // VRAM libre estimada (presupuesto - uso en los heaps DEVICE_LOCAL); 0 si no se sabe.
  // MCRT_VRAM_LIMIT_MB la sustituye (pruebas).
  uint64_t                         freeDeviceMemory() const;
  // VRAM usada por este proceso (heapUsage de VK_EXT_memory_budget); 0 si no se sabe
  uint64_t                         deviceMemoryUsage() const;
  uint64_t                         deviceMemoryTotal() const;
  std::vector<std::string>         enabledDeviceExtensions;
};

struct Swapchain {
  bool create(VulkanContext& ctx, VkSurfaceKHR surface, uint32_t width, uint32_t height, bool vsync);
  void destroy(VulkanContext& ctx);

  VkSwapchainKHR           handle = VK_NULL_HANDLE;
  VkFormat                 format = VK_FORMAT_B8G8R8A8_UNORM;
  // PARA CLAUDE (2026-12-21, Bryan): la preview se veia x1.333 mas brillante que el PNG
  // (ganancia neutra, 29.5% de canales recortados vs 2.4%, sin curva gamma) y el slider
  // "Brillo de contenido SDR" de Windows movia el visor del PNG pero no la preview ni un
  // pixel: la ventana se presentaba como HDR (scRGB/HDR10) y DWM no le aplicaba el nivel
  // de blanco SDR. La fuente no era: preview OptiX a 831 spp con DLSS apagado por
  // convergencia, mismos parametros de post y normalizacion exacta que la exportacion.
  // Por eso el swapchain es SDR sRGB a la fuerza (ver Swapchain::create y el filtro de
  // VK_EXT_swapchain_colorspace en VulkanContext::init): mismo camino que el PNG en DWM.
  VkColorSpaceKHR          colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  bool                     sdr = true;   // false en scRGB FP16 (preview lineal, sin recorte 8 bits)
  bool                     scRgb = false;  // R16G16B16A16_SFLOAT + EXTENDED_SRGB_LINEAR
  std::string              info;         // "scRGB FP16 (...)" o "SDR sRGB (...)" para la UI
  VkExtent2D               extent{};
  std::vector<VkImage>     images;
  std::vector<VkImageView> views;
  std::vector<VkSemaphore> renderDone;   // una por imagen (evita reutilizar semáforos en present)
};

}  // namespace mcrt
