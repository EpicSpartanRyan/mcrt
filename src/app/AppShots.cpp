// Tomas de cámara (botón de la cámara arriba a la izquierda): hasta 100 por escena, cada una con su
// posición y ángulo y un override opcional de los ajustes sobre la configuración global.
#include "app/App.h"
#include "app/AppPaths.h"
#include "app/UiSounds.h"
#include "convert/Process.h"

#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>

namespace mcrt {

namespace fs = std::filesystem;

// Ajustes del usuario: con el modo rápido activo, los campos que él baja valen lo que había antes
// (salvo los que se tocaron a mano mientras estaba activo, igual que al apagarlo)
RenderSettings App::userSettings() const {
  RenderSettings u = settings_;
  if (!fast_.on) return u;
  if (u.renderScale == std::min(fast_.renderScale, 0.5f)) u.renderScale = fast_.renderScale;
  if (u.samplesPerFrame == std::min(fast_.samplesPerFrame, 1)) u.samplesPerFrame = fast_.samplesPerFrame;
  if (u.maxBounces == std::min(fast_.maxBounces, 2)) u.maxBounces = fast_.maxBounces;
  if (u.restirCandidates == std::min(fast_.restirCandidates, 4)) u.restirCandidates = fast_.restirCandidates;
  if (u.restirSpatial == std::min(fast_.restirSpatial, 1)) u.restirSpatial = fast_.restirSpatial;
  if (u.dlssRR) u.dlssRR = fast_.dlssRR;
  return u;
}

void App::applyUserSettings(const RenderSettings& u) {
  settings_ = u;
  if (fast_.on) {  // el modo rápido vuelve a aplicarse encima (y guarda estos valores para cuando se apague)
    fast_.on = false;
    setFastMode(true);
  }
  needReset_ = true;
}

void App::activateShot(int i) {
  if (i == activeShot_) return;
  if (i < 0) {  // vista libre: la configuración global (la cámara se queda donde está)
    applyUserSettings(globalSettings_);
    activeShot_ = -1;
    return;
  }
  if (activeShot_ < 0) globalSettings_ = userSettings();
  const Shot& s = shots_[size_t(i)];
  RenderSettings eff = globalSettings_;
  std::string err;
  if (!applySettingsJsonText(eff, s.overrideJson, err)) stats_.message = "Toma \"" + s.name + "\": " + err;
  applyUserSettings(eff);
  activeShot_ = i;
  Camera to = camera_;
  to.target = s.target;
  to.yaw = s.yaw;
  to.pitch = s.pitch;
  to.distance = s.distance;
  startCameraAnim(to);
}

void App::addShot() {
  if (shots_.size() >= kMaxShots) {
    stats_.message = "Ya hay " + std::to_string(kMaxShots) + " tomas: borra alguna para guardar otra";
    return;
  }
  Shot s;
  int n = int(shots_.size()) + 1;  // primer "Toma N" libre
  auto taken = [&](const std::string& name) {
    return std::any_of(shots_.begin(), shots_.end(), [&](const Shot& o) { return o.name == name; });
  };
  while (taken("Toma " + std::to_string(n))) ++n;
  s.name = "Toma " + std::to_string(n);
  s.target = camera_.target;
  s.yaw = camera_.yaw;
  s.pitch = camera_.pitch;
  s.distance = camera_.distance;
  if (activeShot_ >= 0) {  // copia el aspecto de la toma activa
    s.overrideJson = shots_[size_t(activeShot_)].overrideJson;
    s.overrideKeys = shots_[size_t(activeShot_)].overrideKeys;
  } else {
    globalSettings_ = userSettings();
  }
  shots_.push_back(std::move(s));
  activeShot_ = int(shots_.size()) - 1;  // lo que se cambie ahora va a su override
  shotsDirty_ = true;
  if (uiSounds_) playUiSound(UiSound::Shutter);
}

void App::deleteShot(int i) {
  if (i == activeShot_) activateShot(-1);
  shots_.erase(shots_.begin() + i);
  if (activeShot_ > i) --activeShot_;
  shotsDirty_ = true;
}

// Cada frame: con una toma activa, lo que difiere de la global es su override (se guarda al momento)
void App::updateShots() {
  // El texture pack es global (cambiarlo recarga la escena): nunca entra en el override de una toma
  globalSettings_.texturePack = settings_.texturePack;
  globalSettings_.packMaxRes = settings_.packMaxRes;
  if (activeShot_ >= 0 && activeShot_ < int(shots_.size())) {
    Shot& s = shots_[size_t(activeShot_)];
    std::string ov = settingsOverrideJson(globalSettings_, userSettings());
    if (ov != s.overrideJson) {
      s.overrideJson = std::move(ov);
      s.overrideKeys = overrideKeyList(s.overrideJson);
      shotsDirty_ = true;
    }
  }
  if (shotsDirty_ && glfwGetTime() - shotsSavedAt_ > 1.0) saveShotsNow();
}

void App::saveShotsNow() {
  shotsSavedAt_ = glfwGetTime();
  if (!shotsDirty_ || shotsPath_.empty()) return;
  std::string err;
  if (!saveShots(shots_, shotsPath_, err)) stats_.message = "ERROR: " + err;
  shotsDirty_ = false;
}

void App::setShotsSource(const std::string& input, const std::string& zone) {
  // Misma clave abra como abra el archivo: ruta absoluta normalizada (y en Windows sin mayúsculas)
  std::error_code ec;
  fs::path abs = fs::weakly_canonical(fs::absolute(u8path(input), ec), ec);
  if (ec) abs = u8path(input);
  std::string key = pathToUtf8(abs.lexically_normal().make_preferred());
#ifdef _WIN32
  for (char& c : key) c = char(std::tolower(static_cast<unsigned char>(c)));
#endif
  shotsKey_ = key + (zone.empty() ? "" : "|" + zone);
  sourceInput_ = input;
  sourceZone_ = zone;
  shotsStem_ = pathToUtf8(u8path(input).stem());
}

// Archivo de tomas de una escena: %APPDATA%/mcrt/shots/<nombre>_<hash de ruta y zona>.json
std::string App::shotsFileFor(const std::string& key, const std::string& stem) const {
#ifdef _WIN32
  const char* base = std::getenv("APPDATA");
#else
  const char* base = std::getenv("HOME");
#endif
  fs::path dir = base ? u8path(base) / "mcrt" / "shots" : fs::temp_directory_path() / "mcrt_shots";
  char h[17];
  uint64_t hv = 1469598103934665603ull;  // FNV-1a: el mismo nombre en cualquier compilación
  for (char c : key) hv = (hv ^ uint8_t(c)) * 1099511628211ull;
  std::snprintf(h, sizeof(h), "%08llx", (unsigned long long)(hv & 0xFFFFFFFFull));
  return pathToUtf8(dir / (stem + "_" + h + ".json"));
}

void App::shotsLeaveScene() {
  activateShot(-1);
  saveShotsNow();
  shots_.clear();
  shotsPath_.clear();
}

void App::shotsEnterScene(const std::string& sourcePath) {
  // Sin conversión registrada (no debería pasar): la ruta de la escena
  if (shotsKey_.empty()) setShotsSource(sourcePath, "");
  shotsPath_ = shotsFileFor(shotsKey_, shotsStem_);
  std::string err;
  if (!loadShots(shots_, shotsPath_, err)) stats_.message = "ERROR: " + err;
  std::printf("[tomas] %zu en %s\n", shots_.size(), shotsPath_.c_str());
  activeShot_ = -1;
  shotsDirty_ = false;
}

namespace {
// Nombre de la toma apto para un archivo (UTF-8 se deja; espacios y símbolos de ruta pasan a _)
std::string fileSafe(const std::string& name) {
  std::string out;
  for (unsigned char c : name) {
    const bool ok = std::isalnum(c) || c == '-' || c == '_' || c >= 0x80;
    out += ok ? char(c) : '_';
  }
  return out.empty() ? "toma" : out;
}
}  // namespace

void App::startShotExportBatch(const std::string& path, uint32_t w, uint32_t h, uint32_t samples) {
  ShotExportBatch b;
  b.active = true;
  std::string base = path;
  if (base.size() > 4 && lowerExt(base) == ".png") base.resize(base.size() - 4);
  b.base = base;
  b.prevShot = activeShot_;
  b.prevCamera = camera_;
  b.w = w;
  b.h = h;
  b.samples = samples;
  shotBatch_ = std::move(b);
  continueShotExportBatch();
}

// Siguiente toma de la cola (al empezar y cada vez que termina un PNG)
void App::continueShotExportBatch() {
  ShotExportBatch& b = shotBatch_;
  while (b.next < shots_.size()) {
    const size_t i = b.next++;
    activateShot(int(i));
    camAnim_.active = false;  // la cámara exacta de la toma, sin transición
    camera_.target = shots_[i].target;
    camera_.yaw = shots_[i].yaw;
    camera_.pitch = shots_[i].pitch;
    camera_.distance = shots_[i].distance;
    char num[8];
    std::snprintf(num, sizeof(num), "_%02zu_", i + 1);
    const std::string file = b.base + num + fileSafe(shots_[i].name) + ".png";
    if (startExport(file, b.w, b.h, b.samples)) return;
    b.failed.push_back(shots_[i].name);  // no cupo, etc.: el mensaje de startExport dice por qué
  }
  // Fin: la toma y la cámara de antes
  const size_t total = shots_.size(), ok = total - b.failed.size();
  activateShot(b.prevShot);
  camAnim_.active = false;
  camera_ = b.prevCamera;
  std::string msg = std::to_string(ok) + " de " + std::to_string(total) + " tomas exportadas: " + b.base + "_NN_<toma>.png";
  if (!b.failed.empty()) {
    msg += ". Fallaron:";
    for (const std::string& n : b.failed) msg += " " + n;
  }
  stats_.message = msg;
  std::printf("[tomas] %s\n", msg.c_str());
  b = ShotExportBatch{};
}

void App::drawShotsPanel() {
  if (!showShots_) return;
  ImGui::SetNextWindowPos(ImVec2(8, 52), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(430, 520), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Tomas de cámara", &showShots_, ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::End();
    return;
  }
  if (!tracer_.hasScene()) {
    ImGui::TextWrapped("Abre una escena para guardar tomas.");
    ImGui::End();
    return;
  }
  ImGui::BeginDisabled(export_.active);  // exportando: la toma y la cámara son las de la exportación
  ImGui::BeginDisabled(shots_.size() >= kMaxShots);
  if (ImGui::Button("Guardar toma")) addShot();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::TextDisabled("%zu / %zu", shots_.size(), kMaxShots);
  ImGui::TextWrapped(activeShot_ < 0
                         ? "Vista libre: lo que cambies en el panel es la configuración global (todas las tomas la usan)."
                         : "Con una toma activa, lo que cambies en el panel queda como su override; el resto sigue "
                           "a la configuración global.");
  ImGui::Separator();

  if (ImGui::Selectable("Vista libre (configuración global)", activeShot_ < 0)) activateShot(-1);
  int toDelete = -1;
  if (ImGui::BeginChild("##shots", ImVec2(-1, activeShot_ >= 0 ? -150.0f : -1.0f), ImGuiChildFlags_Borders)) {
    for (int i = 0; i < int(shots_.size()); ++i) {
      Shot& s = shots_[size_t(i)];
      ImGui::PushID(i);
      const float w = ImGui::GetContentRegionAvail().x;
      char label[160];
      std::snprintf(label, sizeof(label), "%2d. %s", i + 1, s.name.c_str());
      if (ImGui::Selectable(label, activeShot_ == i, 0, ImVec2(w - 190.0f, 0))) activateShot(i);
      ImGui::SameLine(w - 185.0f);
      if (s.overrideKeys.empty()) ImGui::TextDisabled("global");
      else ImGui::TextDisabled("%zu ajuste%s", s.overrideKeys.size(), s.overrideKeys.size() == 1 ? "" : "s");
      ImGui::SameLine(w - 95.0f);
      if (ImGui::SmallButton("Cámara")) {
        s.target = camera_.target;
        s.yaw = camera_.yaw;
        s.pitch = camera_.pitch;
        s.distance = camera_.distance;
        shotsDirty_ = true;
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Guardar en esta toma la posición y el ángulo actuales");
      ImGui::SameLine();
      if (ImGui::SmallButton("X")) toDelete = i;
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Borrar la toma");
      ImGui::PopID();
    }
  }
  ImGui::EndChild();
  if (toDelete >= 0) deleteShot(toDelete);

  if (activeShot_ >= 0 && activeShot_ < int(shots_.size())) {
    Shot& s = shots_[size_t(activeShot_)];
    char name[128];
    std::snprintf(name, sizeof(name), "%s", s.name.c_str());
    if (ImGui::InputText("Nombre", name, sizeof(name))) {
      s.name = name;
      shotsDirty_ = true;
    }
    if (s.overrideKeys.empty()) {
      ImGui::TextDisabled("Sin override: usa la configuración global.");
    } else {
      std::string list;
      for (size_t k = 0; k < s.overrideKeys.size(); ++k) list += (k ? ", " : "") + s.overrideKeys[k];
      ImGui::TextWrapped("Override (%zu): %s", s.overrideKeys.size(), list.c_str());
      if (ImGui::Button("Quitar override")) applyUserSettings(globalSettings_);  // el siguiente frame lo deja vacío
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("La toma vuelve a la configuración global");
    }
  }
  ImGui::EndDisabled();
  ImGui::End();
}

}  // namespace mcrt
