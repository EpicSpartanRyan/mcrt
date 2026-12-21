#include "renderer/Resources.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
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

Image createImage2D(const VulkanContext& ctx, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage,
                    uint32_t mipLevels) {
  Image img;
  img.format = format;
  img.extent = {w, h};
  img.mipLevels = mipLevels;
  VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = format;
  ici.extent = {w, h, 1};
  ici.mipLevels = mipLevels;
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
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mipLevels, 0, 1};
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

namespace {
// PARA CLAUDE (BC7, 2026-12-20, pedido de Bryan): encoder BC7 mínimo propio, solo modo 6
// (un subconjunto, extremos RGBA de 7 bits + p-bits, índices de 4 bits). Sin dependencia
// nueva. Calidad: extremos min/max por canal y proyección al segmento; en pixel art de
// colores planos el error es de ~1 nivel (extremos de 7 bits), y a cambio el atlas ocupa
// 1 byte/texel + mips (antes 4 sin mips) y el muestreo lejano lee mips pequeños con mucha
// más coherencia de caché. Si algún día se quiere calidad máxima (modos 0-5, búsqueda de
// particiones), bc7enc (richgel999, dominio público) es el reemplazo natural; actualizar
// THIRD_PARTY_NOTICES.md si se mete. Los mips se generan en CPU con promedio 2x2 ponderado
// por alfa (color lineal si sRGB) y se capan a 8 niveles: más allá, las casillas vecinas
// del atlas se mezclan entre sí (bleeding) y el tile ya es sub-texel.
struct Bc7Writer {
  uint64_t lo = 0, hi = 0;
  int bits = 0;
  void put(uint64_t v, int n) {
    if (bits < 64) {
      lo |= v << bits;
      if (bits + n > 64) hi |= v >> (64 - bits);
    } else {
      hi |= v << (bits - 64);
    }
    bits += n;
  }
};
void encodeBc7Block(const uint8_t px[16][4], uint8_t out[16]) {
  static const int kWeights[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
  int mn[4] = {255, 255, 255, 255}, mx[4] = {0, 0, 0, 0};
  for (int i = 0; i < 16; ++i)
    for (int c = 0; c < 4; ++c) {
      mn[c] = std::min(mn[c], int(px[i][c]));
      mx[c] = std::max(mx[c], int(px[i][c]));
    }
  // Extremos de 7 bits + p-bit: valor reconstruido = (v<<1)|p (8 bits exactos)
  int e0[4], e1[4], p0 = 0, p1 = 0;
  for (int c = 0; c < 4; ++c) {
    e0[c] = mn[c] >> 1;
    e1[c] = mx[c] >> 1;
  }
  // p-bits: la combinación que deja los extremos reconstruidos más cerca de min/max
  int bestErr = 1 << 30;
  for (int a = 0; a < 2; ++a)
    for (int b = 0; b < 2; ++b) {
      int err = 0;
      for (int c = 0; c < 4; ++c) {
        int d0 = ((e0[c] << 1) | a) - mn[c], d1 = ((e1[c] << 1) | b) - mx[c];
        err += d0 * d0 + d1 * d1;
      }
      if (err < bestErr) { bestErr = err; p0 = a; p1 = b; }
    }
  int r0[4], r1[4];
  for (int c = 0; c < 4; ++c) {
    r0[c] = (e0[c] << 1) | p0;
    r1[c] = (e1[c] << 1) | p1;
  }
  // Índices: proyección sobre el segmento r0->r1
  int d[4], len2 = 0, idx[16];
  for (int c = 0; c < 4; ++c) { d[c] = r1[c] - r0[c]; len2 += d[c] * d[c]; }
  for (int i = 0; i < 16; ++i) {
    idx[i] = 0;
    if (len2 > 0) {
      int dot = 0;
      for (int c = 0; c < 4; ++c) dot += (int(px[i][c]) - r0[c]) * d[c];
      float t = std::clamp(float(dot) / float(len2), 0.0f, 1.0f);
      float best = 1e30f;
      for (int k = 0; k < 16; ++k) {
        float e = t * 64.0f - float(kWeights[k]);
        if (e * e < best) { best = e * e; idx[i] = k; }
      }
    }
  }
  // El primer índice va sin su bit alto (el hardware lo asume 0): si es >= 8 se intercambian
  // los extremos y los índices se espejan (los pesos son simétricos: w[15-k] = 64 - w[k]).
  if (idx[0] >= 8) {
    for (int c = 0; c < 4; ++c) std::swap(e0[c], e1[c]);
    std::swap(p0, p1);
    for (int i = 0; i < 16; ++i) idx[i] = 15 - idx[i];
  }
  Bc7Writer w;
  w.put(1u << 6, 7);  // modo 6 (unario: bit 6)
  for (int c = 0; c < 4; ++c) { w.put(uint64_t(e0[c]), 7); w.put(uint64_t(e1[c]), 7); }
  w.put(uint64_t(p0), 1);
  w.put(uint64_t(p1), 1);
  for (int i = 0; i < 16; ++i) w.put(uint64_t(i == 0 ? (idx[i] & 7) : idx[i]), i == 0 ? 3 : 4);
  std::memcpy(out, &w.lo, 8);
  std::memcpy(out + 8, &w.hi, 8);
}
void encodeBc7(const uint8_t* rgba, uint32_t w, uint32_t h, uint8_t* out) {
  const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
  auto rows = [&](uint32_t y0, uint32_t y1) {
    for (uint32_t by = y0; by < y1; ++by)
      for (uint32_t bx = 0; bx < bw; ++bx) {
        uint8_t px[16][4];
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 4; ++x) {
            uint32_t sx = std::min(bx * 4 + uint32_t(x), w - 1), sy = std::min(by * 4 + uint32_t(y), h - 1);
            std::memcpy(px[y * 4 + x], rgba + (size_t(sy) * w + sx) * 4, 4);
          }
        encodeBc7Block(px, out + (size_t(by) * bw + bx) * 16);
      }
  };
  const uint32_t threads = std::min(bh, std::max(1u, std::thread::hardware_concurrency()));
  if (threads <= 1) { rows(0, bh); return; }
  std::vector<std::thread> pool;
  for (uint32_t i = 0; i < threads; ++i)
    pool.emplace_back(rows, bh * i / threads, bh * (i + 1) / threads);
  for (auto& t : pool) t.join();
}
float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float linearToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }
// Nivel siguiente: promedio 2x2. En color (sRGB) ponderado por alfa (el color de texels
// transparentes no tiñe); en mapas de datos LabPBR el alfa ES un dato (emisión/altura),
// ponderar por él corrompe los demás canales: promedio simple.
std::vector<uint8_t> downsample(const uint8_t* src, uint32_t w, uint32_t h, bool srgb, uint32_t& ow, uint32_t& oh) {
  ow = std::max(1u, w / 2);
  oh = std::max(1u, h / 2);
  std::vector<uint8_t> dst(size_t(ow) * oh * 4);
  for (uint32_t y = 0; y < oh; ++y)
    for (uint32_t x = 0; x < ow; ++x) {
      float acc[4] = {0, 0, 0, 0}, wsum = 0.0f;
      for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx) {
          uint32_t sx = std::min(x * 2 + uint32_t(dx), w - 1), sy = std::min(y * 2 + uint32_t(dy), h - 1);
          const uint8_t* p = src + (size_t(sy) * w + sx) * 4;
          float a = p[3] / 255.0f;
          float wgt = srgb ? a : 1.0f;
          for (int c = 0; c < 3; ++c) {
            float v = p[c] / 255.0f;
            acc[c] += (srgb ? srgbToLinear(v) : v) * wgt;
          }
          acc[3] += a;
          wsum += wgt;
        }
      uint8_t* o = dst.data() + (size_t(y) * ow + x) * 4;
      for (int c = 0; c < 3; ++c) {
        float v = wsum > 0.0f ? acc[c] / wsum : 0.0f;
        o[c] = uint8_t(std::clamp((srgb ? linearToSrgb(v) : v) * 255.0f + 0.5f, 0.0f, 255.0f));
      }
      o[3] = uint8_t(std::clamp(acc[3] * 0.25f * 255.0f + 0.5f, 0.0f, 255.0f));
    }
  return dst;
}
}  // namespace

