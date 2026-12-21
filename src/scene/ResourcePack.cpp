#include "scene/ResourcePack.h"

#include "convert/Process.h"
#include "scene/GltfLoader.h"

#include <json.hpp>  // nlohmann/json (incluido con tinygltf)
#include <miniz.h>
#include <stb_image.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace mcrt {

namespace fs = std::filesystem;

namespace {

bool endsWith(const std::string& s, const std::string& x) {
  return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0;
}
bool startsWith(const std::string& s, const std::string& x) { return s.compare(0, x.size(), x) == 0; }

FILE* openUtf8(const std::string& path) {
#ifdef _WIN32
  int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
  std::wstring w(size_t(n > 0 ? n : 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), n);
  return _wfopen(w.c_str(), L"rb");
#else
  return std::fopen(path.c_str(), "rb");
#endif
}

bool readFile(const fs::path& p, std::vector<uint8_t>& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

// ---------------------------------------------------------------------------- archivos del pack
// .zip (miniz) o carpeta. Rutas relativas a la raíz del pack ("assets/minecraft/..."); en un zip
// la raíz es la carpeta de pack.mcmeta (hay zips con una carpeta dentro).
class PackFiles {
public:
  ~PackFiles() {
    if (zipOpen_) mz_zip_reader_end(&zip_);
    if (file_) std::fclose(file_);
  }

  bool open(const std::string& path, std::string& error) {
    std::error_code ec;
    const fs::path p = u8path(path);
    if (fs::is_directory(p, ec)) {
      dir_ = p;
      isDir_ = true;
      if (!fs::exists(p / "pack.mcmeta", ec) && !fs::exists(p / "assets", ec)) {
        error = "La carpeta no parece un texture pack (sin pack.mcmeta ni assets/): " + path;
        return false;
      }
      return true;
    }
    file_ = openUtf8(path);
    if (!file_) {
      error = "No se puede abrir el texture pack " + path;
      return false;
    }
    std::memset(&zip_, 0, sizeof(zip_));
    if (!mz_zip_reader_init_cfile(&zip_, file_, 0, 0)) {
      error = "El texture pack no es un .zip válido: " + std::string(mz_zip_get_error_string(mz_zip_get_last_error(&zip_)));
      return false;
    }
    zipOpen_ = true;
    size_t bestDepth = SIZE_MAX;
    bool hasAssets = false;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip_); ++i) {
      if (mz_zip_reader_is_file_a_directory(&zip_, i)) continue;
      char name[1024];
      mz_zip_reader_get_filename(&zip_, i, name, sizeof(name));
      std::string s(name);
      std::replace(s.begin(), s.end(), '\\', '/');
      if (s == "pack.mcmeta" || endsWith(s, "/pack.mcmeta")) {
        size_t depth = size_t(std::count(s.begin(), s.end(), '/'));
        if (depth < bestDepth) {
          bestDepth = depth;
          prefix_ = s.substr(0, s.size() - std::strlen("pack.mcmeta"));
        }
      }
      if (startsWith(s, "assets/")) hasAssets = true;
      names_[s] = i;
    }
    if (bestDepth == SIZE_MAX && !hasAssets) {
      error = "El .zip no parece un texture pack (sin pack.mcmeta ni assets/): " + path;
      return false;
    }
    return true;
  }

  bool exists(const std::string& rel) const {
    if (isDir_) {
      std::error_code ec;
      return fs::is_regular_file(dir_ / u8path(rel), ec);
    }
    return names_.count(prefix_ + rel) != 0;
  }

  bool read(const std::string& rel, std::vector<uint8_t>& out) const {
    if (isDir_) return readFile(dir_ / u8path(rel), out);
    auto it = names_.find(prefix_ + rel);
    if (it == names_.end()) return false;
    size_t size = 0;
    void* p = mz_zip_reader_extract_to_heap(&zip_, it->second, &size, 0);
    if (!p) return false;
    out.assign(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + size);
    mz_free(p);
    return true;
  }

  // Overlays de pack.mcmeta (1.20.2+) que aplican al formato de pack de la versión: el último tiene
  // prioridad. Packs como Bare Bones guardan ahí las texturas que cambiaron en versiones recientes.
  void loadOverlays(int packFormat) {
    overlays_.clear();
    std::vector<uint8_t> meta;
    if (!read("pack.mcmeta", meta)) return;
    nlohmann::json j = nlohmann::json::parse(meta.begin(), meta.end(), nullptr, false);
    if (j.is_discarded() || !j.contains("overlays") || !j["overlays"].contains("entries")) return;
    for (const auto& e : j["overlays"]["entries"]) {
      if (!e.is_object() || !e.contains("directory") || !e["directory"].is_string()) continue;
      if (formatInRange(e, packFormat)) overlays_.insert(overlays_.begin(), e["directory"].get<std::string>());
    }
  }

