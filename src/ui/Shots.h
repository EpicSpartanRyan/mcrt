#pragma once
// Tomas de cámara: posición y ángulo guardados (hasta kMaxShots por escena) con un override opcional
// de los ajustes. El override es JSON parcial con el mismo formato que los presets y solo lleva lo que
// difiere de la configuración global: un cambio en la global llega a todas las tomas que no lo pisan.
#include "ui/Settings.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace mcrt {

constexpr size_t kMaxShots = 100;

struct Shot {
  std::string name;
  glm::vec3   target{0.0f};
  float       yaw = 0.0f, pitch = 0.0f, distance = 10.0f;
  std::string overrideJson = "{}";
  // Derivado de overrideJson (no se guarda): ajustes que pisa, como "sun.timeOfDay"
  std::vector<std::string> overrideKeys;
};

// Lo que cambia de 'global' a 'edited', como JSON parcial ("{}" si nada)
std::string settingsOverrideJson(const RenderSettings& global, const RenderSettings& edited);
std::vector<std::string> overrideKeyList(const std::string& overrideJson);

std::string shotsToJsonText(const std::vector<Shot>& shots);  // array JSON (para incrustar en un preset)
bool shotsFromJsonText(std::vector<Shot>& shots, const std::string& text, std::string& error);
bool saveShots(const std::vector<Shot>& shots, const std::string& path, std::string& error);
bool loadShots(std::vector<Shot>& shots, const std::string& path, std::string& error);  // sin archivo: vacío y true

}  // namespace mcrt
