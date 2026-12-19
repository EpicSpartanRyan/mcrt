#include "app/PngMeta.h"

#include "convert/Process.h"

#include <miniz.h>

#include <cstring>
#include <fstream>
#include <iterator>

namespace mcrt {

namespace {
constexpr uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
void put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s));
}
}  // namespace

std::vector<uint8_t> pngWithText(const std::vector<uint8_t>& png, const std::string& key, const std::string& utf8) {
  if (png.size() < 20 || std::memcmp(png.data(), kSig, 8) != 0) return png;
  // Posición del chunk IEND
  size_t pos = 8, iend = png.size();
  while (pos + 12 <= png.size()) {
    const uint32_t len = be32(&png[pos]);
    if (std::memcmp(&png[pos + 4], "IEND", 4) == 0) { iend = pos; break; }
    pos += 12 + size_t(len);
  }
  // iTXt: clave \0, sin comprimir (0, 0), idioma \0, clave traducida \0, texto UTF-8
  std::vector<uint8_t> data(key.begin(), key.end());
  data.insert(data.end(), {0, 0, 0, 0, 0});
  data.insert(data.end(), utf8.begin(), utf8.end());
  std::vector<uint8_t> chunk;
  put32(chunk, uint32_t(data.size()));
  const char type[4] = {'i', 'T', 'X', 't'};
  chunk.insert(chunk.end(), type, type + 4);
  chunk.insert(chunk.end(), data.begin(), data.end());
  const uint32_t crc = uint32_t(mz_crc32(mz_crc32(MZ_CRC32_INIT, chunk.data() + 4, 4), data.data(), data.size()));
  put32(chunk, crc);
  std::vector<uint8_t> out(png.begin(), png.begin() + std::ptrdiff_t(iend));
  out.insert(out.end(), chunk.begin(), chunk.end());
  out.insert(out.end(), png.begin() + std::ptrdiff_t(iend), png.end());
  return out;
}

bool pngReadText(const std::string& path, const std::string& key, std::string& out, std::string& error) {
  std::ifstream f(u8path(path), std::ios::binary);
  if (!f) {
    error = "no se pudo abrir " + path;
    return false;
  }
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < 8 || std::memcmp(b.data(), kSig, 8) != 0) {
    error = "no es un PNG";
    return false;
  }
  size_t pos = 8;
  while (pos + 12 <= b.size()) {
    const uint32_t len = be32(&b[pos]);
    if (pos + 12 + size_t(len) > b.size()) break;
    const char* type = reinterpret_cast<const char*>(&b[pos + 4]);
    const uint8_t* d = &b[pos + 8];
    const bool itxt = std::memcmp(type, "iTXt", 4) == 0, text = std::memcmp(type, "tEXt", 4) == 0;
    if ((itxt || text) && len > key.size() && std::memcmp(d, key.data(), key.size()) == 0 && d[key.size()] == 0) {
      size_t i = key.size() + 1;
      if (itxt) {
        if (i + 2 > len || d[i] != 0) {  // comprimido: no lo escribimos así
          error = "texto comprimido no soportado";
          return false;
        }
        i += 2;
        for (int z = 0; z < 2 && i < len; ++z) {  // idioma y clave traducida
          while (i < len && d[i] != 0) ++i;
          ++i;
        }
      }
      out.assign(reinterpret_cast<const char*>(d) + std::min<size_t>(i, len), reinterpret_cast<const char*>(d) + len);
      return true;
    }
    if (std::memcmp(type, "IEND", 4) == 0) break;
    pos += 12 + size_t(len);
  }
  error = "sin ajustes de mcrt";
  return false;
}

}  // namespace mcrt
