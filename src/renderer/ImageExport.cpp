#include "renderer/ImageExport.h"

#include "app/PngMeta.h"
#include "convert/Process.h"

#include <glm/gtc/packing.hpp>
#include <stb_image_write.h>

#include <cstring>
#include <fstream>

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

void readImageFloat4(const VulkanContext& ctx, const Image& img, std::vector<float>& rgba) {
  const uint32_t w = img.extent.width, h = img.extent.height;
  const size_t n = size_t(w) * h;
  const uint32_t bpp = img.format == VK_FORMAT_R32G32B32A32_SFLOAT   ? 16u
                       : img.format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8u
                                                                     : 4u;
  Buffer staging = createBuffer(ctx, VkDeviceSize(n) * bpp, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuToCpu);
  VkCommandBuffer cmd = ctx.beginOneTime();
  memoryBarrier(cmd);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {w, h, 1};
  vkCmdCopyImageToBuffer(cmd, img.image, img.layout, staging.buffer, 1, &region);
  ctx.endOneTime(cmd);
  rgba.assign(n * 4, 0.0f);
  if (bpp == 16) {
    std::memcpy(rgba.data(), staging.mapped, n * 16);
  } else if (bpp == 8) {
    const uint16_t* s = static_cast<const uint16_t*>(staging.mapped);
    for (size_t i = 0; i < n * 4; ++i) rgba[i] = glm::unpackHalf1x16(s[i]);
  } else {
    const float* s = static_cast<const float*>(staging.mapped);
    for (size_t i = 0; i < n; ++i) rgba[i * 4] = s[i];
  }
  destroyBuffer(ctx, staging);
}

bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                  const std::string& metaJson) {
  const uint32_t w = img.extent.width, h = img.extent.height;
  std::vector<uint8_t> pixels;
  readImageRgba(ctx, img, pixels);
  std::vector<uint8_t> png;
  stbi_write_png_to_func(
      [](void* c, void* data, int size) {
        auto* v = static_cast<std::vector<uint8_t>*>(c);
        v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
      },
      &png, int(w), int(h), 4, pixels.data(), int(w * 4));
  if (!metaJson.empty()) png = pngWithText(png, "mcrt", metaJson);
  std::ofstream f(u8path(path), std::ios::binary);
  if (png.empty() || !f || !f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()))) {
    error = "No se pudo escribir " + path;
    return false;
  }
  return true;
}

}  // namespace mcrt
