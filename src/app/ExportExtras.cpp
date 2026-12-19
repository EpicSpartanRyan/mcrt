#include "app/ExportExtras.h"

#include <json.hpp>  // nlohmann/json (incluido con tinygltf)

namespace mcrt {

using json = nlohmann::json;

std::string exportMetadataText(const RenderSettings& s, const Camera& cam, const std::string& source,
                               const std::string& zone, const std::string& shot) {
  json j = {{"mcrt", MCRT_VERSION}, {"format", 1}, {"source", source}, {"zone", zone}, {"shot", shot},
            {"camera", {{"target", {cam.target.x, cam.target.y, cam.target.z}}, {"yaw", cam.yaw},
                        {"pitch", cam.pitch}, {"distance", cam.distance}}},
            {"settings", json::parse(settingsToJsonText(s))}};
  return j.dump();
}

bool parseExportMetadata(const std::string& text, ExportMeta& out, std::string& error) {
  json j = json::parse(text, nullptr, false);
  if (!j.is_object() || !j.contains("settings")) {
    error = "los ajustes del PNG no son JSON válido de mcrt";
    return false;
  }
  try {
    out.version = j.value("mcrt", "");
    out.source = j.value("source", "");
    out.zone = j.value("zone", "");
    out.shot = j.value("shot", "");
    out.settingsJson = j["settings"].dump();
    if (j.contains("camera") && j["camera"].is_object()) {
      const json& c = j["camera"];
      if (c.contains("target") && c["target"].is_array() && c["target"].size() == 3)
        out.target = {c["target"][0].get<float>(), c["target"][1].get<float>(), c["target"][2].get<float>()};
      out.yaw = c.value("yaw", 0.0f);
      out.pitch = c.value("pitch", 0.0f);
      out.distance = c.value("distance", 10.0f);
      out.hasCamera = true;
    }
  } catch (const std::exception& e) {
    error = std::string("ajustes del PNG con tipos inválidos: ") + e.what();
    return false;
  }
  return true;
}

}  // namespace mcrt