  // Ruta efectiva de 'rel' teniendo en cuenta los overlays; vacía si el pack no la trae
  std::string resolve(const std::string& rel) const {
    for (const auto& d : overlays_)
      if (exists(d + "/" + rel)) return d + "/" + rel;
    return exists(rel) ? rel : std::string();
  }
  size_t overlayCount() const { return overlays_.size(); }

private:
  static bool formatNumber(const nlohmann::json& v, int& out) {
    if (v.is_number_integer()) { out = v.get<int>(); return true; }
    if (v.is_array() && !v.empty() && v[0].is_number_integer()) { out = v[0].get<int>(); return true; }
    return false;
  }
  static bool formatInRange(const nlohmann::json& e, int f) {
    if (e.contains("formats")) {
      const auto& v = e["formats"];
      if (v.is_number_integer()) return v.get<int>() == f;
      if (v.is_array() && v.size() >= 2 && v[0].is_number_integer() && v[1].is_number_integer())
        return v[0].get<int>() <= f && f <= v[1].get<int>();
      if (v.is_object()) {
        int lo = v.value("min_inclusive", INT_MIN), hi = v.value("max_inclusive", INT_MAX);
        return lo <= f && f <= hi;
      }
    }
    int lo = INT_MIN, hi = INT_MAX;
    bool any = false;
    if (e.contains("min_format") && formatNumber(e["min_format"], lo)) any = true;
    if (e.contains("max_format") && formatNumber(e["max_format"], hi)) any = true;
    return any && lo <= f && f <= hi;
  }

  bool isDir_ = false;
  fs::path dir_;
  mutable mz_zip_archive zip_{};
  FILE* file_ = nullptr;
  bool zipOpen_ = false;
  std::string prefix_;
  std::unordered_map<std::string, mz_uint> names_;
  std::vector<std::string> overlays_;
};

