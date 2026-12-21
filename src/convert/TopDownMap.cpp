#include "convert/TopDownMap.h"

#include "convert/Converter.h"
#include "convert/Nbt.h"
#include "convert/Process.h"

#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace mcrt {

BlockRect intersect(const BlockRect& a, const BlockRect& b) {
  return {std::max(a.x0, b.x0), std::max(a.z0, b.z0), std::min(a.x1, b.x1), std::min(a.z1, b.z1)};
}

int topDownRenderSize(int occupiedMaxSide, double pxPerBlock) {
  return std::clamp(int(std::ceil(std::max(1, occupiedMaxSide) * pxPerBlock / kTopDownFill)), 64, 8192);
}

double schematicMapScale(int occupiedMaxSide) {
  const int side = std::max(1, occupiedMaxSide);
  return side <= 2048 ? double(std::min(8, 2048 / side)) : 2048.0 / side;
}

double worldMapScale(int spanBlocks) { return std::min(2.0, 4096.0 / double(std::max(1, spanBlocks))); }

void blitTopDown(const uint8_t* src, int size, const BlockRect& occ, MapImage& dst) {
  if (occ.empty() || dst.rgba.empty() || size <= 0) return;
  const double s = kTopDownFill * size / double(std::max(occ.width(), occ.length()));
  const double cx = occ.x0 + occ.width() * 0.5, cz = occ.z0 + occ.length() * 0.5;
  const double k = dst.pxPerBlock;
  const int px0 = std::max(0, int(std::floor((occ.x0 - dst.originX) * k)));
  const int px1 = std::min(dst.width, int(std::ceil((occ.x1 + 1 - dst.originX) * k)));
  const int py0 = std::max(0, int(std::floor((occ.z0 - dst.originZ) * k)));
  const int py1 = std::min(dst.height, int(std::ceil((occ.z1 + 1 - dst.originZ) * k)));
  for (int py = py0; py < py1; ++py) {
    const double Z = dst.originZ + (py + 0.5) / k;
    if (Z < occ.z0 || Z >= occ.z1 + 1) continue;
    const int sy = int(std::floor(size * 0.5 + (Z - cz) * s));
    if (sy < 0 || sy >= size) continue;
    for (int px = px0; px < px1; ++px) {
      const double X = dst.originX + (px + 0.5) / k;
      if (X < occ.x0 || X >= occ.x1 + 1) continue;
      const int sx = int(std::floor(size * 0.5 + (X - cx) * s));
      if (sx < 0 || sx >= size) continue;
      const uint8_t* p = src + (size_t(sy) * size_t(size) + size_t(sx)) * 4;
      if (p[3] == 0) continue;
      std::memcpy(&dst.rgba[(size_t(py) * size_t(dst.width) + size_t(px)) * 4], p, 4);
    }
  }
}

// ---------------------------------------------------------------------------------------------
namespace {

// Bloque que fija el encuadre de mcschemora: encuadra la geometría que dibuja (un poste de valla en
// el borde mueve la imagen), así que una capa por debajo lleva este bloque en las 4 esquinas de la
// caja ocupada. Es casi del color del fondo del mapa y solo asoma si la esquina está vacía.
constexpr const char* kFrameMarker = "minecraft:black_concrete";

bool readFile(const std::string& path, std::vector<uint8_t>& out) {
  std::ifstream f(u8path(path), std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

bool writeFile(const std::string& path, const std::vector<uint8_t>& data, std::string& error) {
  std::ofstream f(u8path(path), std::ios::binary);
  if (!f || !f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()))) {
    error = "No se puede escribir " + path;
    return false;
  }
  return true;
}

bool loadPng(const std::string& path, std::vector<uint8_t>& rgba, int& size, std::string& error) {
  std::vector<uint8_t> bytes;
  if (!readFile(path, bytes)) {
    error = "No se puede leer " + path;
    return false;
  }
  int w = 0, h = 0, n = 0;
  stbi_uc* px = stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &n, 4);
  if (!px || w != h) {
    if (px) stbi_image_free(px);
    error = "PNG del mapa ilegible o no cuadrado: " + path;
    return false;
  }
  rgba.assign(px, px + size_t(w) * size_t(h) * 4);
  stbi_image_free(px);
  size = w;
  return true;
}

