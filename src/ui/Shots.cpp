#include "ui/Shots.h"

#include <json.hpp>  // nlohmann/json (incluido con tinygltf)

#include <filesystem>
#include <fstream>

namespace mcrt {

using nlohmann::json;

namespace {
// Hojas de 'b' que difieren de 'a' (los objetos se recorren; arrays y valores se comparan enteros)
json diffJson(const json& a, const json& b) {
  json out = json::object();
  for (auto it = b.begin(); it != b.end(); ++it) {
    if (it.key() == "version") continue;
    auto ia = a.find(it.key());
    if (it->is_object() && ia != a.end() && ia->is_object()) {
      json sub = diffJson(*ia, *it);
      if (!sub.empty()) out[it.key()] = std::move(sub);
    } else if (ia == a.end() || *ia != *it) {
      out[it.key()] = *it;
    }
  }
  return out;
}
void collectKeys(const json& j, const std::string& prefix, std::vector<std::string>& out) {
  for (auto it = j.begin(); it != j.end(); ++it) {
    const std::string k = prefix.empty() ? it.key() : prefix + "." + it.key();
    if (it->is_object()) collectKeys(*it, k, out);
    else out.push_back(k);
  }
}
std::filesystem::path fsPath(const std::string& p) { return std::filesystem::path(std::u8string(p.begin(), p.end())); }
}  // namespace

std::string settingsOverrideJson(const RenderSettings& global, const RenderSettings& edited) {
  return diffJson(json::parse(settingsToJsonText(global)), json::parse(settingsToJsonText(edited))).dump();
}

std::vector<std::string> overrideKeyList(const std::string& overrideJson) {
  std::vector<std::string> keys;
  json j = json::parse(overrideJson, nullptr, false);
  if (j.is_object()) collectKeys(j, "", keys);
  return keys;
}

std::string shotsToJsonText(const std::vector<Shot>& shots) {
  json arr = json::array();
  for (const Shot& s : shots) {
    json o;
    o["name"] = s.name;
    o["target"] = {s.target.x, s.target.y, s.target.z};
    o["yaw"] = s.yaw;
    o["pitch"] = s.pitch;
    o["distance"] = s.distance;
    o["override"] = json::parse(s.overrideJson, nullptr, false);
    if (o["override"].is_discarded()) o["override"] = json::object();
    arr.push_back(std::move(o));
  }
  return arr.dump();
}

bool shotsFromJsonText(std::vector<Shot>& shots, const std::string& text, std::string& error) {
  json arr = json::parse(text, nullptr, false);
  if (!arr.is_array()) { error = "Tomas: JSON inválido"; return false; }
  shots.clear();
  for (const json& o : arr) {
    if (shots.size() >= kMaxShots) break;
    if (!o.is_object()) continue;
    Shot s;
    s.name = o.value("name", std::string("Toma"));
    if (o.contains("target") && o["target"].is_array() && o["target"].size() == 3)
      s.target = glm::vec3(o["target"][0].get<float>(), o["target"][1].get<float>(), o["target"][2].get<float>());
    s.yaw = o.value("yaw", 0.0f);
    s.pitch = o.value("pitch", 0.0f);
    s.distance = o.value("distance", 10.0f);
    s.overrideJson = o.contains("override") && o["override"].is_object() ? o["override"].dump() : "{}";
    s.overrideKeys = overrideKeyList(s.overrideJson);
    shots.push_back(std::move(s));
  }
  return true;
}

bool saveShots(const std::vector<Shot>& shots, const std::string& path, std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(fsPath(path).parent_path(), ec);
  std::ofstream f(fsPath(path));
  if (!f) { error = "No se puede escribir " + path; return false; }
  f << json{{"version", 1}, {"shots", json::parse(shotsToJsonText(shots))}}.dump(2);
  return bool(f);
}

bool loadShots(std::vector<Shot>& shots, const std::string& path, std::string& error) {
  shots.clear();
  std::ifstream f(fsPath(path));
  if (!f) return true;  // escena sin tomas guardadas
  json j = json::parse(f, nullptr, false);
  if (j.is_discarded() || !j.contains("shots") || !j["shots"].is_array()) {
    error = "Tomas: archivo inválido (" + path + ")";
    return false;
  }
  return shotsFromJsonText(shots, j["shots"].dump(), error);
}

}  // namespace mcrt