Image createTextureRGBA8(const VulkanContext& ctx, const uint8_t* rgba, uint32_t w, uint32_t h, bool srgb,
                         bool compress, uint32_t tileTexels) {
  const VkFormat bcFormat = srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
  // PARA CLAUDE (artefacto de borde vanilla, 2026-12-21, veredicto de enjambre con
  // mediciones sobre las capturas de Bryan): BC7 desactivado para casillas de 16 px o
  // menos (atlas vanilla); se mantiene en packs HD. Evidencia: H1 resaltado de bordes
  // y H2 denoiser son solo amplificadores escalares (no explican saturacion 0.41 a
  // 0.16); H3 geometria/AO refutada (lineas dentro de caras coplanares, B-R de -48 a
  // +4); H4 el error BC7 alineado es de unos 2 niveles con signo que no cuadra, pero
  // el desalineado era desconocido; H5 el camino exacto de coneSample se toma en el
  // 100 por ciento de los rayos primarios (rho menor que 1 en toda la cara), asi que
  // el albedo primario es el texel mip0 exacto, identico a pre-PR27 EXCEPTO la
  // decodificacion BC7. Resto logico: BC7 es el unico cambio de albedo que queda en
  // primario. Sin BC7 el atlas vanilla vuelve a RGBA8 con mips (coste unos 4 MiB,
  // despreciable) y los ray cones con bilineal manual quedan intactos; en HD el
  // ahorro de VRAM si importa y el error por bloque se diluye en casillas grandes.
  bool useBc = false;
  if (compress && ctx.bcCompression && tileTexels > 16) {
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(ctx.physical, bcFormat, &fp);
    useBc = (fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) ==
            (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
  }
  // PARA CLAUDE (bleeding persistente, 2026-12-21, captura jjj de Bryan): el clamp de
  // gradientes/UV del shader no bastó porque el color vecino ya venía horneado en los
  // mips profundos. Con casillas vanilla de 16 px sin gutter, en mip 3 la casilla mide
  // 2 px y un bloque BC7 de 4x4 abarca 2x2 casillas: el encoder mezcla sus colores
  // (gris de piedra en el tronco, rejilla en la lava), y en mip 5+ el promedio 2x2 de
  // todo el atlas mezcla casillas directamente. Ningún clamp de UV deshace eso.
  // Corrección: capar la cadena para que la casilla nunca baje de un bloque BC7
  // (16 px -> mips 0..2, casilla de 4 px en el más profundo). Sin BC (RGBA8) el límite
  // es casilla de 1 px (mips 0..4). El sampler clampa el LOD a los niveles que hay.
  uint32_t mipLevels = 1;
  if (compress) {
    const uint32_t minTile = useBc ? 4u : 1u;
    while (mipLevels < 8 && (tileTexels >> mipLevels) >= minTile) ++mipLevels;
  }
  Image img = createImage2D(ctx, w, h,
                            useBc ? bcFormat : (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM),
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, mipLevels);
  // Niveles en CPU (RGBA8) y su subida (BC7 o crudos)
  std::vector<std::vector<uint8_t>> levels;
  std::vector<VkExtent2D> extents;
  levels.emplace_back(rgba, rgba + size_t(w) * h * 4);
  extents.push_back({w, h});
  for (uint32_t i = 1; i < mipLevels; ++i) {
    uint32_t ow, oh;
    levels.push_back(downsample(levels.back().data(), extents.back().width, extents.back().height, srgb, ow, oh));
    extents.push_back({ow, oh});
  }
  std::vector<VkBufferImageCopy> regions;
  VkDeviceSize total = 0;
  std::vector<std::vector<uint8_t>> uploads;
  for (uint32_t i = 0; i < mipLevels; ++i) {
    uint32_t lw = extents[i].width, lh = extents[i].height;
    VkBufferImageCopy region{};
    region.bufferOffset = total;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1};
    region.imageExtent = {lw, lh, 1};
    regions.push_back(region);
    if (useBc) {
      uploads.emplace_back(size_t((lw + 3) / 4) * ((lh + 3) / 4) * 16);
      encodeBc7(levels[i].data(), lw, lh, uploads.back().data());
    } else {
      uploads.push_back(levels[i]);
    }
    total += uploads.back().size();
  }
  Buffer staging = createBuffer(ctx, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::CpuToGpu);
  for (uint32_t i = 0; i < mipLevels; ++i)
    std::memcpy(static_cast<uint8_t*>(staging.mapped) + regions[i].bufferOffset, uploads[i].data(), uploads[i].size());
  VkCommandBuffer cmd = ctx.beginOneTime();
  transition(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         uint32_t(regions.size()), regions.data());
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
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, img.mipLevels, 0, 1};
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