// mcschemora <args...>; la última línea "Error:" explica un fallo.
bool runTool(const McschemoraTool& t, const std::vector<std::string>& args, const std::string& out, const LogFn& log,
             std::string& error) {
  if (!fs::exists(u8path(t.exe))) {
    error = "No encuentro " + t.exe + " (debe estar junto a mcrt; se compila con el proyecto)";
    return false;
  }
  std::vector<std::string> a{t.exe};
  if (t.offline) a.push_back("--offline");
  a.insert(a.end(), args.begin(), args.end());
  if (log) {
    std::string cmd;
    for (auto& s : a) cmd += (cmd.empty() ? "" : " ") + (s.find(' ') != std::string::npos ? "\"" + s + "\"" : s);
    log("$ " + cmd);
  }
  std::string output, lastError;
  int code = runProcess(a, output, [&](const std::string& l) {
    if (l.rfind("Error:", 0) == 0 || l.rfind("error:", 0) == 0) lastError = l;
  });
  if (code != 0 || !fs::exists(u8path(out))) {
    error = "mcschemora " + args.front() + " falló (código " + std::to_string(code) + ")" +
            (lastError.empty() ? "" : ": " + lastError);
    return false;
  }
  return true;
}

// ----------------------------------------------------------------- Sponge Schematic v3 en árbol
nbt::Value* child(nbt::Value* v, std::string_view key) {
  if (!v || v->tag != nbt::TagCompound) return nullptr;
  for (auto& [k, c] : v->compound)
    if (k == key) return &c;
  return nullptr;
}

struct Sponge {
  nbt::Value  root;
  nbt::Value* sch = nullptr;
  nbt::Value* blocks = nullptr;
  int         W = 0, H = 0, L = 0;
};

bool loadSponge(const std::string& path, Sponge& s, std::string& error) {
  std::vector<uint8_t> raw;
  if (!readFile(path, raw)) {
    error = "No se puede leer " + path;
    return false;
  }
  if (!nbt::parseCompressed(raw.data(), raw.size(), s.root, error)) return false;
  s.sch = child(&s.root, "Schematic");
  if (!s.sch) s.sch = &s.root;
  s.blocks = child(s.sch, "Blocks");
  if (s.sch->num("Version") != 3 || !s.blocks || !child(s.blocks, "Data") || !child(s.blocks, "Palette")) {
    error = "Formato .schem inesperado (se esperaba Sponge v3 de mcschemora): " + path;
    return false;
  }
  s.W = int(s.sch->num("Width") & 0xFFFF);
  s.H = int(s.sch->num("Height") & 0xFFFF);
  s.L = int(s.sch->num("Length") & 0xFFFF);
  return true;
}

bool saveSponge(const Sponge& s, const std::string& path, std::string& error) {
  nbt::Writer w;
  w.putValue("", s.root);
  return writeFile(path, nbt::gzip(w.out), error);
}

bool decodeVarints(const std::vector<int8_t>& in, size_t count, std::vector<uint32_t>& out) {
  out.assign(count, 0);
  size_t i = 0;
  for (size_t k = 0; k < count; ++k) {
    uint32_t v = 0;
    int shift = 0;
    for (;;) {
      if (i >= in.size() || shift > 28) return false;
      uint8_t b = uint8_t(in[i++]);
      v |= uint32_t(b & 0x7F) << shift;
      if (!(b & 0x80)) break;
      shift += 7;
    }
    out[k] = v;
  }
  return true;
}

std::vector<int8_t> encodeVarints(const std::vector<uint32_t>& cells) {
  std::vector<int8_t> out;
  out.reserve(cells.size());
  for (uint32_t v : cells) {
    while (v >= 0x80) {
      out.push_back(int8_t((v & 0x7F) | 0x80));
      v >>= 7;
    }
    out.push_back(int8_t(v));
  }
  return out;
}

bool spongeCells(const Sponge& s, nbt::Value* holder, std::vector<uint32_t>& cells, std::string& error) {
  nbt::Value* data = child(holder, "Data");
  if (!data || !decodeVarints(data->bytes, size_t(s.W) * size_t(s.H) * size_t(s.L), cells)) {
    error = "Datos del .schem truncados";
    return false;
  }
  return true;
}

void setShort(nbt::Value* v, int x) {
  if (v) v->i = int16_t(uint16_t(x));
}

