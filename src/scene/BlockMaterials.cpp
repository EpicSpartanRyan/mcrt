#include "scene/BlockMaterials.h"

#include "../../shaders/shared.h"

#include <cmath>
#include <unordered_map>

namespace mcrt {

glm::vec3 srgbHexToLinear(uint32_t rgb) {
  auto lin = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
  return {lin(((rgb >> 16) & 0xFF) / 255.0f), lin(((rgb >> 8) & 0xFF) / 255.0f), lin((rgb & 0xFF) / 255.0f)};
}

namespace {
struct Emitter { uint32_t mode; float strength; const char* requiresState; };

// Radiancia relativa al color de la textura. EMIT_MASKED: solo emiten los texels claros.
const std::unordered_map<std::string, Emitter>& emitters() {
  static const std::unordered_map<std::string, Emitter> table = {
      {"glowstone", {EMIT_FULL, 6.0f, nullptr}},
      {"sea_lantern", {EMIT_FULL, 5.0f, nullptr}},
      {"lava", {EMIT_FULL, 6.0f, nullptr}},
      {"shroomlight", {EMIT_FULL, 4.5f, nullptr}},
      {"ochre_froglight", {EMIT_FULL, 5.0f, nullptr}},
      {"verdant_froglight", {EMIT_FULL, 5.0f, nullptr}},
      {"pearlescent_froglight", {EMIT_FULL, 5.0f, nullptr}},
      {"redstone_lamp", {EMIT_FULL, 5.0f, "lit=true"}},
      {"beacon", {EMIT_MASKED, 6.0f, nullptr}},
      {"nether_portal", {EMIT_FULL, 2.5f, nullptr}},
      {"end_portal", {EMIT_FULL, 1.5f, nullptr}},
      {"magma_block", {EMIT_MASKED, 3.0f, nullptr}},
      {"lantern", {EMIT_MASKED, 9.0f, nullptr}},
      {"soul_lantern", {EMIT_MASKED, 7.0f, nullptr}},
      {"torch", {EMIT_MASKED, 9.0f, nullptr}},
      {"wall_torch", {EMIT_MASKED, 9.0f, nullptr}},
      {"soul_torch", {EMIT_MASKED, 7.0f, nullptr}},
      {"soul_wall_torch", {EMIT_MASKED, 7.0f, nullptr}},
      {"redstone_torch", {EMIT_MASKED, 3.0f, "lit=true"}},
      {"redstone_wall_torch", {EMIT_MASKED, 3.0f, "lit=true"}},
      {"jack_o_lantern", {EMIT_MASKED, 7.0f, nullptr}},
      {"campfire", {EMIT_MASKED, 8.0f, "lit=true"}},
      {"soul_campfire", {EMIT_MASKED, 6.0f, "lit=true"}},
      {"fire", {EMIT_MASKED, 7.0f, nullptr}},
      {"soul_fire", {EMIT_MASKED, 6.0f, nullptr}},
      {"end_rod", {EMIT_MASKED, 6.0f, nullptr}},
      {"sea_pickle", {EMIT_MASKED, 3.0f, "waterlogged=true"}},
      {"glow_lichen", {EMIT_MASKED, 2.0f, nullptr}},
      {"crying_obsidian", {EMIT_MASKED, 2.0f, nullptr}},
      {"respawn_anchor", {EMIT_MASKED, 3.0f, nullptr}},
      {"amethyst_cluster", {EMIT_MASKED, 1.0f, nullptr}},
      {"furnace", {EMIT_MASKED, 3.0f, "lit=true"}},
      {"blast_furnace", {EMIT_MASKED, 3.0f, "lit=true"}},
      {"smoker", {EMIT_MASKED, 3.0f, "lit=true"}},
      {"candle", {EMIT_MASKED, 4.0f, "lit=true"}},
      {"cave_vines", {EMIT_MASKED, 3.0f, "berries=true"}},
      {"cave_vines_plant", {EMIT_MASKED, 3.0f, "berries=true"}},
      {"conduit", {EMIT_MASKED, 4.0f, nullptr}},
      {"enchanting_table", {EMIT_NONE, 0.0f, nullptr}},
  };
  return table;
}

bool endsWith(std::string_view s, std::string_view suffix) {
  return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}
}  // namespace

BlockInfo classifyBlock(std::string_view nodeName) {
  BlockInfo b;
  std::string_view n = nodeName;
  if (auto c = n.find(':'); c != std::string_view::npos && n.find('[') > c) n = n.substr(c + 1);
  if (auto br = n.find('['); br != std::string_view::npos) {
    b.state = std::string(n.substr(br + 1, n.size() - br - 2));
    n = n.substr(0, br);
  }
  b.id = std::string(n);

  auto& table = emitters();
  std::string key = b.id;
  if (endsWith(key, "_candle") || key == "candle") key = "candle";  // velas de colores
  if (auto it = table.find(key); it != table.end()) {
    bool ok = !it->second.requiresState || b.state.find(it->second.requiresState) != std::string::npos;
    if (ok) {
      b.emitMode = it->second.mode;
      b.emitStrength = it->second.strength;
    }
  }
  b.water = (b.id == "water" || b.id == "bubble_column");

  // Tintes por defecto (bioma "plains") cuando el GLB conserva tint_index sin color evaluado.
  static const glm::vec3 grass = srgbHexToLinear(0x91BD59);
  static const glm::vec3 foliage = srgbHexToLinear(0x77AB2F);
  b.hasDefaultTint = true;
  if (b.id == "spruce_leaves") b.defaultTint = srgbHexToLinear(0x619961);
  else if (b.id == "birch_leaves") b.defaultTint = srgbHexToLinear(0x80A755);
  else if (b.id == "lily_pad") b.defaultTint = srgbHexToLinear(0x208030);
  else if (b.water) b.defaultTint = srgbHexToLinear(0x3F76E4);
  else if (b.id == "redstone_wire") b.defaultTint = srgbHexToLinear(0xB00000);
  else if (endsWith(b.id, "_leaves") || b.id == "vine") b.defaultTint = foliage;
  else if (endsWith(b.id, "_stem")) b.defaultTint = srgbHexToLinear(0xE0C71C);
  else b.defaultTint = grass;  // short_grass, tall_grass, fern, sugar_cane, grass_block...
  return b;
}

}  // namespace mcrt