// ---------------------------------------------------------------------------- texturas vanilla
// Píxel canónico: los texels transparentes cuentan todos igual (su RGB no se ve y puede variar)
inline uint32_t canon(const uint8_t* p) {
  return p[3] == 0 ? 0u : uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

inline uint64_t windowHash(const uint32_t* img, uint32_t stride, uint32_t x, uint32_t y) {
  uint64_t h = 1469598103934665603ull;
  for (uint32_t r = 0; r < 4; ++r) {
    const uint32_t* row = img + size_t(y + r) * stride + x;
    for (uint32_t c = 0; c < 4; ++c) h = (h ^ row[c]) * 1099511628211ull;
  }
  return h;
}

struct VanillaTex {
  std::string path;  // "blocks/stone.png", "entity/chest/normal.png" (nombres de PrismarineJS/minecraft-assets)
  uint32_t w = 0, h = 0;
  std::vector<uint32_t> px;  // canónicos (primer fotograma si es animada)
  uint32_t sx = 0, sy = 0;   // ventana 4x4 que la identifica
};

struct VanillaSet {
  std::vector<VanillaTex> tex;
  std::unordered_map<uint64_t, std::vector<uint32_t>> bySignature;
  int packFormat = 63;
  std::string versions;
};

// Formato de resource pack de cada versión (para elegir los overlays del pack)
int packFormatFor(const std::string& v) {
  static const std::map<std::string, int> table = {
      {"1.20.5", 32}, {"1.20.6", 32}, {"1.21", 34},   {"1.21.1", 34}, {"1.21.2", 42}, {"1.21.3", 42},
      {"1.21.4", 46}, {"1.21.5", 55}, {"1.21.6", 63}, {"1.21.7", 64}, {"1.21.8", 64}, {"1.21.9", 69},
      {"1.21.10", 69}};
  auto it = table.find(v);
  return it != table.end() ? it->second : 63;
}

fs::path mcschemoraAssetsDir() {
#ifdef _WIN32
  if (const char* la = std::getenv("LOCALAPPDATA")) return u8path(la) / "mcschemora" / "minecraft-assets";
#endif
  if (const char* xdg = std::getenv("XDG_CACHE_HOME")) return u8path(xdg) / "mcschemora" / "minecraft-assets";
  if (const char* home = std::getenv("HOME")) return u8path(home) / ".cache" / "mcschemora" / "minecraft-assets";
  return {};
}

bool buildVanillaSet(VanillaSet& set, std::string& error) {
  const fs::path root = mcschemoraAssetsDir();
  std::error_code ec;
  if (root.empty() || !fs::is_directory(root, ec)) {
    error = "No encuentro las texturas vanilla de mcschemora (" + pathToUtf8(root) +
            "): convierte un schematic una vez con conexión a internet y vuelve a elegir el pack";
    return false;
  }
  std::set<std::string> versions, seenHash;
  std::string latest;
  for (const auto& dirEntry : fs::directory_iterator(root, ec)) {
    const fs::path idxPath = dirEntry.path() / "index.json";
    const fs::path resDir = dirEntry.path() / "resolutions";
    if (!fs::is_regular_file(idxPath, ec) || !fs::is_directory(resDir, ec)) continue;
    std::vector<uint8_t> raw;
    if (!readFile(idxPath, raw)) continue;
    nlohmann::json idx = nlohmann::json::parse(raw.begin(), raw.end(), nullptr, false);
    if (idx.is_discarded()) continue;
    for (const auto& r : fs::directory_iterator(resDir, ec)) {
      std::vector<uint8_t> rr;
      if (r.path().extension() != ".json" || !readFile(r.path(), rr)) continue;
      nlohmann::json rj = nlohmann::json::parse(rr.begin(), rr.end(), nullptr, false);
      if (rj.is_discarded() || !rj.contains("resolved_version")) continue;
      const std::string v = rj["resolved_version"].get<std::string>();
      if (!idx.contains(v) || !idx[v].contains("files")) continue;
      versions.insert(v);
      if (packFormatFor(v) >= packFormatFor(latest)) latest = v;
      for (const auto& f : idx[v]["files"]) {
        const std::string path = f.value("path", ""), hash = f.value("hash", "");
        if (!endsWith(path, ".png") || !(startsWith(path, "blocks/") || startsWith(path, "entity/"))) continue;
        if (!seenHash.insert(hash).second) continue;
        std::vector<uint8_t> png;
        if (!readFile(root / "blobs" / hash, png)) continue;
        int w = 0, h = 0, n = 0;
        stbi_uc* img = stbi_load_from_memory(png.data(), int(png.size()), &w, &h, &n, 4);
        if (!img) continue;
        VanillaTex t;
        t.path = path;
        t.w = uint32_t(w);
        t.h = uint32_t(h);
        if (startsWith(path, "blocks/") && h > w && h % w == 0) t.h = t.w;  // animada: primer fotograma
        t.px.resize(size_t(t.w) * t.h);
        for (size_t i = 0; i < t.px.size(); ++i) t.px[i] = canon(img + i * 4);
        stbi_image_free(img);
        if (t.w < 4 || t.h < 4) continue;
        // Ventana 4x4 con más colores distintos: la que menos se repite en otras texturas
        int best = -1;
        const uint32_t step = t.w * t.h > 1024 ? 2 : 1;
        for (uint32_t y = 0; y + 4 <= t.h; y += step)
          for (uint32_t x = 0; x + 4 <= t.w; x += step) {
            uint32_t vals[16];
            int distinct = 0, opaque = 0;
            for (uint32_t k = 0; k < 16; ++k) {
              const uint32_t v = t.px[size_t(y + k / 4) * t.w + x + k % 4];
              if (v >> 24 == 255) ++opaque;
              bool seen = false;
              for (int q = 0; q < distinct; ++q) seen |= vals[q] == v;
              if (!seen) vals[distinct++] = v;
            }
            const int score = distinct * 2 + (opaque == 16 ? 1 : 0);
            if (score > best) { best = score; t.sx = x; t.sy = y; }
          }
        if (best < 6) continue;  // menos de 3 colores: no se puede identificar sin ambigüedad
        const uint64_t sig = windowHash(t.px.data(), t.w, t.sx, t.sy);
        set.bySignature[sig].push_back(uint32_t(set.tex.size()));
        set.tex.push_back(std::move(t));
      }
    }
  }
  if (set.tex.empty()) {
    error = "La caché de mcschemora (" + pathToUtf8(root) +
            ") no tiene texturas de bloques: convierte un schematic una vez con conexión a internet";
    return false;
  }
  for (const auto& v : versions) set.versions += (set.versions.empty() ? "" : ", ") + v;
  set.packFormat = packFormatFor(latest);
  return true;
}

const VanillaSet* vanillaSet(std::string& error) {
  static std::mutex m;
  static std::unique_ptr<VanillaSet> cached;
  std::lock_guard<std::mutex> lk(m);
  if (cached) return cached.get();
  auto s = std::make_unique<VanillaSet>();
  if (!buildVanillaSet(*s, error)) return nullptr;
  cached = std::move(s);
  return cached.get();
}

// ---------------------------------------------------------------------------- casillas del atlas
struct Placement {
  uint32_t x, y, w, h;               // píxeles del atlas vanilla
  std::vector<uint32_t> candidates;  // texturas vanilla idénticas en ese sitio
};

struct AtlasIndex {
  uint32_t width = 0, height = 0;
  std::vector<Placement> placements;
  std::vector<int32_t> owner;  // por píxel: placement que lo cubre (-1 = ninguno)
  int32_t at(float u, float v) const {
    const int x = int(std::floor(u * float(width))), y = int(std::floor(v * float(height)));
    if (x < 0 || y < 0 || x >= int(width) || y >= int(height)) return -1;
    return owner[size_t(y) * width + size_t(x)];
  }
};

AtlasIndex indexAtlas(const TextureData& atlas, const VanillaSet& van) {
  AtlasIndex ix;
  ix.width = atlas.width;
  ix.height = atlas.height;
  ix.owner.assign(size_t(atlas.width) * atlas.height, -1);
  if (atlas.width < 4 || atlas.height < 4) return ix;
  std::vector<uint32_t> a(size_t(atlas.width) * atlas.height);
  for (size_t i = 0; i < a.size(); ++i) a[i] = canon(&atlas.rgba[i * 4]);
  std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, uint32_t> byRect;
  const uint32_t W = atlas.width, H = atlas.height;
  for (uint32_t y = 0; y + 4 <= H; ++y)
    for (uint32_t x = 0; x + 4 <= W; ++x) {
      auto it = van.bySignature.find(windowHash(a.data(), W, x, y));
      if (it == van.bySignature.end()) continue;
      for (uint32_t ti : it->second) {
        const VanillaTex& t = van.tex[ti];
        if (x < t.sx || y < t.sy) continue;
        const uint32_t ox = x - t.sx, oy = y - t.sy;
        if (ox + t.w > W || oy + t.h > H) continue;
        bool same = true;
        for (uint32_t r = 0; r < t.h && same; ++r)
          same = std::memcmp(&a[size_t(oy + r) * W + ox], &t.px[size_t(r) * t.w], t.w * 4) == 0;
        if (!same) continue;
        auto key = std::make_tuple(ox, oy, t.w, t.h);
        auto [pit, fresh] = byRect.try_emplace(key, uint32_t(ix.placements.size()));
        if (fresh) ix.placements.push_back({ox, oy, t.w, t.h, {}});
        auto& c = ix.placements[pit->second].candidates;
        if (std::find(c.begin(), c.end(), ti) == c.end()) c.push_back(ti);
      }
    }
  // Las texturas grandes (entidades) primero: una de bloque idéntica a un trozo suyo no la parte
  std::vector<uint32_t> order(ix.placements.size());
  for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](uint32_t l, uint32_t r) {
    return ix.placements[l].w * ix.placements[l].h > ix.placements[r].w * ix.placements[r].h;
  });
  for (uint32_t i : order) {
    const Placement& p = ix.placements[i];
    for (uint32_t y = p.y; y < p.y + p.h; ++y)
      for (uint32_t x = p.x; x < p.x + p.w; ++x)
        if (ix.owner[size_t(y) * W + x] < 0) ix.owner[size_t(y) * W + x] = int32_t(i);
  }
  return ix;
}

