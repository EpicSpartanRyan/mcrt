#pragma once
// Reglas de material por bloque de Minecraft (a partir del nombre de nodo que escribe mcschemora,
// p.ej. "minecraft:lantern[hanging=false,waterlogged=false]").
#include <glm/glm.hpp>

#include <string>
#include <string_view>

namespace mcrt {

struct BlockInfo {
  std::string id;           // sin "minecraft:" ni estado: "lantern"
  std::string state;        // "hanging=false,waterlogged=false"
  uint32_t    emitMode = 0; // EMIT_*
  float       emitStrength = 0.0f;
  bool        water = false;
  bool        hasDefaultTint = false;  // si el GLB trae tint_index pero no color
  glm::vec3   defaultTint{1.0f};       // lineal
};

BlockInfo classifyBlock(std::string_view nodeName);
glm::vec3 srgbHexToLinear(uint32_t rgb);

}  // namespace mcrt
