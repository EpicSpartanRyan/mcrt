#include "convert/AnvilWorld.h"

#include "convert/Nbt.h"
#include "convert/Process.h"

#include <miniz.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace mcrt {

namespace {

// ---------------------------------------------------------------------------- zip (miniz)
class ZipFile {
public:
  ~ZipFile() {
    if (open_) mz_zip_reader_end(&zip_);
    if (file_) std::fclose(file_);
  }
  bool open(const std::string& utf8Path, std::string& error) {
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, w.data(), n);
    file_ = _wfopen(w.c_str(), L"rb");
#else
    file_ = std::fopen(utf8Path.c_str(), "rb");
#endif
    if (!file_) {
      error = "No se puede abrir " + utf8Path;
      return false;
    }
    std::memset(&zip_, 0, sizeof(zip_));
    if (!mz_zip_reader_init_cfile(&zip_, file_, 0, 0)) {
      error = "No es un .zip válido: " + std::string(mz_zip_get_error_string(mz_zip_get_last_error(&zip_)));
      return false;
    }
    open_ = true;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip_); ++i) {
      if (mz_zip_reader_is_file_a_directory(&zip_, i)) continue;
      char name[1024];
      mz_zip_reader_get_filename(&zip_, i, name, sizeof(name));
      std::string s(name);
      std::replace(s.begin(), s.end(), '\\', '/');
      names_.push_back({s, i});
    }
    return true;
  }
  const std::vector<std::pair<std::string, mz_uint>>& entries() const { return names_; }
  bool read(mz_uint index, std::vector<uint8_t>& out) {
    size_t size = 0;
    void* p = mz_zip_reader_extract_to_heap(&zip_, index, &size, 0);
    if (!p) return false;
    out.assign(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + size);
    mz_free(p);
    return true;
  }

private:
  mz_zip_archive zip_{};
  FILE* file_ = nullptr;
  bool open_ = false;
  std::vector<std::pair<std::string, mz_uint>> names_;
};

