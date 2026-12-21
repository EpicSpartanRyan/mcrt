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

namespace {

bool writeBytes(const std::string& path, const std::vector<uint8_t>& bytes) {
  std::ofstream f(u8path(path), std::ios::binary);
  return !bytes.empty() && f &&
         f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

void appendBytes(void* c, void* data, int size) {
  auto* v = static_cast<std::vector<uint8_t>*>(c);
  v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
}

}  // namespace

std::string jpgSiblingPath(const std::string& pngPath) {
  std::string base = pngPath;
  const size_t dot = base.find_last_of('.');
  const size_t slash = base.find_last_of("/\\");
  if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base.resize(dot);
  std::string jpg = base + ".jpg";
  if (jpg == pngPath) jpg = base + "_web.jpg";  // salida pedida ya como .jpg: no pisar el PNG
  return jpg;
}

bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                  const std::string& metaJson) {
  std::string jpgPath, jpgError;
  return saveImagePngAndJpg(ctx, img, path, error, metaJson, jpgPath, jpgError, false);
}

bool saveImagePngAndJpg(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                        const std::string& metaJson, std::string& jpgPath, std::string& jpgError, bool withJpg) {
  const uint32_t w = img.extent.width, h = img.extent.height;
  std::vector<uint8_t> pixels;
  readImageRgba(ctx, img, pixels);
  std::vector<uint8_t> png;
  stbi_write_png_to_func(appendBytes, &png, int(w), int(h), 4, pixels.data(), int(w * 4));
  if (!metaJson.empty()) png = pngWithText(png, "mcrt", metaJson);
  if (!writeBytes(path, png)) {
    error = "No se pudo escribir " + path;
    return false;
  }
  // PARA CLAUDE (2026-12-20, Bryan): junto al PNG sale un JPG SDR de la misma imagen
  // tonemapeada, para web (el JPG normal no lleva HDR; Bryan lo aceptó así). Calidad 92 a
  // propósito: stb_image_write usa submuestreo de croma 4:2:0 hasta calidad 90 y 4:4:4 por
  // encima, y en pixel art el 4:2:0 sangra los colores de los bordes. Si se toca la calidad,
  // mantenerla > 90 o se pierde el 4:4:4. El JPG no lleva los ajustes dentro (eso sigue
  // siendo solo del PNG, chunk iTXt "mcrt"). stbi_write_jpg_to_func no acepta stride, así
  // que se empaqueta RGB sin alfa.
  jpgPath.clear();
  jpgError.clear();
  if (!withJpg) return true;
  jpgPath = jpgSiblingPath(path);
  std::vector<uint8_t> rgb(size_t(w) * h * 3);
  for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
    rgb[i * 3] = pixels[i * 4];
    rgb[i * 3 + 1] = pixels[i * 4 + 1];
    rgb[i * 3 + 2] = pixels[i * 4 + 2];
  }
  std::vector<uint8_t> jpg;
  const int ok = stbi_write_jpg_to_func(appendBytes, &jpg, int(w), int(h), 3, rgb.data(), 92);
  if (!ok || !writeBytes(jpgPath, jpg)) {
    jpgError = "No se pudo escribir " + jpgPath;
    jpgPath.clear();
  }
  return true;
}

}  // namespace mcrt
