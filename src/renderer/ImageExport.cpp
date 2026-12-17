#include "renderer/ImageExport.h"

#include <stb_image_write.h>

#include <cstring>

#include <vector>

namespace mcrt {

void readImageRgba(const VulkanContext& ctx, const Image& img, std::vector<uint8_t>& pixels) {
  const uint32_t w = img.extent.width, h = img.extent.height;
  Buffer staging = createBuffer(ctx, VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuToCpu);
  VkCommandBuffer cmd = ctx.beginOneTime();
  memoryBarrier(cmd);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {w, h, 1};
  vkCmdCopyImageToBuffer(cmd, img.image, img.layout, staging.buffer, 1, &region);
  ctx.endOneTime(cmd);
  pixels.resize(size_t(w) * h * 4);
  std::memcpy(pixels.data(), staging.mapped, pixels.size());
  destroyBuffer(ctx, staging);
  for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
}

bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error) {
  const uint32_t w = img.extent.width, h = img.extent.height;
  std::vector<uint8_t> pixels;
  readImageRgba(ctx, img, pixels);
  if (!stbi_write_png(path.c_str(), int(w), int(h), 4, pixels.data(), int(w * 4))) {
    error = "No se pudo escribir " + path;
    return false;
  }
  return true;
}

}  // namespace mcrt
