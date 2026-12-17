#include "convert/Converter.h"

#include "convert/Process.h"
#include "scene/GltfLoader.h"

#include <json.hpp>

#include <chrono>
#include <filesystem>
#include <functional>

namespace fs = std::filesystem;

namespace mcrt {

Converter::Converter() = default;
Converter::~Converter() {
  if (worker_.joinable()) worker_.join();
}

void Converter::configure(const std::string& toolsDir, const std::string& python, bool offline) {
  toolsDir_ = toolsDir;
  python_ = python.empty() ? defaultPython() : python;
  offline_ = offline;
}

std::string Converter::cacheDir() {
  fs::path p = fs::temp_directory_path() / "mcrt_cache";
  std::error_code ec;
  fs::create_directories(p, ec);
  return pathToUtf8(p);
}

static std::string cachedGlbName(const std::string& input, const std::string& extra) {
  std::error_code ec;
  auto t = fs::last_write_time(u8path(input), ec);
  uint64_t h = 1469598103934665603ull;
  std::string key = pathToUtf8(fs::absolute(u8path(input), ec)) + "|" + extra + "|" +
                    std::to_string(ec ? 0 : t.time_since_epoch().count());
  for (char c : key) h = (h ^ uint8_t(c)) * 1099511628211ull;
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
  return pathToUtf8(u8path(Converter::cacheDir()) / (pathToUtf8(u8path(input).stem()) + "_" + buf + ".glb"));
}

std::string Converter::schematicCommand(const std::string& in, const std::string& out) const {
  std::string cmd = python_ + " \"" + pathToUtf8(u8path(toolsDir_) / "mcrt_convert.py") + "\" \"" + in + "\" \"" + out + "\"";
  if (offline_) cmd += " --offline";
  return cmd;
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

void Converter::runJob(std::function<bool(std::string&, std::string&)> produceGlb) {
  if (busy_) return;
  if (worker_.joinable()) worker_.join();
  busy_ = true;
  {
    std::lock_guard<std::mutex> lk(mutex_);
    log_.clear();
    pending_ = Result::None;
  }
  worker_ = std::thread([this, produceGlb]() {
    auto t0 = std::chrono::steady_clock::now();
    std::string glb, err;
    bool ok = produceGlb(glb, err);
    auto scene = std::make_unique<SceneData>();
    if (ok) {
      setStage("Cargando GLB...");
      ok = loadGlbScene(glb, *scene, err);
    }
    float secs = std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
    std::lock_guard<std::mutex> lk(mutex_);
    if (ok) {
      pending_ = Result::Ready;
      pendingScene_ = std::move(scene);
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
  runJob([this, path](std::string& glb, std::string& err) {
    glb = cachedGlbName(path, "schem");
    if (fs::exists(u8path(glb))) {
      appendLog("Usando GLB en caché: " + glb);
      return true;
    }
    setStage("Convirtiendo con mcschemora...");
    std::vector<std::string> args = {python_, pathToUtf8(u8path(toolsDir_) / "mcrt_convert.py"), path, glb};
    if (offline_) args.push_back("--offline");
    appendLog("$ " + schematicCommand(path, glb));
    std::string out;
    int code = runProcess(args, out, [this](const std::string& l) { appendLog(l); });
    if (code != 0 || !fs::exists(u8path(glb))) {
      err = "La conversión falló (código " + std::to_string(code) + "). Revisa el log de conversión.";
      return false;
    }
    return true;
  });
}

void Converter::startWorld(const std::string& zip, const WorldSelection& s) {
  runJob([this, zip, s](std::string& glb, std::string& err) {
    std::string extra = "world:" + std::to_string(s.centerX) + "," + std::to_string(s.centerZ) + "," +
                        std::to_string(s.radius) + "," + std::to_string(s.minY) + "," + std::to_string(s.maxY) + "," +
                        s.dimension;
    glb = cachedGlbName(zip, extra);
    if (fs::exists(u8path(glb))) {
      appendLog("Usando GLB en caché: " + glb);
      return true;
    }
    setStage("Leyendo regiones Anvil y convirtiendo...");
    std::vector<std::string> args = {python_, pathToUtf8(u8path(toolsDir_) / "mcrt_world.py"), "convert", zip, glb,
                                     "--center", std::to_string(s.centerX), std::to_string(s.centerZ),
                                     "--radius", std::to_string(s.radius), "--ymin", std::to_string(s.minY),
                                     "--ymax", std::to_string(s.maxY), "--dimension", s.dimension};
    if (offline_) args.push_back("--offline");
    std::string cmdline;
    for (auto& a : args) cmdline += (cmdline.empty() ? "" : " ") + a;
    appendLog("$ " + cmdline);
    std::string out;
    int code = runProcess(args, out, [this](const std::string& l) { appendLog(l); });
    if (code != 0 || !fs::exists(u8path(glb))) {
      err = "La conversión del mundo falló (código " + std::to_string(code) + "). Revisa el log.";
      return false;
    }
    return true;
  });
}

void Converter::startGlb(const std::string& path) {
  runJob([path](std::string& glb, std::string&) {
    glb = path;
    return true;
  });
}

Converter::Result Converter::poll(SceneData& out, std::string& message) {
  std::lock_guard<std::mutex> lk(mutex_);
  Result r = pending_;
  if (r == Result::None) return r;
  message = pendingMessage_;
  if (r == Result::Ready && pendingScene_) out = std::move(*pendingScene_);
  pendingScene_.reset();
  pending_ = Result::None;
  return r;
}

WorldInfo Converter::queryWorld(const std::string& zip) {
  WorldInfo info;
  std::string out;
  int code = runProcess({python_, pathToUtf8(u8path(toolsDir_) / "mcrt_world.py"), "info", zip}, out);
  auto pos = out.find('{');
  if (code != 0 || pos == std::string::npos) {
    info.error = out.empty() ? "mcrt_world.py info falló" : out;
    return info;
  }
  auto j = nlohmann::json::parse(out.substr(pos), nullptr, false);
  if (j.is_discarded()) {
    info.error = "Respuesta inválida de mcrt_world.py: " + out;
    return info;
  }
  info.ok = true;
  info.name = j.value("name", "");
  info.version = j.value("version", "");
  info.spawnX = j.value("spawnX", 0);
  info.spawnY = j.value("spawnY", 64);
  info.spawnZ = j.value("spawnZ", 0);
  info.regionCount = j.value("regionCount", 0);
  info.minRegionX = j.value("minRegionX", 0);
  info.maxRegionX = j.value("maxRegionX", 0);
  info.minRegionZ = j.value("minRegionZ", 0);
  info.maxRegionZ = j.value("maxRegionZ", 0);
  return info;
}

}  // namespace mcrt