// ---------------------------------------------------------------------------- imágenes del pack
struct Img {
  uint32_t w = 0, h = 0;
  std::vector<uint8_t> rgba;
  bool valid() const { return w > 0; }
};

// Carga 'rel' del pack con la proporción de la casilla (tw x th); las animadas (tira vertical) dan su
// primer fotograma. Proporción distinta: no se usa (false).
bool loadPackImage(const PackFiles& pack, const std::string& rel, uint32_t tw, uint32_t th, Img& out) {
  const std::string path = pack.resolve(rel);
  if (path.empty()) return false;
  std::vector<uint8_t> data;
  if (!pack.read(path, data)) return false;
  int w = 0, h = 0, n = 0;
  stbi_uc* p = stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &n, 4);
  if (!p) return false;
  const uint64_t fh = uint64_t(w) * th / tw;  // alto de un fotograma con esa anchura
  bool ok = fh > 0 && uint64_t(w) * th == fh * tw && uint64_t(h) >= fh && uint64_t(h) % fh == 0;
  if (ok) {
    out.w = uint32_t(w);
    out.h = uint32_t(fh);
    out.rgba.assign(p, p + size_t(out.w) * out.h * 4);
  }
  stbi_image_free(p);
  return ok;
}

struct TileJob {
  uint32_t atlas;       // índice de textura vanilla
  int32_t placement;
  uint32_t outW = 0, outH = 0;
  Img color, normal, spec;
  bool fromPack = false;
  uint32_t rx = 0, ry = 0;  // sitio en el atlas HD (interior, sin el borde)
};

constexpr uint32_t kPad = 2;  // borde replicado alrededor de cada casilla (filtrado al punto con UV al borde)

uint32_t packUv(float u, float v) {
  auto q = [](float x) { return uint32_t(std::lround(std::clamp(x, 0.0f, 1.0f) * 65535.0f)); };
  return q(u) | (q(v) << 16);
}
glm::vec2 unpackUv(uint32_t uv) { return glm::vec2(float(uv & 0xFFFF), float(uv >> 16)) / 65535.0f; }

std::string packBasePath(const std::string& vanillaPath) {
  std::string base = vanillaPath.substr(0, vanillaPath.size() - 4);  // sin .png
  if (startsWith(base, "blocks/")) return "assets/minecraft/textures/block/" + base.substr(7);
  return "assets/minecraft/textures/" + base;  // entity/...
}

// "blocks/stone_bricks.png" -> "stone_bricks", "entity/chest/normal.png" -> "chest/normal"
std::string tileLabel(const std::string& path) {
  std::string n = path;
  for (const char* p : {"blocks/", "block/", "entity/", "items/", "item/"})
    if (startsWith(n, p)) { n = n.substr(std::strlen(p)); break; }
  if (endsWith(n, ".png")) n.resize(n.size() - 4);
  return n;
}

}  // namespace

