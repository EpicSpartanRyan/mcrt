#include "convert/Converter.h"

#include "convert/Process.h"
#include "scene/GltfLoader.h"
#include "scene/ResourcePack.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace mcrt {

Converter::Converter() = default;
Converter::~Converter() {
  if (worker_.joinable()) worker_.join();
}

void Converter::configure(const std::string& exeDir, bool offline) {
  exeDir_ = exeDir;
  offline_ = offline;
}

std::string Converter::cacheDir() {
  fs::path p = fs::temp_directory_path() / "mcrt_cache";
  std::error_code ec;
  fs::create_directories(p, ec);
  return pathToUtf8(p);
}

std::string Converter::mcschemoraPath() const {
#ifdef _WIN32
  return pathToUtf8(u8path(exeDir_) / "mcschemora.exe");
#else
  return pathToUtf8(u8path(exeDir_) / "mcschemora");
#endif
}

std::string Converter::cachePath(const std::string& input, const std::string& extra, const char* ext) {
  std::error_code ec;
  auto t = fs::last_write_time(u8path(input), ec);
  uint64_t h = 1469598103934665603ull;
  std::string key = pathToUtf8(fs::absolute(u8path(input), ec)) + "|" + extra + "|" +
                    std::to_string(ec ? 0 : t.time_since_epoch().count());
  for (char c : key) h = (h ^ uint8_t(c)) * 1099511628211ull;
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
  return pathToUtf8(u8path(Converter::cacheDir()) / (pathToUtf8(u8path(input).stem()) + "_" + buf + ext));
}

std::vector<std::string> Converter::renderCommand(const std::string& in, const std::string& out) const {
  std::vector<std::string> args = {mcschemoraPath()};
  if (offline_) args.push_back("--offline");
  args.insert(args.end(), {"render", in, out, "--force"});
  return args;
}

void Converter::appendLog(const std::string& s) {
  std::lock_guard<std::mutex> lk(mutex_);
  log_ += s;
  log_ += '\n';
  if (log_.size() > 64 * 1024) log_.erase(0, log_.size() - 48 * 1024);
}
void Converter::setStage(const std::string& s) {
  std::lock_guard<std::mutex> lk(mutex_);
  stage_ = s;
}
std::string Converter::log() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return log_;
}
std::string Converter::stage() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return stage_;
}

bool Converter::runMcschemora(const std::string& in, const std::string& out, std::string& err) {
  if (!fs::exists(u8path(mcschemoraPath()))) {
    err = "No encuentro " + mcschemoraPath() + " (debe estar junto a mcrt; se compila con el proyecto)";
    return false;
  }
  auto args = renderCommand(in, out);
  std::string cmdline;
  for (auto& a : args) cmdline += (cmdline.empty() ? "" : " ") + (a.find(' ') != std::string::npos ? "\"" + a + "\"" : a);
  appendLog("$ " + cmdline);
  // mcschemora avisa una vez por bloque con tinte; se resumen para no inundar el log
  size_t warnings = 0;
  std::string output;
  auto t0 = std::chrono::steady_clock::now();
  std::string lastError;
  int code = runProcess(args, output, [&](const std::string& l) {
    if (l.rfind("Error:", 0) == 0 || l.rfind("error:", 0) == 0) lastError = l;
    if (l.rfind("Warning:", 0) == 0) {
      if (++warnings <= 5) appendLog(l);
      return;
    }
    appendLog(l);
  });
  if (warnings > 5) appendLog("  (+" + std::to_string(warnings - 5) + " avisos más de mcschemora)");
  if (code != 0 || !fs::exists(u8path(out))) {
    err = "mcschemora falló (código " + std::to_string(code) + ")" +
          (lastError.empty() ? ". Revisa el log de conversión." : ": " + lastError);
    if (output.find("UnknownIssuer") != std::string::npos || output.find("certificate") != std::string::npos)
      err += " Un proxy TLS bloquea la descarga de texturas de Minecraft (ver README).";
    return false;
  }
  char buf[128];
  std::snprintf(buf, sizeof(buf), "GLB listo (%.2f MB) en %.2f s", double(fs::file_size(u8path(out))) / 1e6,
                std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count());
  appendLog(buf);
  return true;
}

