// Ajustes dentro del PNG exportado: al soltar ese PNG en la ventana se vuelve a ese render
#include "app/App.h"
#include "app/AppPaths.h"
#include "app/ExportExtras.h"
#include "app/PngMeta.h"
#include "convert/Process.h"

#include <cstdio>
#include <filesystem>
#include <sstream>

namespace fs = std::filesystem;

namespace mcrt {

std::string App::exportMetadata() const {
  if (!settings_.exportMetadata) return {};
  const std::string shot = activeShot_ >= 0 && activeShot_ < int(shots_.size()) ? shots_[size_t(activeShot_)].name : "";
  return exportMetadataText(userSettings(), camera_, sourceInput_, sourceZone_, shot);
}

bool App::applyPngMeta(const std::string& text, std::string& message) {
  ExportMeta m;
  std::string err;
  if (!parseExportMetadata(text, m, err)) {
    message = "ERROR: " + err;
    return false;
  }
  RenderSettings s = settings_;
  if (!applySettingsJsonText(s, m.settingsJson, err)) {
    message = "ERROR: ajustes del PNG: " + err;
    return false;
  }
  applyUserSettings(s);  // con una toma activa quedan como su override (el modo rápido se respeta)
  if (m.hasCamera) {
    camAnim_.active = false;
    camera_.target = m.target;
    camera_.yaw = m.yaw;
    camera_.pitch = m.pitch;
    camera_.distance = m.distance;
  }
  needReset_ = true;
  message = "Ajustes y cámara del PNG aplicados" + (m.shot.empty() ? std::string() : " (toma \"" + m.shot + "\")");
  return true;
}

void App::openPngSettings(const std::string& path) {
  const std::string name = pathToUtf8(u8path(path).filename());
  if (converter_.busy() || export_.active) {
    stats_.message = "Espera a que termine la conversión o la exportación para abrir " + name;
    return;
  }
  std::string text, err;
  if (!pngReadText(path, "mcrt", text, err)) {
    stats_.message = "Este PNG no tiene ajustes de mcrt (" + err + "): " + name;
    return;
  }
  ExportMeta m;
  if (!parseExportMetadata(text, m, err)) {
    stats_.message = "ERROR: " + err;
    return;
  }
  std::error_code ec;
  const bool exists = !m.source.empty() && fs::is_regular_file(u8path(m.source), ec);
  const std::string prevKey = shotsKey_, prevStem = shotsStem_, prevIn = sourceInput_, prevZone = sourceZone_;
  if (exists) setShotsSource(m.source, m.zone);
  const bool same = !exists || (tracer_.hasScene() && shotsKey_ == prevKey);
  if (same) {
    shotsKey_ = prevKey;
    shotsStem_ = prevStem;
    sourceInput_ = prevIn;
    sourceZone_ = prevZone;
    std::string msg;
    applyPngMeta(text, msg);
    stats_.message = msg + (exists || m.source.empty() ? "" : ". No se encontró su escena (" + m.source +
                                                                   "): se aplicaron a la escena abierta");
    return;
  }
  // Otra escena: abrirla con su zona y aplicar al terminar
  converter_.configure(executableDir(), settings_.offlineConversion);
  const std::string ext = lowerExt(m.source);
  std::istringstream z(m.zone);
  std::string kind;
  z >> kind;
  if (kind == "world") {
    WorldSelection sel;
    z >> sel.dimension >> sel.x0 >> sel.z0 >> sel.x1 >> sel.z1 >> sel.minY >> sel.maxY;
    converter_.startWorld(m.source, sel);
  } else if (kind == "zone") {
    BlockRect r;
    z >> r.x0 >> r.z0 >> r.x1 >> r.z1;
    converter_.startSchematicZone(m.source, r);
  } else if (ext == ".glb" || ext == ".gltf") {
    converter_.startGlb(m.source);
  } else if (ext == ".zip") {
    WorldSelection sel;  // PNG de un mundo sin zona guardada: la zona por defecto
    converter_.startWorld(m.source, sel);
  } else {
    converter_.startSchematic(m.source);
  }
  pendingPngMeta_ = text;
  stats_.message = "Abriendo la escena del PNG (" + pathToUtf8(u8path(m.source).filename()) + ")...";
}

}  // namespace mcrt