// Entidades de bloque (Pos int[3]) y entidades (Pos double[3]): filtra y desplaza.
void editPositions(nbt::Value* list, bool doubles, const std::function<bool(double x, double z)>& keep, int dx, int dy,
                   int dz) {
  if (!list || list->tag != nbt::TagList) return;
  std::vector<nbt::Value> kept;
  for (nbt::Value& e : list->list) {
    nbt::Value* pos = child(&e, "Pos");
    if (!pos) continue;
    if (doubles && pos->list.size() == 3) {
      if (!keep(pos->list[0].d, pos->list[2].d)) continue;
      pos->list[0].d += dx;
      pos->list[1].d += dy;
      pos->list[2].d += dz;
    } else if (!doubles && pos->ints.size() == 3) {
      if (!keep(pos->ints[0], pos->ints[2])) continue;
      pos->ints[0] += dx;
      pos->ints[1] += dy;
      pos->ints[2] += dz;
    } else {
      continue;
    }
    kept.push_back(std::move(e));
  }
  list->list = std::move(kept);
}

BlockRect occupiedColumns(const std::vector<uint32_t>& cells, int W, int H, int L, const std::vector<bool>& isAir) {
  BlockRect r{W, L, -1, -1};
  for (int y = 0; y < H; ++y)
    for (int z = 0; z < L; ++z)
      for (int x = 0; x < W; ++x) {
        uint32_t c = cells[(size_t(y) * size_t(L) + size_t(z)) * size_t(W) + size_t(x)];
        if (c < isAir.size() && isAir[c]) continue;
        r.x0 = std::min(r.x0, x);
        r.x1 = std::max(r.x1, x);
        r.z0 = std::min(r.z0, z);
        r.z1 = std::max(r.z1, z);
      }
  return r;
}

// Copia para el render del mapa: una capa más por debajo con el marcador en las esquinas de 'occ'.
bool writeFramedCopy(const std::string& in, const BlockRect& occ, const std::string& out, std::string& error) {
  Sponge s;
  std::vector<uint32_t> cells;
  if (!loadSponge(in, s, error) || !spongeCells(s, s.blocks, cells, error)) return false;
  nbt::Value* pal = child(s.blocks, "Palette");
  uint32_t marker = 0;
  bool found = false;
  for (auto& [name, v] : pal->compound) {
    marker = std::max(marker, uint32_t(v.i) + 1);
    if (name == kFrameMarker) {
      marker = uint32_t(v.i);
      found = true;
      break;
    }
  }
  if (!found) {
    nbt::Value id;
    id.tag = nbt::TagInt;
    id.i = marker;
    pal->compound.emplace_back(kFrameMarker, id);
  }
  const size_t layer = size_t(s.W) * size_t(s.L);
  std::vector<uint32_t> framed(layer + cells.size(), 0);
  std::copy(cells.begin(), cells.end(), framed.begin() + std::ptrdiff_t(layer));
  for (int z : {occ.z0, occ.z1})
    for (int x : {occ.x0, occ.x1}) framed[size_t(z) * size_t(s.W) + size_t(x)] = marker;
  child(s.blocks, "Data")->bytes = encodeVarints(framed);
  setShort(child(s.sch, "Height"), s.H + 1);
  if (nbt::Value* off = child(s.sch, "Offset"); off && off->ints.size() == 3) off->ints[1] -= 1;
  auto all = [](double, double) { return true; };
  editPositions(child(s.blocks, "BlockEntities"), false, all, 0, 1, 0);
  editPositions(child(s.sch, "Entities"), true, all, 0, 1, 0);
  auto& c = s.sch->compound;  // los biomas no hacen falta para el mapa y ya no encajan en altura
  c.erase(std::remove_if(c.begin(), c.end(), [](auto& kv) { return kv.first == "Biomes"; }), c.end());
  return saveSponge(s, out, error);
}