bool Converter::schematicToGlb(const std::string& in, std::vector<std::string>& glbs, std::string& err) {
  // PARA CLAUDE (schematics gigantes, 2026-12-21): mcschemora rechaza >16 777 216 celdas por
  // archivo. Un Sponge v3 mayor se recorta en baldosas bajo el limite (cropSchem conserva el
  // Offset, asi que cada GLB cae en su sitio) y se convierte en paralelo, igual que un mundo;
  // loadGlbScenes ya fusiona varios GLB. Sin esto, clipboard.schem de 108M celdas no cargaba.
  int w = 0, h = 0, l = 0;
  if (schematicDims(in, w, h, l) && int64_t(w) * h * l > kMcschemoraMaxCells) {
    const int tile = worldTileSide(h);
    const std::string listPath = cachePath(in, "schemtiles:" + std::to_string(tile), ".tiles");
    glbs.clear();
    {
      std::ifstream lf(u8path(listPath));
      std::string line;
      while (std::getline(lf, line))
        if (!line.empty()) glbs.push_back(line);
      bool allThere = !glbs.empty();
      for (auto& g : glbs) allThere = allThere && fs::exists(u8path(g));
      if (allThere) {
        appendLog("Usando " + std::to_string(glbs.size()) + " GLB en caché (" + listPath + ")");
        return true;
      }
      glbs.clear();
    }
    std::vector<std::string> schems;
    int emptyTiles = 0;
    for (int tz = 0; tz < l; tz += tile)
      for (int tx = 0; tx < w; tx += tile) {
        const BlockRect rect{tx, tz, std::min(w - 1, tx + tile - 1), std::min(l - 1, tz + tile - 1)};
        std::string crop = cachePath(in, "tile:" + std::to_string(tx) + "," + std::to_string(tz), ".schem");
        if (!fs::exists(u8path(crop))) {
          setStage("Recortando baldosa " + std::to_string(tx) + "," + std::to_string(tz) + "...");
          if (!cropSchem(in, rect, crop, err)) return false;
        }
        // PARA CLAUDE: baldosa todo aire se salta; mcschemora la rechazaria con
        // "no visible geometry" y abortaria la carga entera del schematic.
        if (!schematicHasBlocks(crop)) { ++emptyTiles; continue; }
        schems.push_back(crop);
      }
    if (emptyTiles) appendLog(std::to_string(emptyTiles) + " baldosa(s) vacía(s) omitida(s) (todo aire)");
    if (schems.empty()) { err = "El schematic no tiene bloques"; return false; }
    appendLog("Schematic gigante " + std::to_string(w) + "x" + std::to_string(h) + "x" + std::to_string(l) + " en " +
              std::to_string(schems.size()) + " baldosa(s) de " + std::to_string(tile) + "x" + std::to_string(tile));
    glbs.resize(schems.size());
    for (size_t i = 0; i < schems.size(); ++i)
      glbs[i] = pathToUtf8(u8path(schems[i]).replace_extension(".glb"));
    const unsigned workers =
        std::max(1u, std::min<unsigned>(unsigned(schems.size()), std::max(1u, std::thread::hardware_concurrency() / 2)));
    std::atomic<size_t> next{0}, done{0};
    std::atomic<bool> failed{false};
    std::mutex errMutex;
    std::vector<char> skipped(schems.size(), 0);
    auto work = [&]() {
      for (size_t i = next++; i < schems.size() && !failed; i = next++) {
        if (fs::exists(u8path(glbs[i]))) { ++done; continue; }
        std::string e;
        if (!runMcschemora(schems[i], glbs[i], e)) {
          // Solo bloques invisibles (barrera, luz...): baldosa vacia a efectos de render, no fatal.
          if (e.find("no visible geometry") != std::string::npos) {
            skipped[i] = 1;
            appendLog("Baldosa " + std::to_string(i + 1) + "/" + std::to_string(schems.size()) +
                      " sin geometría visible, omitida");
            ++done;
            continue;
          }
          std::lock_guard<std::mutex> lk(errMutex);
          if (!failed) err = "Baldosa " + std::to_string(i + 1) + "/" + std::to_string(schems.size()) + ": " + e;
          failed = true;
          return;
        }
        setStage("Convirtiendo con mcschemora: " + std::to_string(++done) + "/" + std::to_string(schems.size()) +
                 " baldosas...");
      }
    };
    setStage("Convirtiendo con mcschemora: 0/" + std::to_string(schems.size()) + " baldosas...");
    std::vector<std::thread> pool;
    for (unsigned i = 1; i < workers; ++i) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    if (failed) return false;
    std::vector<std::string> kept;
    for (size_t i = 0; i < glbs.size(); ++i)
      if (!skipped[i]) kept.push_back(glbs[i]);
    if (kept.empty()) { err = "El schematic no tiene geometría visible"; return false; }
    glbs = kept;
    std::ofstream lf(u8path(listPath));
    for (auto& g : glbs) lf << g << "\n";
    return true;
  }
  std::string glb = cachePath(in, "schem", ".glb");
  glbs = {glb};
  if (fs::exists(u8path(glb))) {
    appendLog("Usando GLB en caché: " + glb);
    return true;
  }
  setStage("Convirtiendo con mcschemora...");
  return runMcschemora(in, glb, err);
}