bool endsWith(const std::string& s, const std::string& suf) {
  return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

// Carpeta del mundo dentro del zip: la de level.dat menos profunda.
bool findLevelDat(const ZipFile& z, std::string& prefix, mz_uint& index) {
  size_t bestDepth = SIZE_MAX;
  for (auto& [name, idx] : z.entries()) {
    if (!(name == "level.dat" || endsWith(name, "/level.dat"))) continue;
    if (name.find("/.") != std::string::npos || name.rfind("__MACOSX", 0) == 0) continue;
    size_t depth = size_t(std::count(name.begin(), name.end(), '/'));
    if (depth < bestDepth) {
      bestDepth = depth;
      prefix = name.substr(0, name.size() - 9);
      index = idx;
    }
  }
  return bestDepth != SIZE_MAX;
}

std::string regionDir(const std::string& prefix, const std::string& dimension) {
  if (dimension == "nether") return prefix + "DIM-1/region/";
  if (dimension == "end") return prefix + "DIM1/region/";
  return prefix + "region/";
}

// r.X.Z.mca -> (X, Z)
std::map<std::pair<int, int>, mz_uint> listRegions(const ZipFile& z, const std::string& dir) {
  std::map<std::pair<int, int>, mz_uint> out;
  for (auto& [name, idx] : z.entries()) {
    if (name.rfind(dir, 0) != 0 || !endsWith(name, ".mca")) continue;
    std::string file = name.substr(dir.size());
    int x = 0, zc = 0;
    char tail[8] = {};
    if (file.find('/') == std::string::npos && std::sscanf(file.c_str(), "r.%d.%d.%3s", &x, &zc, tail) == 3 &&
        std::strcmp(tail, "mca") == 0)
      out[{x, zc}] = idx;
  }
  return out;
}

const nbt::Value* levelData(const nbt::Value& root) {
  const nbt::Value* d = root.get("Data");
  return d ? d : &root;
}

// "minecraft:oak_log" + {axis:y} -> "minecraft:oak_log[axis=y]" (propiedades ordenadas)
std::string blockStateString(const nbt::Value& entry) {
  std::string name = entry.str("Name", "minecraft:air");
  const nbt::Value* props = entry.get("Properties");
  if (!props || props->compound.empty()) return name;
  std::vector<std::pair<std::string, std::string>> kv;
  for (auto& [k, v] : props->compound) kv.emplace_back(k, v.tag == nbt::TagString ? v.s : std::to_string(v.i));
  std::sort(kv.begin(), kv.end());
  std::string s = name + "[";
  for (size_t i = 0; i < kv.size(); ++i) s += (i ? "," : "") + kv[i].first + "=" + kv[i].second;
  return s + "]";
}

bool isAir(const std::string& s) {
  return s == "minecraft:air" || s == "minecraft:cave_air" || s == "minecraft:void_air";
}

// Índices de paleta empaquetados en longs (4096 por sección).
void unpackIndices(const std::vector<int64_t>& longs, int bits, bool spanning, std::vector<uint32_t>& out) {
  out.assign(4096, 0);
  const uint64_t mask = (uint64_t(1) << bits) - 1;
  if (!spanning) {  // 1.16+: los valores no cruzan límites de long
    const int perLong = 64 / bits;
    size_t i = 0;
    for (int64_t lv : longs) {
      uint64_t v = uint64_t(lv);
      for (int k = 0; k < perLong && i < 4096; ++k, ++i) {
        out[i] = uint32_t(v & mask);
        v >>= bits;
      }
      if (i >= 4096) break;
    }
    return;
  }
  for (size_t i = 0; i < 4096; ++i) {  // pre-1.16: empaquetado continuo
    size_t bit = i * size_t(bits);
    size_t w = bit / 64, off = bit % 64;
    if (w >= longs.size()) break;
    uint64_t v = uint64_t(longs[w]) >> off;
    if (off + size_t(bits) > 64 && w + 1 < longs.size()) v |= uint64_t(longs[w + 1]) << (64 - off);
    out[i] = uint32_t(v & mask);
  }
}

int bitsFor(size_t paletteSize) {
  int b = 4;
  while ((size_t(1) << b) < paletteSize) ++b;
  return b;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
WorldInfo readWorldInfo(const std::string& zipPath) {
  WorldInfo info;
  ZipFile z;
  std::string err;
  if (!z.open(zipPath, err)) {
    info.error = err;
    return info;
  }
  std::string prefix;
  mz_uint levelIdx = 0;
  if (!findLevelDat(z, prefix, levelIdx)) {
    info.error = "El .zip no contiene level.dat (¿es un mundo de Java Edition?)";
    return info;
  }
  std::vector<uint8_t> raw;
  nbt::Value root;
  if (!z.read(levelIdx, raw) || !nbt::parseCompressed(raw.data(), raw.size(), root, err)) {
    info.error = "level.dat ilegible: " + err;
    return info;
  }
  const nbt::Value* d = levelData(root);
  std::string folder = prefix.empty() ? "" : prefix.substr(0, prefix.size() - 1);
  if (auto slash = folder.rfind('/'); slash != std::string::npos) folder = folder.substr(slash + 1);
  info.name = d->str("LevelName", folder);
  info.dataVersion = int(d->num("DataVersion", 0));
  const nbt::Value* ver = d->get("Version");
  info.version = ver ? ver->str("Name", "") : "";
  if (info.version.empty()) info.version = "DataVersion " + std::to_string(info.dataVersion);
  info.spawnX = int(d->num("SpawnX", 0));
  info.spawnY = int(d->num("SpawnY", 64));
  info.spawnZ = int(d->num("SpawnZ", 0));
  if (const nbt::Value* sp = d->get("spawn")) {  // formato nuevo (1.21.5+): spawn{pos:[x,y,z]}
    if (const nbt::Value* pos = sp->get("pos"); pos && pos->ints.size() == 3) {
      info.spawnX = pos->ints[0];
      info.spawnY = pos->ints[1];
      info.spawnZ = pos->ints[2];
    }
  }
  auto regions = listRegions(z, regionDir(prefix, "overworld"));
  info.regionCount = int(regions.size());
  bool first = true;
  for (auto& [key, idx] : regions) {
    if (first) {
      info.minRegionX = info.maxRegionX = key.first;
      info.minRegionZ = info.maxRegionZ = key.second;
      first = false;
    }
    info.minRegionX = std::min(info.minRegionX, key.first);
    info.maxRegionX = std::max(info.maxRegionX, key.first);
    info.minRegionZ = std::min(info.minRegionZ, key.second);
    info.maxRegionZ = std::max(info.maxRegionZ, key.second);
  }
  info.ok = true;
  return info;
}

// ---------------------------------------------------------------------------------------------
// ---------------------------------------------------------------------------------------------
namespace {

// Mundo abierto una vez para extraer varias cajas: level.dat, lista de regiones y caché de .mca
struct WorldReader {
  ZipFile z;
  int dataVersion = 0;
  std::string description;
  std::map<std::pair<int, int>, mz_uint> regions;
  std::map<std::pair<int, int>, std::vector<uint8_t>> cache;
  std::vector<std::pair<int, int>> order;  // LRU simple

  bool open(const std::string& zipPath, const std::string& dimension, std::string& error) {
    if (!z.open(zipPath, error)) return false;
    std::string prefix;
    mz_uint levelIdx = 0;
    if (!findLevelDat(z, prefix, levelIdx)) {
      error = "El .zip no contiene level.dat (¿es un mundo de Java Edition?)";
      return false;
    }
    std::vector<uint8_t> raw;
    nbt::Value level;
    if (!z.read(levelIdx, raw) || !nbt::parseCompressed(raw.data(), raw.size(), level, error)) return false;
    const nbt::Value* d = levelData(level);
    dataVersion = int(d->num("DataVersion", 0));
    const nbt::Value* ver = d->get("Version");
    description = "Mundo '" + d->str("LevelName", "?") + "' versión " + (ver ? ver->str("Name", "?") : "?") +
                  " (DataVersion " + std::to_string(dataVersion) + ")";
    regions = listRegions(z, regionDir(prefix, dimension));
    return true;
  }

  // nullptr si la región no existe. Guarda hasta 12 regiones descomprimidas del zip.
  const std::vector<uint8_t>* region(int rx, int rz) {
    auto key = std::make_pair(rx, rz);
    if (auto it = cache.find(key); it != cache.end()) return &it->second;
    auto it = regions.find(key);
    if (it == regions.end()) return nullptr;
    std::vector<uint8_t> mca;
    if (!z.read(it->second, mca) || mca.size() < 8192) return nullptr;
    if (order.size() >= 12) {
      cache.erase(order.front());
      order.erase(order.begin());
    }
    order.push_back(key);
    return &(cache[key] = std::move(mca));
  }
};

// Bloques de la caja [x0,x1]x[y0,y1]x[z0,z1] como índices de paleta (0 = aire), orden YZX
bool extractBox(WorldReader& wr, int x0, int x1, int y0, int y1, int z0, int z1, std::vector<uint32_t>& cells,
                std::vector<std::string>& paletteNames, const std::function<void(const std::string&)>& say,
                std::string& error) {
  const int W = x1 - x0 + 1, L = z1 - z0 + 1;
  std::unordered_map<std::string, uint32_t> palette{{"minecraft:air", 0}};
  paletteNames.assign(1, "minecraft:air");
  cells.assign(size_t(W) * size_t(y1 - y0 + 1) * size_t(L), 0);
  std::vector<uint32_t> local;
  for (int rx = x0 >> 9; rx <= (x1 >> 9); ++rx) {
    for (int rz = z0 >> 9; rz <= (z1 >> 9); ++rz) {
      const std::vector<uint8_t>* mcaPtr = wr.region(rx, rz);
      if (!mcaPtr) continue;  // región sin generar
      const std::vector<uint8_t>& mca = *mcaPtr;
      for (int ci = 0; ci < 1024; ++ci) {
        // Solo los chunks que tocan la caja
        int cx = rx * 32 + (ci & 31), cz = rz * 32 + (ci >> 5);
        if (cx * 16 > x1 || cx * 16 + 15 < x0 || cz * 16 > z1 || cz * 16 + 15 < z0) continue;
        uint32_t loc = (uint32_t(mca[size_t(ci) * 4]) << 24) | (uint32_t(mca[size_t(ci) * 4 + 1]) << 16) |
                       (uint32_t(mca[size_t(ci) * 4 + 2]) << 8) | mca[size_t(ci) * 4 + 3];
        size_t off = size_t(loc >> 8) * 4096, cnt = loc & 0xFF;
        if (off == 0 || cnt == 0 || off + 5 > mca.size()) continue;
        uint32_t length = (uint32_t(mca[off]) << 24) | (uint32_t(mca[off + 1]) << 16) | (uint32_t(mca[off + 2]) << 8) |
                          mca[off + 3];
        uint8_t comp = mca[off + 4];
        if (length < 1 || off + 4 + length > mca.size()) continue;
        if (comp & 0x80) continue;  // chunk en archivo externo .mcc (muy raro)
        if (comp == 4) {
          error = "Chunk comprimido con LZ4 (opción de servidor 1.20.5+): no soportado";
          return false;
        }
        nbt::Value chunk;
        std::string cerr;
        if (!nbt::parseCompressed(&mca[off + 5], length - 1, chunk, cerr)) {
          if (say) say("  aviso: chunk " + std::to_string(cx) + "," + std::to_string(cz) + " ilegible: " + cerr);
          continue;
        }
        // Formato 1.18+ o 1.13-1.17
        const nbt::Value* sections = chunk.get("sections");
        const nbt::Value* lvl = chunk.get("Level");
        bool legacy = false;
        int chunkDV = int(chunk.num("DataVersion", wr.dataVersion));
        if (!sections && lvl) {
          sections = lvl->get("Sections");
          legacy = true;
        }
        if (!sections || sections->tag != nbt::TagList) continue;
        for (const nbt::Value& sec : sections->list) {
          int sy = int(sec.num("Y", 0));
          int by = sy * 16;
          if (by > y1 || by + 15 < y0) continue;
          const nbt::Value* pal = nullptr;
          const nbt::Value* data = nullptr;
          if (!legacy) {
            const nbt::Value* bs = sec.get("block_states");
            if (!bs) continue;
            pal = bs->get("palette");
            data = bs->get("data");
          } else {
            pal = sec.get("Palette");
            data = sec.get("BlockStates");
            if (!pal && sec.get("Blocks")) {
              error = "Mundo anterior a 1.13 (IDs numéricos): no soportado; actualízalo en Minecraft 1.13+";
              return false;
            }
          }
          if (!pal || pal->tag != nbt::TagList || pal->list.empty()) continue;
          // Paleta local -> índices globales
          std::vector<uint32_t> map(pal->list.size(), 0);
          for (size_t k = 0; k < pal->list.size(); ++k) {
            std::string s = blockStateString(pal->list[k]);
            if (isAir(s)) continue;
            auto [pit, inserted] = palette.emplace(s, uint32_t(paletteNames.size()));
            if (inserted) paletteNames.push_back(s);
            map[k] = pit->second;
          }
          if (pal->list.size() == 1 || !data || data->longs.empty()) {
            local.assign(4096, 0);
          } else {
            bool spanning = legacy && chunkDV < 2529;
            unpackIndices(data->longs, bitsFor(pal->list.size()), spanning, local);
          }
          for (int i = 0; i < 4096; ++i) {
            int lx = i & 15, lz = (i >> 4) & 15, ly = i >> 8;
            int wx = cx * 16 + lx, wy = by + ly, wz = cz * 16 + lz;
            if (wx < x0 || wx > x1 || wz < z0 || wz > z1 || wy < y0 || wy > y1) continue;
            uint32_t li = local[size_t(i)];
            uint32_t g = li < map.size() ? map[li] : 0;
            cells[(size_t(wy - y0) * size_t(L) + size_t(wz - z0)) * size_t(W) + size_t(wx - x0)] = g;
          }
        }
      }
    }
  }
  return true;
}

// Sponge Schematic v3 (gzip) con el Offset de mundo, para que las baldosas encajen
bool writeSchem(const std::string& path, const std::vector<uint32_t>& cells, int W, int H, int L, int x0, int y0, int z0,
                const std::vector<std::string>& paletteNames, int dataVersion, size_t& bytes, std::string& error) {
  std::vector<uint8_t> varints;
  varints.reserve(cells.size());
  for (uint32_t v : cells) {
    while (v >= 0x80) {
      varints.push_back(uint8_t((v & 0x7F) | 0x80));
      v >>= 7;
    }
    varints.push_back(uint8_t(v));
  }
  nbt::Writer w;
  w.beginRoot("");
  w.beginCompound("Schematic");
  w.putInt("Version", 3);
  w.putInt("DataVersion", dataVersion);
  w.putShort("Width", int16_t(uint16_t(W)));
  w.putShort("Height", int16_t(uint16_t(H)));
  w.putShort("Length", int16_t(uint16_t(L)));
  w.putIntArray("Offset", {x0, y0, z0});
  w.beginCompound("Blocks");
  w.beginCompound("Palette");
  for (size_t i = 0; i < paletteNames.size(); ++i) w.putInt(paletteNames[i], int32_t(i));
  w.endCompound();
  w.putByteArray("Data", varints);
  w.putEmptyList("BlockEntities", nbt::TagCompound);
  w.endCompound();  // Blocks
  w.endCompound();  // Schematic
  w.endRoot();
  std::vector<uint8_t> gz = nbt::gzip(w.out);
  std::ofstream f(u8path(path), std::ios::binary);
  if (!f) {
    error = "No se puede escribir " + path;
    return false;
  }
  f.write(reinterpret_cast<const char*>(gz.data()), std::streamsize(gz.size()));
  bytes = gz.size();
  return true;
}

}  // namespace

int worldTileSide(int height) {
  // mcschemora acepta hasta 16 777 216 celdas por archivo; margen para no rozar el límite
  int side = int(std::sqrt(16000000.0 / double(std::max(1, height))));
  if (const char* e = std::getenv("MCRT_WORLD_TILE")) side = std::min(side, std::atoi(e));  // pruebas
  return std::clamp(side, 16, 512);
}

bool exportWorldTiles(const std::string& zipPath, const WorldSelection& sel, const std::string& outPrefix,
                      const std::function<void(const std::string&)>& log, std::vector<WorldTile>& tiles,
                      size_t& blockCount, std::string& error) {
  auto t0 = std::chrono::steady_clock::now();
  auto say = [&](const std::string& s) { if (log) log(s); };
  tiles.clear();
  blockCount = 0;
  const int x0 = sel.centerX - sel.radius, x1 = sel.centerX + sel.radius;
  const int z0 = sel.centerZ - sel.radius, z1 = sel.centerZ + sel.radius;
  const int y0 = std::clamp(std::min(sel.minY, sel.maxY), -2048, 2047);
  const int y1 = std::clamp(std::max(sel.minY, sel.maxY), -2048, 2047);
  const int H = y1 - y0 + 1;
  if (sel.radius < 0 || H <= 0) {
    error = "Zona inválida";
    return false;
  }
  WorldReader wr;
  if (!wr.open(zipPath, sel.dimension, error)) return false;
  const int side = worldTileSide(H);
  const int nx = (x1 - x0) / side + 1, nz = (z1 - z0) / side + 1;
  say(wr.description + "; zona X[" + std::to_string(x0) + "," + std::to_string(x1) + "] Y[" + std::to_string(y0) + "," +
      std::to_string(y1) + "] Z[" + std::to_string(z0) + "," + std::to_string(z1) + "] en " + std::to_string(nx * nz) +
      " baldosa(s) de " + std::to_string(side) + "x" + std::to_string(side));

  std::vector<uint32_t> cells;
  std::vector<std::string> names;
  for (int iz = 0; iz < nz; ++iz) {
    for (int ix = 0; ix < nx; ++ix) {
      const int tx0 = x0 + ix * side, tz0 = z0 + iz * side;
      const int tx1 = std::min(x1, tx0 + side - 1), tz1 = std::min(z1, tz0 + side - 1);
      if (!extractBox(wr, tx0, tx1, y0, y1, tz0, tz1, cells, names, say, error)) return false;
      size_t solid = size_t(std::count_if(cells.begin(), cells.end(), [](uint32_t c) { return c != 0; }));
      if (solid == 0) continue;  // baldosa vacía (sin generar o solo aire)
      WorldTile t;
      t.x0 = tx0;
      t.z0 = tz0;
      t.width = tx1 - tx0 + 1;
      t.length = tz1 - tz0 + 1;
      t.blocks = solid;
      t.schemPath = outPrefix + "_t" + std::to_string(ix) + "_" + std::to_string(iz) + ".schem";
      size_t bytes = 0;
      if (!writeSchem(t.schemPath, cells, t.width, H, t.length, tx0, y0, tz0, names, wr.dataVersion, bytes, error))
        return false;
      blockCount += solid;
      tiles.push_back(t);
      char buf[200];
      std::snprintf(buf, sizeof(buf), "  baldosa %d,%d: %zu bloques, %zu estados, %.1f KB (%.1f s)", ix, iz, solid,
                    names.size() - 1, bytes / 1024.0,
                    std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count());
      say(buf);
    }
  }
  if (tiles.empty()) {
    error = "La zona está vacía (¿centro fuera del mundo generado o rango Y sin bloques?)";
    return false;
  }
  return true;
}

}  // namespace mcrt