std::string fmtScale(double v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.3f", v);
  return buf;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
bool cropSchem(const std::string& in, const BlockRect& r, const std::string& out, std::string& error) {
  Sponge s;
  std::vector<uint32_t> cells;
  if (!loadSponge(in, s, error) || !spongeCells(s, s.blocks, cells, error)) return false;
  const BlockRect c = intersect(r, BlockRect{0, 0, s.W - 1, s.L - 1});
  if (c.empty()) {
    error = "La zona elegida queda fuera del schematic";
    return false;
  }
  auto crop = [&](const std::vector<uint32_t>& src) {
    std::vector<uint32_t> dst(size_t(c.width()) * size_t(s.H) * size_t(c.length()));
    for (int y = 0; y < s.H; ++y)
      for (int z = 0; z < c.length(); ++z)
        for (int x = 0; x < c.width(); ++x)
          dst[(size_t(y) * size_t(c.length()) + size_t(z)) * size_t(c.width()) + size_t(x)] =
              src[(size_t(y) * size_t(s.L) + size_t(z + c.z0)) * size_t(s.W) + size_t(x + c.x0)];
    return dst;
  };
  child(s.blocks, "Data")->bytes = encodeVarints(crop(cells));
  if (nbt::Value* biomes = child(s.sch, "Biomes")) {
    std::vector<uint32_t> b;
    if (spongeCells(s, biomes, b, error)) child(biomes, "Data")->bytes = encodeVarints(crop(b));
    else {  // biomas de otro tamaño: no afectan al render (mcschemora no evalúa tintes)
      auto& v = s.sch->compound;
      v.erase(std::remove_if(v.begin(), v.end(), [](auto& kv) { return kv.first == "Biomes"; }), v.end());
    }
  }
  auto inside = [&](double x, double z) { return x >= c.x0 && x < c.x1 + 1 && z >= c.z0 && z < c.z1 + 1; };
  editPositions(child(s.blocks, "BlockEntities"), false, inside, -c.x0, 0, -c.z0);
  editPositions(child(s.sch, "Entities"), true, inside, -c.x0, 0, -c.z0);
  setShort(child(s.sch, "Width"), c.width());
  setShort(child(s.sch, "Length"), c.length());
  if (nbt::Value* off = child(s.sch, "Offset"); off && off->ints.size() == 3) {
    off->ints[0] += c.x0;
    off->ints[2] += c.z0;
  }
  return saveSponge(s, out, error);
}

bool schematicDims(const std::string& path, int& w, int& h, int& l) {
  Sponge s;
  std::string error;
  if (!loadSponge(path, s, error)) return false;
  w = s.W;
  h = s.H;
  l = s.L;
  return w > 0 && h > 0 && l > 0;
}

bool schematicHasBlocks(const std::string& path) {
  Sponge s;
  std::vector<uint32_t> cells;
  std::string error;
  if (!loadSponge(path, s, error) || !spongeCells(s, s.blocks, cells, error)) return false;
  std::vector<bool> air;
  for (auto& [name, v] : child(s.blocks, "Palette")->compound) {
    if (v.i < 0 || v.i > 1'000'000) continue;
    if (size_t(v.i) >= air.size()) air.resize(size_t(v.i) + 1, false);
    const std::string base = name.substr(0, name.find('['));
    air[size_t(v.i)] = base == "minecraft:air" || base == "minecraft:cave_air" || base == "minecraft:void_air";
  }
  for (uint32_t cell : cells)
    if (cell >= air.size() || !air[cell]) return true;
  return false;
}

bool normalizeSchematic(const McschemoraTool& tool, const std::string& path, SchematicMap& info, const LogFn& log,
                        std::string& error) {
  auto say = [&](const std::string& s) { if (log) log(s); };
  info = SchematicMap{};
  // 1. Cualquier formato -> Sponge v3 (una sola región): se puede leer y recortar aquí.
  // PARA CLAUDE: si ya es Sponge v3 se usa tal cual, sin "convert": ese paso rechazaba los
  // schematics gigantes (array NBT > 100M) que aqui se leen y recortan sin problema.
  {
    Sponge probe;
    std::string probeErr;
    if (loadSponge(path, probe, probeErr)) {
      info.normalized = path;
      say("Schematic Sponge v3 " + std::to_string(probe.W) + "x" + std::to_string(probe.H) + "x" +
          std::to_string(probe.L) + ": se lee directamente, sin convertir");
    }
  }
  if (info.normalized.empty()) info.normalized = Converter::cachePath(path, "norm1", ".schem");
  const std::string lossyMark = info.normalized + ".lossy";
  if (info.normalized != path && !fs::exists(u8path(info.normalized))) {
    say("Leyendo el schematic con mcschemora...");
    std::string e;
    if (!runTool(tool, {"convert", path, info.normalized, "--force", "--flatten"}, info.normalized, log, e)) {
      say(e + "; reintento con --allow-loss");
      if (!runTool(tool, {"convert", path, info.normalized, "--force", "--flatten", "--allow-loss"}, info.normalized, log,
                   error))
        return false;
      std::string ignored;
      writeFile(lossyMark, {}, ignored);
    }
  }
  info.lossy = fs::exists(u8path(lossyMark));

  // 2. Columnas ocupadas
  Sponge s;
  std::vector<uint32_t> cells;
  if (!loadSponge(info.normalized, s, error) || !spongeCells(s, s.blocks, cells, error)) return false;
  info.width = s.W;
  info.height = s.H;
  info.length = s.L;
  std::vector<bool> air;
  for (auto& [name, v] : child(s.blocks, "Palette")->compound) {
    if (v.i < 0 || v.i > 1'000'000) continue;
    if (size_t(v.i) >= air.size()) air.resize(size_t(v.i) + 1, false);
    air[size_t(v.i)] = name == "minecraft:air" || name == "minecraft:cave_air" || name == "minecraft:void_air";
  }
  info.occupied = occupiedColumns(cells, s.W, s.H, s.L, air);
  if (info.occupied.empty()) {
    error = "El schematic no tiene bloques";
    return false;
  }
  return true;
}

bool schematicZoneFile(const McschemoraTool& tool, const std::string& path, const BlockRect& r, std::string& out,
                       const LogFn& log, std::string& error) {
  SchematicMap info;
  if (!normalizeSchematic(tool, path, info, log, error)) return false;
  if (r.contains(info.occupied)) {
    out = path;
    return true;
  }
  out = Converter::cachePath(path,
                             "crop1:" + std::to_string(r.x0) + "," + std::to_string(r.z0) + "," + std::to_string(r.x1) +
                                 "," + std::to_string(r.z1),
                             ".schem");
  if (fs::exists(u8path(out))) return true;
  if (log) log("Recortando X[" + std::to_string(r.x0) + "," + std::to_string(r.x1) + "] Z[" + std::to_string(r.z0) + "," +
               std::to_string(r.z1) + "] de " + std::to_string(info.width) + "x" + std::to_string(info.length));
  return cropSchem(info.normalized, r, out, error);
}

bool buildSchematicMap(const McschemoraTool& tool, const std::string& path, MapImage& map, SchematicMap& info,
                       const LogFn& log, std::string& error) {
  auto say = [&](const std::string& s) { if (log) log(s); };
  if (!normalizeSchematic(tool, path, info, log, error)) return false;

  // 3. Render desde arriba (con las esquinas fijadas) y copia al mapa.
  // PARA CLAUDE: si el volumen pasa el limite de mcschemora, el mapa se pinta por baldosas
  // recortadas (cada una bajo el limite) y se compone con blitTopDown por rectangulo ocupado.
  const int side = std::max(info.occupied.width(), info.occupied.length());
  const double scale = schematicMapScale(side);
  map = MapImage{};
  map.pxPerBlock = scale;
  map.originX = info.occupied.x0;
  map.originZ = info.occupied.z0;
  map.width = std::max(1, int(std::ceil(info.occupied.width() * scale)));
  map.height = std::max(1, int(std::ceil(info.occupied.length() * scale)));
  map.rgba.assign(size_t(map.width) * size_t(map.height) * 4, 0);

  auto paint = [&](const std::string& src, const BlockRect& occLocal, const BlockRect& occGlobal,
                   const std::string& key) {
    const int occSide = std::max(occLocal.width(), occLocal.length());
    const int size = topDownRenderSize(occSide, std::max(1.0, scale));
    const std::string png = Converter::cachePath(path, key + ":" + std::to_string(size), ".png");
    if (!fs::exists(u8path(png))) {
      const std::string framed = Converter::cachePath(path, key + "framed", ".schem");
      if (!writeFramedCopy(src, occLocal, framed, error)) return false;
      bool ok = runTool(tool,
                        {"render", framed, png, "--size", std::to_string(size), "--elevation", "90", "--azimuth", "0",
                         "--transparent", "--force"},
                        png, log, error);
      std::error_code ec;
      fs::remove(u8path(framed), ec);
      if (!ok) return false;
    }
    std::vector<uint8_t> rgba;
    int pngSize = 0;
    if (!loadPng(png, rgba, pngSize, error)) return false;
    blitTopDown(rgba.data(), pngSize, occGlobal, map);
    return true;
  };

  const int64_t volume = int64_t(info.width) * info.height * info.length;
  if (volume <= kMcschemoraMaxCells) {
    say("Pintando el mapa con mcschemora...");
    return paint(info.normalized, info.occupied, info.occupied, "top2");
  }
  const int tile = worldTileSide(info.height);
  say("Schematic gigante (" + std::to_string(volume) + " celdas): mapa en baldosas de " + std::to_string(tile) +
      "x" + std::to_string(tile));
  for (int tz = 0; tz < info.length; tz += tile)
    for (int tx = 0; tx < info.width; tx += tile) {
      const BlockRect rect{tx, tz, std::min(info.width - 1, tx + tile - 1), std::min(info.length - 1, tz + tile - 1)};
      const BlockRect occ = intersect(rect, info.occupied);
      if (occ.empty()) continue;
      const std::string crop = Converter::cachePath(
          path, "mapcrop:" + std::to_string(tx) + "," + std::to_string(tz) + "," + std::to_string(tile), ".schem");
      if (!fs::exists(u8path(crop)) && !cropSchem(info.normalized, rect, crop, error)) return false;
      if (!schematicHasBlocks(crop)) continue;  // baldosa todo aire: nada que pintar
      const BlockRect occLocal{occ.x0 - tx, occ.z0 - tz, occ.x1 - tx, occ.z1 - tz};
      if (!paint(crop, occLocal, occ, "top2t:" + std::to_string(tx) + "," + std::to_string(tz))) return false;
    }
  return true;
}

// ---------------------------------------------------------------------------------------------
namespace {

bool readRect(const std::string& path, BlockRect& r, bool& empty) {
  std::ifstream f(u8path(path));
  std::string word;
  if (!(f >> word)) return false;
  empty = word == "empty";
  if (empty) return true;
  std::istringstream first(word);
  return bool(first >> r.x0) && bool(f >> r.z0 >> r.x1 >> r.z1);
}

void writeRect(const std::string& path, const BlockRect* r) {
  std::ofstream f(u8path(path));
  if (r) f << r->x0 << ' ' << r->z0 << ' ' << r->x1 << ' ' << r->z1 << '\n';
  else f << "empty\n";
}

// Una región: superficie -> .schem 512x2x512 (marcadores debajo) -> PNG cenital -> mapa.
// Todo en caché por región. false + 'fatal' = formato del mundo no soportado (parar todo).
bool paintRegion(const McschemoraTool& tool, const std::string& zip, const std::string& dim, WorldSurfaceReader& rd,
                 int rx, int rz, double srcScale, MapImage& map, std::mutex& mapMutex, BlockRect& painted,
                 std::string& error, bool& fatal) {
  painted = BlockRect{};
  const std::string key = "map2:" + dim + ":" + std::to_string(rx) + "," + std::to_string(rz) + ":" + fmtScale(srcScale);
  const std::string png = Converter::cachePath(zip, key, ".png");
  const std::string rectPath = png + ".rect";
  BlockRect occ;
  bool empty = false;
  if (!readRect(rectPath, occ, empty) || (!empty && !fs::exists(u8path(png)))) {
    RegionSurface surf;
    if (!rd.read(rx, rz, surf, error)) {
      fatal = true;
      return false;
    }
    if (surf.columns == 0) {
      writeRect(rectPath, nullptr);
      return true;
    }
    occ = BlockRect{512, 512, -1, -1};
    for (int z = 0; z < 512; ++z)
      for (int x = 0; x < 512; ++x)
        if (surf.cells[size_t(z) * 512 + size_t(x)]) {
          occ.x0 = std::min(occ.x0, x);
          occ.x1 = std::max(occ.x1, x);
          occ.z0 = std::min(occ.z0, z);
          occ.z1 = std::max(occ.z1, z);
        }
    std::vector<std::string> palette = surf.palette;
    // La región puede tener ya el bloque del marcador: un nombre repetido en Palette (un compound) hace que
    // mcschemora pierda una entrada ("Missing palette index").
    auto found = std::find(palette.begin(), palette.end(), kFrameMarker);
    const uint32_t marker = uint32_t(found - palette.begin());
    if (found == palette.end()) palette.push_back(kFrameMarker);
    std::vector<uint32_t> cells(512 * 2 * 512, 0);
    for (int z : {occ.z0, occ.z1})
      for (int x : {occ.x0, occ.x1}) cells[size_t(z) * 512 + size_t(x)] = marker;
    std::copy(surf.cells.begin(), surf.cells.end(), cells.begin() + 512 * 512);
    const std::string schem = pathToUtf8(u8path(png).replace_extension(".schem"));
    size_t bytes = 0;
    if (!writeSpongeSchem(schem, cells, 512, 2, 512, rx * 512, 0, rz * 512, palette, rd.dataVersion(), bytes, error))
      return false;
    const int size = topDownRenderSize(std::max(occ.width(), occ.length()), srcScale);
    bool ok = runTool(tool,
                      {"render", schem, png, "--size", std::to_string(size), "--elevation", "90", "--azimuth", "0",
                       "--transparent", "--force"},
                      png, {}, error);
    std::error_code ec;
    fs::remove(u8path(schem), ec);
    if (!ok) {
      error = "región " + std::to_string(rx) + "," + std::to_string(rz) + ": " + error;
      return false;
    }
    occ = BlockRect{occ.x0 + rx * 512, occ.z0 + rz * 512, occ.x1 + rx * 512, occ.z1 + rz * 512};
    writeRect(rectPath, &occ);
  }
  if (empty) return true;
  std::vector<uint8_t> rgba;
  int size = 0;
  if (!loadPng(png, rgba, size, error)) return false;
  std::lock_guard<std::mutex> lk(mapMutex);
  blitTopDown(rgba.data(), size, occ, map);
  painted = occ;
  return true;
}

}  // namespace

bool buildWorldMap(const McschemoraTool& tool, const std::string& zip, const std::string& dim, MapImage& map,
                   std::mutex& mapMutex, const std::function<void(const WorldMapProgress&)>& onProgress,
                   const std::atomic<bool>& cancel, const LogFn& log, std::string& error) {
  WorldSurfaceReader probe;
  if (!probe.open(zip, dim, error)) return false;
  auto regions = probe.regions();
  if (regions.empty()) {
    error = "El mundo no tiene regiones en la dimensión " + dim;
    return false;
  }
  WorldMapProgress prog;
  prog.total = int(regions.size());
  prog.bounds = BlockRect{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
  for (auto [rx, rz] : regions) {
    prog.bounds.x0 = std::min(prog.bounds.x0, rx * 512);
    prog.bounds.z0 = std::min(prog.bounds.z0, rz * 512);
    prog.bounds.x1 = std::max(prog.bounds.x1, rx * 512 + 511);
    prog.bounds.z1 = std::max(prog.bounds.z1, rz * 512 + 511);
  }
  const double scale = worldMapScale(std::max(prog.bounds.width(), prog.bounds.length()));
  {
    std::lock_guard<std::mutex> lk(mapMutex);
    map = MapImage{};
    map.pxPerBlock = scale;
    map.originX = prog.bounds.x0;
    map.originZ = prog.bounds.z0;
    map.width = std::max(1, int(std::ceil(prog.bounds.width() * scale)));
    map.height = std::max(1, int(std::ceil(prog.bounds.length() * scale)));
    map.rgba.assign(size_t(map.width) * size_t(map.height) * 4, 0);
  }
  // Primero las regiones cercanas al spawn: es donde empieza la selección
  WorldInfo wi = readWorldInfo(zip);
  const int sx = dim == "overworld" ? wi.spawnX : 0, sz = dim == "overworld" ? wi.spawnZ : 0;
  std::sort(regions.begin(), regions.end(), [&](auto a, auto b) {
    auto d = [&](std::pair<int, int> r) {
      double dx = r.first * 512 + 256 - sx, dz = r.second * 512 + 256 - sz;
      return dx * dx + dz * dz;
    };
    return d(a) < d(b);
  });
  if (log) log("Mapa: " + std::to_string(regions.size()) + " regiones, " + fmtScale(scale) + " px/bloque");
  onProgress(prog);

  const double srcScale = std::clamp(scale, 1.0, 2.0);
  const unsigned workers =
      std::max(1u, std::min<unsigned>(unsigned(regions.size()), std::max(1u, std::thread::hardware_concurrency() / 2)));
  std::atomic<size_t> next{0};
  std::atomic<bool> fatal{false};
  std::mutex progMutex;
  std::string fatalError;
  auto work = [&]() {
    WorldSurfaceReader rd;
    std::string e;
    if (!rd.open(zip, dim, e)) {
      std::lock_guard<std::mutex> lk(progMutex);
      if (!fatal) fatalError = e;
      fatal = true;
      return;
    }
    for (size_t i = next++; i < regions.size() && !cancel && !fatal; i = next++) {
      std::string re;
      bool isFatal = false;
      BlockRect occ;
      bool ok = paintRegion(tool, zip, dim, rd, regions[i].first, regions[i].second, srcScale, map, mapMutex, occ, re,
                            isFatal);
      std::lock_guard<std::mutex> lk(progMutex);
      if (ok && !occ.empty())
        prog.painted = prog.painted.empty() ? occ
                                            : BlockRect{std::min(prog.painted.x0, occ.x0), std::min(prog.painted.z0, occ.z0),
                                                        std::max(prog.painted.x1, occ.x1), std::max(prog.painted.z1, occ.z1)};
      if (isFatal) {
        if (!fatal) fatalError = re;
        fatal = true;
        return;
      }
      ++prog.done;
      if (!ok) {
        ++prog.failed;
        if (prog.warning.empty()) prog.warning = re;
      }
      onProgress(prog);
    }
  };
  std::vector<std::thread> pool;
  for (unsigned w = 1; w < workers; ++w) pool.emplace_back(work);
  work();
  for (auto& t : pool) t.join();
  if (fatal) {
    error = fatalError;
    return false;
  }
  if (cancel) {
    error = "Cancelado";
    return false;
  }
  if (prog.failed == prog.total) {
    error = "No se pudo pintar ninguna región: " + prog.warning;
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------
void MapBuilder::launch(bool isWorld, std::function<bool(std::string&)> job) {
  cancel();
  {
    std::lock_guard<std::mutex> lk(mutex_);
    status_ = Status{};
    status_.running = true;
    status_.isWorld = isWorld;
    ++version_;
  }
  {
    std::lock_guard<std::mutex> lk(mapMutex_);
    image_ = MapImage{};
  }
  worker_ = std::thread([this, job]() {
    std::string err;
    bool ok = job(err);
    std::lock_guard<std::mutex> lk(mutex_);
    status_.running = false;
    status_.stage.clear();
    if (!ok) status_.error = err;
    ++version_;
  });
}

void MapBuilder::startSchematic(const McschemoraTool& tool, const std::string& path) {
  launch(false, [this, tool, path](std::string& err) {
    MapImage img;
    SchematicMap info;
    auto stage = [this](const std::string& l) {
      std::lock_guard<std::mutex> lk(mutex_);
      if (l.rfind("$ ", 0) != 0) status_.stage = l;
    };
    if (!buildSchematicMap(tool, path, img, info, stage, err)) return false;
    {
      std::lock_guard<std::mutex> lk(mapMutex_);
      image_ = std::move(img);
    }
    std::lock_guard<std::mutex> lk(mutex_);
    status_.schematic = info;
    ++version_;
    return true;
  });
}

void MapBuilder::startWorld(const McschemoraTool& tool, const std::string& zip, const std::string& dimension) {
  launch(true, [this, tool, zip, dimension](std::string& err) {
    auto progress = [this](const WorldMapProgress& p) {
      std::lock_guard<std::mutex> lk(mutex_);
      status_.world = p;
      status_.stage = "Pintando el mapa: " + std::to_string(p.done) + "/" + std::to_string(p.total) + " regiones";
      ++version_;
    };
    return buildWorldMap(tool, zip, dimension, image_, mapMutex_, progress, cancel_, {}, err);
  });
}

void MapBuilder::cancel() {
  cancel_ = true;
  if (worker_.joinable()) worker_.join();
  cancel_ = false;
}

MapBuilder::Status MapBuilder::status() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return status_;
}

bool MapBuilder::takeImage(MapImage& out) {
  {
    std::lock_guard<std::mutex> lk(mutex_);
    if (version_ == taken_) return false;
    taken_ = version_;
  }
  std::lock_guard<std::mutex> lk(mapMutex_);
  out = image_;
  return true;
}

}  // namespace mcrt