bool Converter::worldToGlb(const std::string& zip, const WorldSelection& s, std::vector<std::string>& glbs,
                           std::string& err) {
  std::string extra = "world3:" + std::to_string(s.x0) + "," + std::to_string(s.z0) + "," + std::to_string(s.x1) + "," +
                      std::to_string(s.z1) + "," + std::to_string(s.minY) + "," + std::to_string(s.maxY) + "," +
                      s.dimension;
  // Lista de baldosas en caché: un GLB por línea
  std::string listPath = cachePath(zip, extra, ".tiles");
  glbs.clear();
  {
    std::ifstream lf(u8path(listPath));
    std::string line;
    while (std::getline(lf, line))
      if (!line.empty()) glbs.push_back(line);
    bool allThere = !glbs.empty();
    for (auto& g : glbs) allThere = allThere && fs::exists(u8path(g));
    if (allThere) {
      appendLog("Usando " + std::to_string(glbs.size()) + " GLB en caché (" + listPath + ")");
      return true;
    }
    glbs.clear();
  }

  setStage("Leyendo regiones Anvil...");
  std::string prefix = pathToUtf8(u8path(listPath).replace_extension());
  std::vector<WorldTile> tiles;
  size_t blocks = 0;
  if (!exportWorldTiles(zip, s, prefix, [this](const std::string& l) { appendLog(l); }, tiles, blocks, err)) return false;
  appendLog(std::to_string(blocks) + " bloques en " + std::to_string(tiles.size()) + " baldosa(s)");

  // mcschemora en paralelo: cada baldosa es un proceso independiente
  glbs.resize(tiles.size());
  for (size_t i = 0; i < tiles.size(); ++i) glbs[i] = pathToUtf8(u8path(tiles[i].schemPath).replace_extension(".glb"));
  const unsigned workers = std::max(1u, std::min<unsigned>(unsigned(tiles.size()), std::max(1u, std::thread::hardware_concurrency() / 2)));
  std::atomic<size_t> next{0}, done{0};
  std::atomic<bool> failed{false};
  std::mutex errMutex;
  std::vector<char> skipped(tiles.size(), 0);
  auto work = [&]() {
    for (size_t i = next++; i < tiles.size() && !failed; i = next++) {
      std::string e;
      if (!runMcschemora(tiles[i].schemPath, glbs[i], e)) {
        if (e.find("no visible geometry") != std::string::npos) {
          skipped[i] = 1;
          appendLog("Baldosa " + std::to_string(i + 1) + "/" + std::to_string(tiles.size()) +
                    " sin geometría visible, omitida");
          ++done;
          continue;
        }
        std::lock_guard<std::mutex> lk(errMutex);
        if (!failed) err = "Baldosa " + std::to_string(i + 1) + "/" + std::to_string(tiles.size()) + ": " + e;
        failed = true;
        return;
      }
      setStage("Convirtiendo con mcschemora: " + std::to_string(++done) + "/" + std::to_string(tiles.size()) +
               " baldosas...");
    }
  };
  setStage("Convirtiendo con mcschemora: 0/" + std::to_string(tiles.size()) + " baldosas...");
  std::vector<std::thread> pool;
  for (unsigned w = 1; w < workers; ++w) pool.emplace_back(work);
  work();
  for (auto& t : pool) t.join();
  if (failed) return false;
  std::vector<std::string> kept;
  for (size_t i = 0; i < glbs.size(); ++i)
    if (!skipped[i]) kept.push_back(glbs[i]);
  if (kept.empty()) { err = "La zona no tiene geometría visible"; return false; }
  glbs = kept;
  std::ofstream lf(u8path(listPath));
  for (auto& g : glbs) lf << g << "\n";
  return true;
}