void nameAtlasTiles(SceneData& s) {
  s.tileNames.clear();
  std::string err;
  const VanillaSet* van = vanillaSet(err);
  if (!van) {
    std::printf("[escena] sin nombres de bloque para la sonda: %s\n", err.c_str());
    return;
  }
  std::set<uint32_t> textures;
  for (const gpu::Material& m : s.materials)
    if (m.type != MAT_WATER && m.texture < s.textures.size()) textures.insert(m.texture);
  for (uint32_t ti : textures) {
    const AtlasIndex ix = indexAtlas(s.textures[ti], *van);
    for (const Placement& p : ix.placements) {
      if (p.candidates.empty()) continue;
      s.tileNames.push_back({ti,
                             glm::vec4(float(p.x) / float(ix.width), float(p.y) / float(ix.height),
                                       float(p.x + p.w) / float(ix.width), float(p.y + p.h) / float(ix.height)),
                             tileLabel(van->tex[p.candidates[0]].path)});
    }
  }
}

std::string tileNameAt(const SceneData& s, int texture, glm::vec2 uv) {
  // Como el índice del atlas: si se solapan, gana la casilla más grande (las de entidades)
  const TileName* best = nullptr;
  float bestArea = -1.0f;
  for (const TileName& t : s.tileNames) {
    if (int(t.texture) != texture || uv.x < t.rect.x || uv.y < t.rect.y || uv.x >= t.rect.z || uv.y >= t.rect.w) continue;
    const float a = (t.rect.z - t.rect.x) * (t.rect.w - t.rect.y);
    if (a > bestArea) { bestArea = a; best = &t; }
  }
  return best ? best->name : std::string();
}

// ---------------------------------------------------------------------------- packs disponibles
std::string texturePackName(const std::string& path) {
  fs::path p = u8path(path);
  while (!p.empty() && p.filename().empty()) p = p.parent_path();  // carpeta con barra final
  std::string n = pathToUtf8(p.filename());
  if (endsWith(n, ".zip") || endsWith(n, ".ZIP")) n.resize(n.size() - 4);
  return n;
}

std::vector<PackEntry> findTexturePacks(const std::string& exeDir) {
  std::vector<fs::path> dirs = {u8path(exeDir) / "texture-packs", u8path(exeDir) / ".." / ".." / "texture-packs",
                                fs::current_path() / "texture-packs"};
#ifdef _WIN32
  if (const char* ad = std::getenv("APPDATA")) dirs.push_back(u8path(ad) / ".minecraft" / "resourcepacks");
#endif
  std::vector<PackEntry> out;
  std::set<std::string> seen;
  for (const auto& d : dirs) {
    std::error_code ec;
    if (!fs::is_directory(d, ec)) continue;
    for (const auto& e : fs::directory_iterator(d, ec)) {
      const fs::path p = e.path();
      std::string ext = pathToUtf8(p.extension());
      std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      const bool zip = e.is_regular_file(ec) && ext == ".zip";
      const bool dir = e.is_directory(ec) && fs::exists(p / "pack.mcmeta", ec);
      if (!zip && !dir) continue;
      std::string key = pathToUtf8(fs::weakly_canonical(p, ec));
      std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      if (!seen.insert(key).second) continue;
      out.push_back({pathToUtf8(fs::weakly_canonical(p, ec)), texturePackName(pathToUtf8(p))});
    }
  }
  std::sort(out.begin(), out.end(), [](const PackEntry& a, const PackEntry& b) { return a.name < b.name; });
  return out;
}

