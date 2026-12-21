#include "renderer/ImageExport.h"

#include "app/PngMeta.h"
#include "convert/Process.h"

#include <glm/gtc/packing.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>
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

// PARA CLAUDE (2026-12-20, Bryan): nombre de la toma quemado en la esquina inferior izquierda
// del PNG/JPG exportado, para preselección (exporta las tomas a 1080p con pocas muestras, el
// director de arte elige favoritas por el nombre y esas se re-renderizan a 4K). Por eso el
// texto va grande y con placa oscura semitransparente + contorno: tiene que leerse de un
// vistazo a tamaño de preview 1080p, no es una marca de agua sutil. Fuente bitmap 5x7 propia
// (sin dependencias ni archivos de fuente que licenciar/empaquetar); acentos y ñ se pliegan a
// su letra base. Solo PNG/JPG: los pases PSD/EXR salen limpios por otro camino. Si se quiere
// tipografía de verdad, el sitio es burnShotName(): cambiar la fuente sin tocar el resto.
namespace {

using Glyph = std::array<const char*, 7>;

const Glyph* glyphFor(char32_t c) {
  static const std::unordered_map<char32_t, Glyph> kGlyphs = {
      {'A', {".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"}},
      {'B', {"####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."}},
      {'C', {".####", "#....", "#....", "#....", "#....", "#....", ".####"}},
      {'D', {"###..", "#..#.", "#...#", "#...#", "#...#", "#..#.", "###.."}},
      {'E', {"#####", "#....", "#....", "####.", "#....", "#....", "#####"}},
      {'F', {"#####", "#....", "#....", "####.", "#....", "#....", "#...."}},
      {'G', {".####", "#....", "#....", "#.###", "#...#", "#...#", ".###."}},
      {'H', {"#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"}},
      {'I', {".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."}},
      {'J', {"..###", "...#.", "...#.", "...#.", "...#.", "#..#.", ".##.."}},
      {'K', {"#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"}},
      {'L', {"#....", "#....", "#....", "#....", "#....", "#....", "#####"}},
      {'M', {"#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#"}},
      {'N', {"#...#", "##..#", "##..#", "#.#.#", "#..##", "#..##", "#...#"}},
      {'O', {".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."}},
      {'P', {"####.", "#...#", "#...#", "####.", "#....", "#....", "#...."}},
      {'Q', {".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"}},
      {'R', {"####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"}},
      {'S', {".####", "#....", "#....", ".###.", "....#", "....#", "####."}},
      {'T', {"#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."}},
      {'U', {"#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."}},
      {'V', {"#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."}},
      {'W', {"#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"}},
      {'X', {"#...#", ".#.#.", "..#..", "..#..", "..#..", ".#.#.", "#...#"}},
      {'Y', {"#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."}},
      {'Z', {"#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"}},
      {'a', {".....", ".....", ".####", "....#", ".####", "#...#", ".####"}},
      {'b', {"#....", "#....", "####.", "#...#", "#...#", "#...#", "####."}},
      {'c', {".....", ".....", ".####", "#....", "#....", "#....", ".####"}},
      {'d', {"....#", "....#", ".####", "#...#", "#...#", "#...#", ".####"}},
      {'e', {".....", ".....", ".###.", "#...#", "#####", "#....", ".###."}},
      {'f', {"..##.", ".#...", "#####", ".#...", ".#...", ".#...", ".#..."}},
      {'g', {".....", ".####", "#...#", "#...#", ".####", "....#", ".###."}},
      {'h', {"#....", "#....", "####.", "#...#", "#...#", "#...#", "#...#"}},
      {'i', {"..#..", ".....", ".##..", "..#..", "..#..", "..#..", ".###."}},
      {'j', {"...#.", ".....", "..##.", "...#.", "...#.", "...#.", ".##.."}},
      {'k', {"#....", "#....", "#..#.", "#.#..", "##...", "#.#..", "#..#."}},
      {'l', {".##..", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."}},
      {'m', {".....", ".....", "##.#.", "#.#.#", "#.#.#", "#.#.#", "#.#.#"}},
      {'n', {".....", ".....", "####.", "#...#", "#...#", "#...#", "#...#"}},
      {'o', {".....", ".....", ".###.", "#...#", "#...#", "#...#", ".###."}},
      {'p', {".....", ".....", "####.", "#...#", "#...#", "####.", "#...."}},
      {'q', {".....", ".....", ".####", "#...#", "#...#", ".####", "....#"}},
      {'r', {".....", ".....", "#.##.", "##..#", "#....", "#....", "#...."}},
      {'s', {".....", ".....", ".####", "#....", ".###.", "....#", "####."}},
      {'t', {".#...", ".#...", "#####", ".#...", ".#...", ".#..#", "..##."}},
      {'u', {".....", ".....", "#...#", "#...#", "#...#", "#..##", ".##.#"}},
      {'v', {".....", ".....", "#...#", "#...#", "#...#", ".#.#.", "..#.."}},
      {'w', {".....", ".....", "#...#", "#.#.#", "#.#.#", "#.#.#", ".#.#."}},
      {'x', {".....", ".....", "#...#", ".#.#.", "..#..", ".#.#.", "#...#"}},
      {'y', {".....", ".....", "#...#", "#...#", ".####", "....#", ".###."}},
      {'z', {".....", ".....", "#####", "...#.", "..#..", ".#...", "#####"}},
      {'0', {".###.", "#..##", "#.#.#", "##..#", "#...#", "#...#", ".###."}},
      {'1', {"..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."}},
      {'2', {".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"}},
      {'3', {"#####", "...#.", "..#..", "...#.", "....#", "#...#", ".###."}},
      {'4', {"...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."}},
      {'5', {"#####", "#....", "####.", "....#", "....#", "#...#", ".###."}},
      {'6', {"..#..", ".#...", "#....", "####.", "#...#", "#...#", ".###."}},
      {'7', {"#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."}},
      {'8', {".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."}},
      {'9', {".###.", "#...#", "#...#", ".####", "....#", "...#.", "..#.."}},
      {' ', {".....", ".....", ".....", ".....", ".....", ".....", "....."}},
      {'-', {".....", ".....", ".....", "#####", ".....", ".....", "....."}},
      {'_', {".....", ".....", ".....", ".....", ".....", ".....", "#####"}},
      {'.', {".....", ".....", ".....", ".....", ".....", ".##..", ".##.."}},
      {',', {".....", ".....", ".....", ".....", ".##..", ".##..", ".#..."}},
      {':', {".....", ".##..", ".##..", ".....", ".##..", ".##..", "....."}},
      {';', {".....", ".##..", ".##..", ".....", ".##..", ".##..", ".#..."}},
      {'\'', {"..#..", "..#..", ".#...", ".....", ".....", ".....", "....."}},
      {'"', {".#.#.", ".#.#.", ".#.#.", ".....", ".....", ".....", "....."}},
      {'!', {"..#..", "..#..", "..#..", "..#..", "..#..", ".....", "..#.."}},
      {'?', {".###.", "#...#", "....#", "...#.", "..#..", ".....", "..#.."}},
      {'(', {"...#.", "..#..", ".#...", ".#...", ".#...", "..#..", "...#."}},
      {')', {".#...", "..#..", "...#.", "...#.", "...#.", "..#..", ".#..."}},
      {'[', {".####", ".#...", ".#...", ".#...", ".#...", ".#...", ".####"}},
      {']', {"####.", "...#.", "...#.", "...#.", "...#.", "...#.", "####."}},
      {'/', {"....#", "....#", "...#.", "..#..", ".#...", "#....", "#...."}},
      {'\\', {"#....", "#....", ".#...", "..#..", "...#.", "....#", "....#"}},
      {'+', {".....", "..#..", "..#..", "#####", "..#..", "..#..", "....."}},
      {'#', {".#.#.", ".#.#.", "#####", ".#.#.", "#####", ".#.#.", ".#.#."}},
      {'@', {".###.", "#...#", "#.###", "#.#.#", "#.###", "#....", ".###."}},
      {'&', {".#...", "#.#..", "#.#..", ".#...", "#.#.#", "#..#.", ".##.#"}},
      {'%', {"##..#", "##.#.", "....#", "...#.", "..#..", ".#...", "#..##"}},
      {'=', {".....", ".....", "#####", ".....", "#####", ".....", "....."}},
      {'<', {"...#.", "..#..", ".#...", "#....", ".#...", "..#..", "...#."}},
      {'>', {".#...", "..#..", "...#.", "....#", "...#.", "..#..", ".#..."}},
      {'*', {".....", "#.#.#", ".###.", "#####", ".###.", "#.#.#", "....."}},
  };
  const auto it = kGlyphs.find(c);
  return it == kGlyphs.end() ? nullptr : &it->second;
}

// UTF-8 -> codepoints, con acentos/ñ plegados a la letra base (la fuente es ASCII).
std::vector<char32_t> foldText(const std::string& text) {
  std::vector<char32_t> out;
  for (size_t i = 0; i < text.size();) {
    const unsigned char b = static_cast<unsigned char>(text[i]);
    char32_t cp = b;
    size_t n = 1;
    if (b >= 0xF0 && i + 3 < text.size()) { cp = ((b & 0x07) << 18) | ((text[i+1] & 0x3F) << 12) | ((text[i+2] & 0x3F) << 6) | (text[i+3] & 0x3F); n = 4; }
    else if (b >= 0xE0 && i + 2 < text.size()) { cp = ((b & 0x0F) << 12) | ((text[i+1] & 0x3F) << 6) | (text[i+2] & 0x3F); n = 3; }
    else if (b >= 0xC0 && i + 1 < text.size()) { cp = ((b & 0x1F) << 6) | (text[i+1] & 0x3F); n = 2; }
    i += n;
    switch (cp) {  // á é í ó ú ü ñ y mayúsculas
      case 0xE1: case 0xE0: case 0xE4: cp = 'a'; break;
      case 0xE9: case 0xE8: case 0xEB: cp = 'e'; break;
      case 0xED: case 0xEC: case 0xEF: cp = 'i'; break;
      case 0xF3: case 0xF2: case 0xF6: cp = 'o'; break;
      case 0xFA: case 0xF9: case 0xFC: cp = 'u'; break;
      case 0xF1: cp = 'n'; break;
      case 0xC1: case 0xC0: case 0xC4: cp = 'A'; break;
      case 0xC9: case 0xC8: case 0xCB: cp = 'E'; break;
      case 0xCD: case 0xCC: case 0xCF: cp = 'I'; break;
      case 0xD3: case 0xD2: case 0xD6: cp = 'O'; break;
      case 0xDA: case 0xD9: case 0xDC: cp = 'U'; break;
      case 0xD1: cp = 'N'; break;
      case 0xA1: cp = '!'; break;
      case 0xBF: cp = '?'; break;
      default: break;
    }
    out.push_back(glyphFor(cp) ? cp : U'?');
  }
  return out;
}

void burnShotName(std::vector<uint8_t>& pixels, uint32_t w, uint32_t h, const std::string& text) {
  std::vector<char32_t> chars = foldText(text);
  if (chars.empty() || w < 64 || h < 64) return;
  // Alto de texto ~3.5% del alto: a 1080p son ~38 px, legible en preview; a 4K el doble.
  int scale = std::max(2, int(std::lround(double(h) * 0.035 / 7.0)));
  auto textW = [&](size_t n) { return int(n) * 6 * scale - scale; };
  while (scale > 1 && textW(chars.size()) > int(w) - 8 * scale) --scale;
  const int maxChars = std::max(1, (int(w) - 8 * scale) / (6 * scale));
  if (int(chars.size()) > maxChars) {  // nombre larguísimo: recortar con puntos suspensivos
    chars.resize(size_t(maxChars));
    for (size_t i = chars.size() >= 3 ? chars.size() - 3 : 0; i < chars.size(); ++i) chars[i] = '.';
  }
  const int tw = textW(chars.size()), th = 7 * scale;
  const int margin = 3 * scale, pad = 2 * scale;
  const int x0 = margin, y0 = int(h) - margin - th;  // esquina inferior izquierda
  auto blend = [&](int x, int y, int r, int g, int b, int alpha) {
    if (x < 0 || y < 0 || x >= int(w) || y >= int(h)) return;
    uint8_t* px = &pixels[(size_t(y) * w + size_t(x)) * 4];
    px[0] = uint8_t((r * alpha + px[0] * (255 - alpha)) / 255);
    px[1] = uint8_t((g * alpha + px[1] * (255 - alpha)) / 255);
    px[2] = uint8_t((b * alpha + px[2] * (255 - alpha)) / 255);
    px[3] = 255;
  };
  // Placa oscura semitransparente detrás: legible sobre cielo, agua o nieve por igual.
  for (int y = y0 - pad; y < y0 + th + pad; ++y)
    for (int x = x0 - pad; x < x0 + tw + pad; ++x) blend(x, y, 0, 0, 0, 150);
  auto draw = [&](int dx, int dy, int r, int g, int b) {
    for (size_t ci = 0; ci < chars.size(); ++ci) {
      const Glyph* gl = glyphFor(chars[ci]);
      if (!gl) continue;
      for (int gy = 0; gy < 7; ++gy)
        for (int gx = 0; gx < 5; ++gx) {
          if ((*gl)[size_t(gy)][gx] != '#') continue;
          for (int sy = 0; sy < scale; ++sy)
            for (int sx = 0; sx < scale; ++sx)
              blend(x0 + dx + int(ci) * 6 * scale + gx * scale + sx, y0 + dy + gy * scale + sy, r, g, b, 255);
        }
    }
  };
  const int o = std::max(1, scale / 2);  // contorno oscuro en 8 direcciones
  for (int dy = -o; dy <= o; dy += o)
    for (int dx = -o; dx <= o; dx += o)
      if (dx || dy) draw(dx, dy, 0, 0, 0);
  draw(0, 0, 255, 255, 255);
}

}  // namespace

bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                  const std::string& metaJson) {
  std::string jpgPath, jpgError;
  return saveImagePngAndJpg(ctx, img, path, error, metaJson, jpgPath, jpgError, false);
}

bool saveImagePngAndJpg(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                        const std::string& metaJson, std::string& jpgPath, std::string& jpgError, bool withJpg,
                        const std::string& overlayText) {
  const uint32_t w = img.extent.width, h = img.extent.height;
  std::vector<uint8_t> pixels;
  readImageRgba(ctx, img, pixels);
  if (!overlayText.empty()) burnShotName(pixels, w, h, overlayText);  // PNG y JPG; pases limpios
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