void Converter::runJob(Producer produceGlb, bool reload) {
  if (busy_) return;
  if (worker_.joinable()) worker_.join();
  busy_ = true;
  {
    std::lock_guard<std::mutex> lk(mutex_);
    log_.clear();
    pending_ = Result::None;
  }
  worker_ = std::thread([this, produceGlb, reload]() {
    auto t0 = std::chrono::steady_clock::now();
    std::vector<std::string> glbs;
    std::string err;
    bool ok = produceGlb(glbs, err);
    auto scene = std::make_unique<SceneData>();
    if (ok) {
      setStage(glbs.size() > 1 ? "Cargando " + std::to_string(glbs.size()) + " GLB..." : "Cargando GLB...");
      ok = loadGlbScenes(glbs, *scene, err);
    }
    std::string pack;
    int packRes = 128;
    {
      std::lock_guard<std::mutex> lk(mutex_);
      pack = packPath_;
      packRes = packMaxRes_;
    }
    scene->packRequested = pack;
    scene->packRequestedRes = packRes;
    if (ok) nameAtlasTiles(*scene);  // nombres de bloque para la sonda de enfoque (antes del pack, sobre el atlas vanilla)
    if (ok && !pack.empty()) {
      // Un pack que no se puede aplicar no impide abrir la escena: queda vanilla y se dice por qué
      setStage("Aplicando el texture pack " + texturePackName(pack) + "...");
      PackReport rep;
      std::string perr;
      if (applyTexturePack(*scene, pack, packRes, rep, perr)) scene->packSummary = rep.summary;
      else scene->packSummary = "ERROR texture pack " + texturePackName(pack) + ": " + perr;
      appendLog("[pack] " + scene->packSummary);
      std::printf("[pack] %s\n", scene->packSummary.c_str());
    }
    float secs = std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
    std::lock_guard<std::mutex> lk(mutex_);
    if (ok) {
      pending_ = Result::Ready;
      pendingScene_ = std::move(scene);
      pendingReload_ = reload;
      lastGlbs_ = glbs;
      char buf[128];
      std::snprintf(buf, sizeof(buf), "Escena lista en %.1f s", secs);
      pendingMessage_ = buf;
    } else {
      pending_ = Result::Failed;
      pendingMessage_ = err;
    }
    stage_.clear();
    busy_ = false;
  });
}

void Converter::startSchematic(const std::string& path) {
  runJob([this, path](std::vector<std::string>& glbs, std::string& err) { return schematicToGlb(path, glbs, err); });
}

void Converter::startSchematicZone(const std::string& path, const BlockRect& zone) {
  runJob([this, path, zone](std::vector<std::string>& glbs, std::string& err) {
    setStage("Recortando la zona...");
    std::string input;
    if (!schematicZoneFile({mcschemoraPath(), offline_}, path, zone, input, [this](const std::string& l) { appendLog(l); },
                           err))
      return false;
    return schematicToGlb(input, glbs, err);
  });
}

void Converter::startWorld(const std::string& zip, const WorldSelection& s) {
  runJob([this, zip, s](std::vector<std::string>& glbs, std::string& err) { return worldToGlb(zip, s, glbs, err); });
}

void Converter::startGlb(const std::string& path) {
  runJob([path](std::vector<std::string>& glbs, std::string&) {
    glbs = {path};
    return true;
  });
}

bool Converter::canReload() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return !lastGlbs_.empty();
}

void Converter::startReload() {
  std::vector<std::string> glbs;
  {
    std::lock_guard<std::mutex> lk(mutex_);
    glbs = lastGlbs_;
  }
  if (glbs.empty()) return;
  runJob([glbs](std::vector<std::string>& out, std::string&) {
    out = glbs;
    return true;
  }, true);
}

void Converter::setTexturePack(const std::string& path, int maxRes) {
  std::lock_guard<std::mutex> lk(mutex_);
  packPath_ = path;
  packMaxRes_ = maxRes;
}

Converter::Result Converter::poll(SceneData& out, std::string& message, bool* reload) {
  std::lock_guard<std::mutex> lk(mutex_);
  Result r = pending_;
  if (r == Result::None) return r;
  message = pendingMessage_;
  if (reload) *reload = pendingReload_;
  if (r == Result::Ready && pendingScene_) out = std::move(*pendingScene_);
  pendingScene_.reset();
  pending_ = Result::None;
  return r;
}

}  // namespace mcrt
