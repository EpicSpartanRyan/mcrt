#pragma once
// Lo que acompaña a un PNG exportado: los ajustes de mcrt dentro del PNG (para restaurar el render al
// soltarlo en la ventana) y el PSD de 32 bits con los pases de luz. Sin Vulkan.
#include "scene/Camera.h"
#include "ui/Settings.h"

#include <string>

namespace mcrt {

// JSON del chunk "mcrt": versión, escena de origen y zona, toma, cámara y todos los ajustes
std::string exportMetadataText(const RenderSettings& s, const Camera& cam, const std::string& source,
                               const std::string& zone, const std::string& shot);

struct ExportMeta {
  std::string source, zone, shot, version;
  bool        hasCamera = false;
  glm::vec3   target{0.0f};
  float       yaw = 0.0f, pitch = 0.0f, distance = 10.0f;
  std::string settingsJson;  // mismo formato que los presets
};
bool parseExportMetadata(const std::string& text, ExportMeta& out, std::string& error);

}  // namespace mcrt
