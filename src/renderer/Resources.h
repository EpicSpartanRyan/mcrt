#pragma once
// Buffers e imágenes con memoria dedicada (escenas de tamaño moderado: no hace falta VMA).
#include "renderer/VulkanContext.h"

#include <cstddef>
#include <cstdint>
#include <functional>

namespace mcrt {

// Nerd statistics: cada asignación device-local se etiqueta con una categoría y se contabiliza
// con su tamaño real de VkMemoryRequirements (exacto, con alineación del driver). El coste es
// un atómico por crear/destruir recurso; nada por frame.
// PARA CLAUDE: la memoria interna de DLSS (NGX) y OptiX (CUDA) no pasa por aquí y no se
// contabiliza; la UI lo dice y muestra el uso del proceso del driver para contrastar.
enum class AllocCategory : int {
  Geometry = 0,    // escena: vértices/vóxeles, índices, materiales, luces (en escenas pequeñas
                   // puede ser <1 MiB: la UI lo muestra en KiB, no como 0.0 MiB)
  Accel,           // BLAS/TLAS y scratch de construcción
  Textures,        // atlas/texturas de la escena
  Accumulation,    // buffer de acumulación RGBA32F
  Passes,          // G-buffers, bloom, ReSTIR, SHaRC, pases PSD/EXR, LDR
  Denoiser,        // salidas DLSS/OptiX y buffers compartidos con OptiX
  Environment,     // HDRI y sus CDF
  Other,
  Count
};
struct VramBreakdown {
  uint64_t bytes[int(AllocCategory::Count)] = {};
  uint64_t total = 0;
};
VramBreakdown vramBreakdown();
const char* allocCategoryName(AllocCategory c);
// Etiqueta RAII: las asignaciones creadas dentro del ámbito heredan la categoría.
struct AllocTag {
  explicit AllocTag(AllocCategory c);
  ~AllocTag();
  AllocCategory prev_;
};

struct Buffer {
  VkBuffer        buffer = VK_NULL_HANDLE;
  VkDeviceMemory  memory = VK_NULL_HANDLE;
  VkDeviceSize    size = 0;
  VkDeviceAddress address = 0;
  void*           mapped = nullptr;
  bool            exportable = false;
  uint64_t        allocBytes = 0;  // bytes device-local contabilizados (0 = host)
  AllocCategory   allocCategory = AllocCategory::Other;
};

struct Image {
  VkImage        image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView    view = VK_NULL_HANDLE;
  VkFormat       format = VK_FORMAT_UNDEFINED;
  VkExtent2D     extent{};
  uint32_t       mipLevels = 1;
  VkImageLayout  layout = VK_IMAGE_LAYOUT_UNDEFINED;
  uint64_t       allocBytes = 0;
  AllocCategory  allocCategory = AllocCategory::Other;
};

enum class MemoryUsage { GpuOnly, CpuToGpu, GpuToCpu };

Buffer createBuffer(const VulkanContext& ctx, VkDeviceSize size, VkBufferUsageFlags usage, MemoryUsage mem,
                    bool exportable = false);
void   destroyBuffer(const VulkanContext& ctx, Buffer& b);
// Sube datos a un buffer GPU-only mediante staging (síncrono).
Buffer createDeviceBuffer(const VulkanContext& ctx, const void* data, VkDeviceSize size, VkBufferUsageFlags usage);
// Igual, pero el contenido lo escribe 'fill' directamente en la memoria de subida, por trozos de
// elementos enteros de 'elemSize' bytes (sin una copia completa en RAM): fill(destino, primer byte, bytes).
using BufferFill = std::function<void(uint8_t* dst, VkDeviceSize offset, VkDeviceSize bytes)>;
Buffer createDeviceBufferFilled(const VulkanContext& ctx, VkDeviceSize size, VkDeviceSize elemSize,
                                VkBufferUsageFlags usage, const BufferFill& fill);

Image createImage2D(const VulkanContext& ctx, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage,
                    uint32_t mipLevels = 1);
void  destroyImage(const VulkanContext& ctx, Image& img);
// compress=true: atlas de escena con cadena de mips generada en CPU; BC7 solo si la casilla
// supera 16 px (packs HD), RGBA8 con mips en vanilla o si la GPU no soporta BC (ver el
// PARA CLAUDE del artefacto de borde en Resources.cpp). Sin comprimir: un solo nivel (UI).
Image createTextureRGBA8(const VulkanContext& ctx, const uint8_t* rgba, uint32_t w, uint32_t h, bool srgb,
                         bool compress = false, uint32_t tileTexels = 16);
// Reemplaza el contenido de una textura de createTextureRGBA8 del mismo tamaño (síncrono).
void  updateTextureRGBA8(const VulkanContext& ctx, Image& img, const uint8_t* rgba);

// Barrera de imagen (synchronization2) con transición de layout; actualiza img.layout.
void transition(VkCommandBuffer cmd, Image& img, VkImageLayout newLayout,
                VkPipelineStageFlags2 srcStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                VkPipelineStageFlags2 dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
void transitionRaw(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout);
void memoryBarrier(VkCommandBuffer cmd);  // barrera global completa (simple y correcta)

#ifdef _WIN32
void* exportMemoryWin32(const VulkanContext& ctx, const Buffer& b);
#else
int exportMemoryFd(const VulkanContext& ctx, const Buffer& b);
#endif

}  // namespace mcrt
