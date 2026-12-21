#include "renderer/Resources.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>


namespace mcrt {

namespace {
std::atomic<uint64_t> g_vramByCategory[int(AllocCategory::Count)];
thread_local AllocCategory t_allocCategory = AllocCategory::Other;
void accountAlloc(AllocCategory c, uint64_t bytes, bool add) {
  if (!bytes) return;
  if (add) g_vramByCategory[int(c)].fetch_add(bytes, std::memory_order_relaxed);
  else g_vramByCategory[int(c)].fetch_sub(bytes, std::memory_order_relaxed);
}
}  // namespace

AllocTag::AllocTag(AllocCategory c) : prev_(t_allocCategory) { t_allocCategory = c; }
AllocTag::~AllocTag() { t_allocCategory = prev_; }

VramBreakdown vramBreakdown() {
  VramBreakdown v;
  for (int i = 0; i < int(AllocCategory::Count); ++i) {
    v.bytes[i] = g_vramByCategory[i].load(std::memory_order_relaxed);
    v.total += v.bytes[i];
  }
  return v;
}

const char* allocCategoryName(AllocCategory c) {
  switch (c) {
    case AllocCategory::Geometry: return "Escena (geometría/vóxeles)";
    case AllocCategory::Accel: return "BVH (BLAS/TLAS)";
    case AllocCategory::Textures: return "Texturas";
    case AllocCategory::Accumulation: return "Acumulación";
    case AllocCategory::Passes: return "Pases/G-buffers";
    case AllocCategory::Denoiser: return "Denoiser (DLSS/OptiX)";
    case AllocCategory::Environment: return "HDRI";
    default: return "Otros";
  }
}

Buffer createBuffer(const VulkanContext& ctx, VkDeviceSize size, VkBufferUsageFlags usage, MemoryUsage mem,
                    bool exportable) {
  Buffer b;
  b.size = size;
  b.exportable = exportable;
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = size ? size : 4;
  bci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
#ifdef _WIN32
  ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#else
  ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
#endif
  if (exportable) bci.pNext = &ext;
  VK_CHECK(vkCreateBuffer(ctx.device, &bci, nullptr, &b.buffer));

  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(ctx.device, b.buffer, &req);
  VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  if (mem == MemoryUsage::CpuToGpu) flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  if (mem == MemoryUsage::GpuToCpu)
    flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
  uint32_t typeIndex = ctx.findMemoryType(req.memoryTypeBits, flags);
  if (mem == MemoryUsage::CpuToGpu && size > (16u << 20)) {
    // Buffers de subida grandes: memoria del sistema, no la VRAM visible por CPU (ReBAR)
    for (uint32_t i = 0; i < ctx.memProps.memoryTypeCount; ++i) {
      VkMemoryPropertyFlags f = ctx.memProps.memoryTypes[i].propertyFlags;
      if ((req.memoryTypeBits & (1u << i)) && (f & flags) == flags && !(f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        typeIndex = i;
        break;
      }
    }
  }

  VkMemoryAllocateFlagsInfo fi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
  fi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkExportMemoryAllocateInfo ei{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
  ei.handleTypes = ext.handleTypes;
  if (exportable) fi.pNext = &ei;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.pNext = &fi;
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = typeIndex;
  if (VkResult r = vkAllocateMemory(ctx.device, &ai, nullptr, &b.memory); r != VK_SUCCESS) {
    vkDestroyBuffer(ctx.device, b.buffer, nullptr);
    b.buffer = VK_NULL_HANDLE;
    vkFail(r, "vkAllocateMemory", __FILE__, __LINE__);
  }
  VK_CHECK(vkBindBufferMemory(ctx.device, b.buffer, b.memory, 0));
  if (ctx.memProps.memoryTypes[typeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
    b.allocBytes = req.size;
    b.allocCategory = t_allocCategory;
    accountAlloc(b.allocCategory, b.allocBytes, true);
  }
  if (mem != MemoryUsage::GpuOnly) VK_CHECK(vkMapMemory(ctx.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
  VkBufferDeviceAddressInfo dai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
  dai.buffer = b.buffer;
  b.address = vkGetBufferDeviceAddress(ctx.device, &dai);
  return b;
}

void destroyBuffer(const VulkanContext& ctx, Buffer& b) {
  accountAlloc(b.allocCategory, b.allocBytes, false);
  if (b.buffer) vkDestroyBuffer(ctx.device, b.buffer, nullptr);
  if (b.memory) vkFreeMemory(ctx.device, b.memory, nullptr);
  b = Buffer{};
}

Buffer createDeviceBuffer(const VulkanContext& ctx, const void* data, VkDeviceSize size, VkBufferUsageFlags usage) {
  return createDeviceBufferFilled(ctx, size, 1, usage, [&](uint8_t* dst, VkDeviceSize off, VkDeviceSize n) {
    if (data) std::memcpy(dst, static_cast<const uint8_t*>(data) + off, size_t(n));
    else std::memset(dst, 0, size_t(n));
  });
}

Buffer createDeviceBufferFilled(const VulkanContext& ctx, VkDeviceSize size, VkDeviceSize elemSize,
                                VkBufferUsageFlags usage, const BufferFill& fill) {
  const bool empty = size == 0;
  if (empty) size = 16;  // los buffers vacíos siguen necesitando un binding válido
  Buffer dst = createBuffer(ctx, size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly);
  // Subida por trozos de ~64 MiB (elementos enteros): no hace falta una copia completa en memoria compartida
  elemSize = std::max<VkDeviceSize>(1, elemSize);
  const VkDeviceSize chunk = std::min<VkDeviceSize>(size, std::max(elemSize, ((64ull << 20) / elemSize) * elemSize));
  Buffer staging;
  try {
    staging = createBuffer(ctx, chunk, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::CpuToGpu);
  } catch (...) {
    destroyBuffer(ctx, dst);
    throw;
  }
  for (VkDeviceSize off = 0; off < size; off += chunk) {
    VkDeviceSize n = std::min(chunk, size - off);
    if (empty) std::memset(staging.mapped, 0, size_t(n));
    else fill(static_cast<uint8_t*>(staging.mapped), off, n);
    VkCommandBuffer cmd = ctx.beginOneTime();
    VkBufferCopy region{0, off, n};
    vkCmdCopyBuffer(cmd, staging.buffer, dst.buffer, 1, &region);
    ctx.endOneTime(cmd);
  }
  destroyBuffer(ctx, staging);
  return dst;
}

Image createImage2D(const VulkanContext& ctx, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage) {
  Image img;
  img.format = format;
  img.extent = {w, h};
  VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = format;
  ici.extent = {w, h, 1};
  ici.mipLevels = 1;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = usage;
  ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VK_CHECK(vkCreateImage(ctx.device, &ici, nullptr, &img.image));
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(ctx.device, img.image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (VkResult r = vkAllocateMemory(ctx.device, &ai, nullptr, &img.memory); r != VK_SUCCESS) {
    vkDestroyImage(ctx.device, img.image, nullptr);  // sin esto la imagen se pierde si vkFail lanza
    img.image = VK_NULL_HANDLE;
    vkFail(r, "vkAllocateMemory", __FILE__, __LINE__);
  }
  VK_CHECK(vkBindImageMemory(ctx.device, img.image, img.memory, 0));
  img.allocBytes = req.size;  // createImage2D siempre es device-local
  img.allocCategory = t_allocCategory;
  accountAlloc(img.allocCategory, img.allocBytes, true);
  VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vci.image = img.image;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = format;
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VK_CHECK(vkCreateImageView(ctx.device, &vci, nullptr, &img.view));
  return img;
}

void destroyImage(const VulkanContext& ctx, Image& img) {
  accountAlloc(img.allocCategory, img.allocBytes, false);
  if (img.view) vkDestroyImageView(ctx.device, img.view, nullptr);
  if (img.image) vkDestroyImage(ctx.device, img.image, nullptr);
  if (img.memory) vkFreeMemory(ctx.device, img.memory, nullptr);
  img = Image{};
}

Image createTextureRGBA8(const VulkanContext& ctx, const uint8_t* rgba, uint32_t w, uint32_t h, bool srgb) {
  Image img = createImage2D(ctx, w, h, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  VkDeviceSize size = VkDeviceSize(w) * h * 4;
  Buffer staging = createBuffer(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::CpuToGpu);
  std::memcpy(staging.mapped, rgba, size_t(size));
  VkCommandBuffer cmd = ctx.beginOneTime();
  transition(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {w, h, 1};
  vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  transition(cmd, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  ctx.endOneTime(cmd);
  destroyBuffer(ctx, staging);
  return img;
}

void updateTextureRGBA8(const VulkanContext& ctx, Image& img, const uint8_t* rgba) {
  VkDeviceSize size = VkDeviceSize(img.extent.width) * img.extent.height * 4;
  Buffer staging = createBuffer(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::CpuToGpu);
  std::memcpy(staging.mapped, rgba, size_t(size));
  VkCommandBuffer cmd = ctx.beginOneTime();
  transition(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {img.extent.width, img.extent.height, 1};
  vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  transition(cmd, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  ctx.endOneTime(cmd);
  destroyBuffer(ctx, staging);
}

void transitionRaw(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout) {
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  b.oldLayout = oldLayout;
  b.newLayout = newLayout;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = 1;
  di.pImageMemoryBarriers = &b;
  vkCmdPipelineBarrier2(cmd, &di);
}

void transition(VkCommandBuffer cmd, Image& img, VkImageLayout newLayout, VkPipelineStageFlags2 srcStage,
                VkPipelineStageFlags2 dstStage) {
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = srcStage;
  b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  b.dstStageMask = dstStage;
  b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  b.oldLayout = img.layout;
  b.newLayout = newLayout;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img.image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = 1;
  di.pImageMemoryBarriers = &b;
  vkCmdPipelineBarrier2(cmd, &di);
  img.layout = newLayout;
}

void memoryBarrier(VkCommandBuffer cmd) {
  VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.memoryBarrierCount = 1;
  di.pMemoryBarriers = &mb;
  vkCmdPipelineBarrier2(cmd, &di);
}

#ifdef _WIN32
void* exportMemoryWin32(const VulkanContext& ctx, const Buffer& b) {
  VkMemoryGetWin32HandleInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
  info.memory = b.memory;
  info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
  HANDLE h = nullptr;
  if (!vkx.getMemoryWin32Handle || vkx.getMemoryWin32Handle(ctx.device, &info, &h) != VK_SUCCESS) return nullptr;
  return h;
}
#else
int exportMemoryFd(const VulkanContext& ctx, const Buffer& b) {
  VkMemoryGetFdInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
  info.memory = b.memory;
  info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
  int fd = -1;
  if (!vkx.getMemoryFd || vkx.getMemoryFd(ctx.device, &info, &fd) != VK_SUCCESS) return -1;
  return fd;
}
#endif

}  // namespace mcrt