// ---------------------------------------------------------------------------- aplicar
bool applyTexturePack(SceneData& s, const std::string& packPath, int maxRes, PackReport& rep, std::string& error) {
  const auto t0 = std::chrono::steady_clock::now();
  rep = PackReport{};
  PackFiles pack;
  if (!pack.open(packPath, error)) return false;
  const VanillaSet* van = vanillaSet(error);
  if (!van) return false;
  pack.loadOverlays(van->packFormat);
  const uint32_t maxScale = uint32_t(std::clamp(maxRes, 16, 512) / 16);  // texels por texel vanilla

  // --- Casillas que usa cada triángulo -------------------------------------------------------
  std::map<uint32_t, AtlasIndex> atlases;  // índice de textura -> casillas identificadas
  const uint32_t triCount = s.triangleCount();
  std::vector<int32_t> triTile(triCount, -1);  // índice en 'jobs'
  std::map<std::pair<uint32_t, int32_t>, int32_t> jobOf;
  std::vector<TileJob> jobs;
  std::set<std::pair<uint32_t, uint32_t>> unknownCells;  // (atlas, celda de 16 px) sin identificar
  for (uint32_t t = 0; t < triCount; ++t) {
    const uint32_t word = s.triMaterial[t];
    const gpu::Material& m = s.materials[word & TRI_MATERIAL_MASK];
    if (m.type == MAT_WATER || m.texture >= s.textures.size()) continue;  // el agua es procedural
    auto ait = atlases.find(m.texture);
    if (ait == atlases.end()) ait = atlases.emplace(m.texture, indexAtlas(s.textures[m.texture], *van)).first;
    const AtlasIndex& ix = ait->second;
    const uint32_t tile = word >> 16;
    glm::vec2 c;
    if (tile != 0 && m.emitMode == EMIT_NONE) {  // cara fusionada: rectángulo del atlas
      const glm::vec4 r = s.tileRects[tile - 1];
      c = glm::vec2(r.x, r.y) + glm::abs(glm::vec2(r.z, r.w)) * 0.5f;
    } else {
      c = (unpackUv(s.vertices[s.indices[t * 3]].uv) + unpackUv(s.vertices[s.indices[t * 3 + 1]].uv) +
           unpackUv(s.vertices[s.indices[t * 3 + 2]].uv)) / 3.0f;
    }
    const int32_t p = ix.at(c.x, c.y);
    if (p < 0) {
      unknownCells.insert({m.texture, uint32_t(c.y * float(ix.height)) / 16 * 4096 + uint32_t(c.x * float(ix.width)) / 16});
      continue;
    }
    auto [jit, fresh] = jobOf.try_emplace({m.texture, p}, int32_t(jobs.size()));
    if (fresh) {
      TileJob j;
      j.atlas = m.texture;
      j.placement = p;
      jobs.push_back(std::move(j));
    }
    triTile[t] = jit->second;
  }
  rep.tilesUsed = jobs.size() + unknownCells.size();
  rep.unidentified = unknownCells.size();

  // --- Mapas del pack para cada casilla usada --------------------------------------------------
  for (auto& j : jobs) {
    const Placement& pl = atlases[j.atlas].placements[size_t(j.placement)];
    // De varias texturas vanilla idénticas, la que el pack trae
    for (uint32_t ti : pl.candidates) {
      const std::string base = packBasePath(van->tex[ti].path);
      const bool c = loadPackImage(pack, base + ".png", pl.w, pl.h, j.color);
      const bool n = loadPackImage(pack, base + "_n.png", pl.w, pl.h, j.normal);
      const bool sp = loadPackImage(pack, base + "_s.png", pl.w, pl.h, j.spec);
      if (c || n || sp) {
        j.fromPack = true;
        break;
      }
    }
    if (!j.fromPack) continue;
    uint32_t scale = 1;
    for (const Img* im : {&j.color, &j.normal, &j.spec})
      if (im->valid()) scale = std::max(scale, (im->w + pl.w / 2) / pl.w);
    scale = std::min(scale, maxScale);
    j.outW = pl.w * scale;
    j.outH = pl.h * scale;
    ++rep.tilesReplaced;
    if (j.normal.valid()) ++rep.withNormal;
    if (j.spec.valid()) ++rep.withSpecular;
    rep.texelsPerBlock = std::max(rep.texelsPerBlock, 16 * scale);
  }
  if (rep.tilesReplaced == 0) {
    rep.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
    rep.summary = texturePackName(packPath) + ": no trae ninguna de las " + std::to_string(rep.tilesUsed) +
                  " texturas que usa la escena (queda vanilla)";
    return true;
  }

  // --- Atlas HD por atlas vanilla: estantes con un borde replicado de kPad texels ---------------
  struct HdAtlas { uint32_t w = 0, h = 0, colorIdx = 0; };
  std::map<uint32_t, HdAtlas> hd;
  for (auto& [aidx, ix] : atlases) {
    std::vector<TileJob*> list;
    uint64_t area = 0;
    uint32_t widest = 0;
    for (auto& j : jobs)
      if (j.atlas == aidx && j.fromPack) {
        list.push_back(&j);
        area += uint64_t(j.outW + 2 * kPad) * (j.outH + 2 * kPad);
        widest = std::max(widest, j.outW + 2 * kPad);
      }
    if (list.empty()) continue;
    std::stable_sort(list.begin(), list.end(), [](const TileJob* a, const TileJob* b) { return a->outH > b->outH; });
    uint32_t W = 64;
    while (uint64_t(W) * W < area * 5 / 4 || W < widest) W *= 2;
    uint32_t H = 0;
    for (;;) {
      uint32_t x = 0, y = 0, shelf = 0;
      for (TileJob* j : list) {
        const uint32_t tw = j->outW + 2 * kPad, th = j->outH + 2 * kPad;
        if (x + tw > W) { y += shelf; x = 0; shelf = 0; }
        j->rx = x + kPad;
        j->ry = y + kPad;
        x += tw;
        shelf = std::max(shelf, th);
      }
      H = (y + shelf + 3) / 4 * 4;
      if (H <= W || W >= 16384) break;
      W *= 2;
    }
    if (W > 16384 || H > 16384) {
      error = "Las texturas del pack no caben en un atlas de 16384 px (" + std::to_string(list.size()) +
              " casillas): baja la resolución máxima del pack";
      return false;
    }
    if (s.textures.size() + 3 > MAX_TEXTURES) {
      error = "La escena ya usa " + std::to_string(s.textures.size()) + " texturas: no caben las del pack (máximo " +
              std::to_string(MAX_TEXTURES) + ")";
      return false;
    }
    TextureData color, normal, spec;
    for (TextureData* td : {&color, &normal, &spec}) {
      td->width = W;
      td->height = H;
      td->rgba.assign(size_t(W) * H * 4, 0);
    }
    normal.srgb = spec.srgb = false;
    color.tileTexels = normal.tileTexels = spec.tileTexels = rep.texelsPerBlock;
    const TextureData& vanAtlas = s.textures[aidx];
    for (TileJob* j : list) {
      const Placement& pl = ix.placements[size_t(j->placement)];
      for (int dy = -int(kPad); dy < int(j->outH + kPad); ++dy)
        for (int dx = -int(kPad); dx < int(j->outW + kPad); ++dx) {
          const uint32_t lx = uint32_t(std::clamp(dx, 0, int(j->outW) - 1));
          const uint32_t ly = uint32_t(std::clamp(dy, 0, int(j->outH) - 1));
          const size_t dst = (size_t(j->ry + dy) * W + (j->rx + dx)) * 4;
          auto sample = [&](const Img& im, uint8_t* out) {
            const uint32_t sx = std::min(im.w - 1, uint32_t((lx + 0.5f) * im.w / j->outW));
            const uint32_t sy = std::min(im.h - 1, uint32_t((ly + 0.5f) * im.h / j->outH));
            std::memcpy(out, &im.rgba[(size_t(sy) * im.w + sx) * 4], 4);
          };
          if (j->color.valid()) {
            sample(j->color, &color.rgba[dst]);
          } else {  // el pack solo trae _n/_s: color vanilla ampliado
            const uint32_t sx = pl.x + std::min(pl.w - 1, lx * pl.w / j->outW);
            const uint32_t sy = pl.y + std::min(pl.h - 1, ly * pl.h / j->outH);
            std::memcpy(&color.rgba[dst], &vanAtlas.rgba[(size_t(sy) * vanAtlas.width + sx) * 4], 4);
          }
          if (j->normal.valid()) sample(j->normal, &normal.rgba[dst]);
          else { const uint8_t flat[4] = {128, 128, 255, 255}; std::memcpy(&normal.rgba[dst], flat, 4); }
          // Sin _s: rugoso, F0 4 %, sin emisión
          if (j->spec.valid()) sample(j->spec, &spec.rgba[dst]);
          else { const uint8_t def[4] = {0, 10, 0, 255}; std::memcpy(&spec.rgba[dst], def, 4); }
        }
    }
    HdAtlas h;
    h.w = W;
    h.h = H;
    h.colorIdx = uint32_t(s.textures.size());
    rep.bytes += uint64_t(W) * H * 4 * 3;
    s.textures.push_back(std::move(color));
    s.textures.push_back(std::move(normal));
    s.textures.push_back(std::move(spec));
    hd[aidx] = h;
  }

  // Nombres de las casillas del atlas HD (las que no vienen del pack siguen en el vanilla)
  for (const TileJob& j : jobs) {
    if (!j.fromPack) continue;
    const Placement& pl = atlases[j.atlas].placements[size_t(j.placement)];
    if (pl.candidates.empty()) continue;
    const HdAtlas& h = hd[j.atlas];
    s.tileNames.push_back({h.colorIdx,
                           glm::vec4(float(j.rx) / float(h.w), float(j.ry) / float(h.h), float(j.rx + j.outW) / float(h.w),
                                     float(j.ry + j.outH) / float(h.h)),
                           tileLabel(van->tex[pl.candidates[0]].path)});
  }

  // --- Materiales y UV ---------------------------------------------------------------------------
  std::map<uint32_t, uint32_t> pbrMaterial;  // material vanilla -> copia con los mapas del pack
  auto materialFor = [&](uint32_t mi) -> uint32_t {
    auto it = pbrMaterial.find(mi);
    if (it != pbrMaterial.end()) return it->second;
    gpu::Material m = s.materials[mi];
    const HdAtlas& h = hd[m.texture];
    m.texture = h.colorIdx;
    m.normalTex = h.colorIdx + 1;
    m.specTex = h.colorIdx + 2;
    m.pbr = 1;
    const uint32_t idx = uint32_t(s.materials.size());
    s.materials.push_back(m);
    s.materialNames.push_back(s.materialNames[mi] + " (pack)");
    pbrMaterial[mi] = idx;
    return idx;
  };
  auto remapUv = [&](const TileJob& j, glm::vec2 uv) {
    const AtlasIndex& ix = atlases[j.atlas];
    const Placement& pl = ix.placements[size_t(j.placement)];
    const HdAtlas& h = hd[j.atlas];
    const float lx = (uv.x * float(ix.width) - float(pl.x)) / float(pl.w);
    const float ly = (uv.y * float(ix.height) - float(pl.y)) / float(pl.h);
    return glm::vec2((float(j.rx) + lx * float(j.outW)) / float(h.w), (float(j.ry) + ly * float(j.outH)) / float(h.h));
  };
  auto isGreedy = [&](uint32_t t) {
    return (s.triMaterial[t] >> 16) != 0 && s.materials[s.triMaterial[t] & TRI_MATERIAL_MASK].emitMode == EMIT_NONE;
  };
  auto remapped = [&](uint32_t t) { return triTile[t] >= 0 && jobs[size_t(triTile[t])].fromPack; };

  // Vértices compartidos: los de triángulos que no cambian (o de caras fusionadas, cuyas UV son
  // coordenadas de baldosa) se quedan; si un triángulo del pack usa uno de ellos, se duplica.
  constexpr int64_t kKeep = -2, kFree = -1;
  const size_t originalVerts = s.vertices.size();
  std::vector<int64_t> owner(originalVerts, kFree);
  for (uint32_t t = 0; t < triCount; ++t)
    if (!remapped(t) || isGreedy(t))
      for (int k = 0; k < 3; ++k) owner[s.indices[t * 3 + k]] = kKeep;
  std::vector<uint32_t> origUv(originalVerts);
  for (size_t v = 0; v < originalVerts; ++v) origUv[v] = s.vertices[v].uv;
  std::map<std::pair<uint32_t, int32_t>, uint32_t> dup;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> newRect;  // (rectángulo vanilla, casilla) -> nuevo
  size_t droppedRects = 0;
  for (uint32_t t = 0; t < triCount; ++t) {
    if (!remapped(t)) continue;
    const TileJob& j = jobs[size_t(triTile[t])];
    const uint32_t word = s.triMaterial[t];
    const uint32_t mat = materialFor(word & TRI_MATERIAL_MASK);
    if (isGreedy(t)) {
      const uint32_t tile = word >> 16;
      auto [it, fresh] = newRect.try_emplace({tile, uint32_t(triTile[t])}, 0u);
      if (fresh) {
        if (s.tileRects.size() >= 0xFFFE) {
          ++droppedRects;
          newRect.erase(it);
          continue;  // sin sitio para el índice de 16 bits: la cara se queda vanilla
        }
        const glm::vec4 r = s.tileRects[tile - 1];
        const AtlasIndex& ix = atlases[j.atlas];
        const Placement& pl = ix.placements[size_t(j.placement)];
        const HdAtlas& h = hd[j.atlas];
        const glm::vec2 o = remapUv(j, glm::vec2(r.x, r.y));
        const float sw = std::abs(r.z) * float(ix.width) / float(pl.w) * float(j.outW) / float(h.w);
        const float sh = std::abs(r.w) * float(ix.height) / float(pl.h) * float(j.outH) / float(h.h);
        s.tileRects.push_back(glm::vec4(o.x, o.y, r.z < 0.0f ? -sw : sw, r.w < 0.0f ? -sh : sh));
        it->second = uint32_t(s.tileRects.size());  // índice + 1
      }
      s.triMaterial[t] = mat | (it->second << 16);
      continue;
    }
    for (int k = 0; k < 3; ++k) {
      uint32_t& vi = s.indices[t * 3 + k];
      if (vi >= originalVerts) continue;
      if (owner[vi] == kFree || owner[vi] == triTile[t]) {
        owner[vi] = triTile[t];
        const glm::vec2 uv = remapUv(j, unpackUv(origUv[vi]));
        s.vertices[vi].uv = packUv(uv.x, uv.y);
        continue;
      }
      auto [it, fresh] = dup.try_emplace({vi, triTile[t]}, uint32_t(s.vertices.size()));
      if (fresh) {
        gpu::Vertex v = s.vertices[vi];
        const glm::vec2 uv = remapUv(j, unpackUv(origUv[vi]));
        v.uv = packUv(uv.x, uv.y);
        s.vertices.push_back(v);
      }
      vi = it->second;
    }
    s.triMaterial[t] = mat | (word & ~TRI_MATERIAL_MASK);
  }
  if (s.materials.size() > TRI_MATERIAL_MASK) {
    error = "El pack duplica demasiados materiales (" + std::to_string(s.materials.size()) + ")";
    return false;
  }
  buildLightList(s);  // la potencia de las luces sale ahora de las texturas del pack
  s.texelsPerBlock = rep.texelsPerBlock;

  rep.applied = true;
  rep.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
  char size[32];
  if (rep.bytes >= (1ull << 20)) std::snprintf(size, sizeof(size), "%.0f MB", double(rep.bytes) / double(1 << 20));
  else std::snprintf(size, sizeof(size), "%.0f KB", double(rep.bytes) / 1024.0);
  char buf[512];
  std::snprintf(buf, sizeof(buf),
                "%s: %zu de %zu texturas del pack (%zu con normal, %zu con especular LabPBR), %u px por bloque, "
                "atlas HD %s, %.1f s",
                texturePackName(packPath).c_str(), rep.tilesReplaced, rep.tilesUsed, rep.withNormal, rep.withSpecular,
                rep.texelsPerBlock, size, rep.seconds);
  rep.summary = buf;
  if (rep.unidentified)
    rep.summary += " | " + std::to_string(rep.unidentified) + " zonas del atlas sin identificar (quedan vanilla)";
  if (droppedRects) rep.summary += " | " + std::to_string(droppedRects) + " caras fusionadas sin sitio (vanilla)";
  if (pack.overlayCount()) rep.summary += " | " + std::to_string(pack.overlayCount()) + " overlays";
  return true;
}

}  // namespace mcrt
