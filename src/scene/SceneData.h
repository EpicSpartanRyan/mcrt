#pragma once
// Escena aplanada lista para subir a la GPU: un solo buffer de vértices/índices en espacio
// mundo, material por triángulo, texturas RGBA8 y lista de triángulos emisivos (NEE).
#include "../../shaders/shared.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

struct TextureData {
  uint32_t             width = 0, height = 0;
  std::vector<uint8_t> rgba;
  bool                 srgb = true;   // false: datos lineales (normal/especular LabPBR)
  uint32_t             tileTexels = 16;  // texels de la casilla menor del atlas (cap de mips anti-bleeding)
};

// Casilla del atlas identificada (textura vanilla que la ocupa): para decir qué bloque hay en un punto
struct TileName {
  uint32_t    texture = 0;
  glm::vec4   rect{0.0f};  // u0, v0, u1, v1
  std::string name;        // "stone_bricks", "chest/normal"
};

struct SceneData {
  std::vector<gpu::Vertex>   vertices;
  std::vector<uint32_t>      indices;
  std::vector<uint32_t>      triMaterial;     // material (16 bits) | pdf de luz bf16 (ver shared.h)
  uint32_t                   opaqueTriCount = 0;  // los triángulos opacos van primero
  std::vector<gpu::Material> materials;
  std::vector<std::string>   materialNames;   // para la UI / depuración
  std::vector<TileName>      tileNames;       // casillas identificadas de cada atlas (vacío sin caché de mcschemora)
  std::vector<TextureData>   textures;
  std::vector<glm::vec4>     tileRects;       // rectángulos del atlas de las caras fusionadas (greedy meshing)
  std::vector<gpu::LightTri> lights;
  glm::vec3                  boundsMin{0.0f}, boundsMax{0.0f};
  std::string                sourcePath;
  size_t                     blockCount = 0;
  size_t                     emissiveBlockCount = 0;
  uint32_t                   texelsPerBlock = 16;  // texels por bloque del atlas (texture pack HD: hasta 256)
  std::string                packSummary;          // texture pack aplicado (o por qué no), para la UI
  std::string                packRequested;        // pack pedido al cargar ("" = vanilla) y su resolución máxima
  int                        packRequestedRes = 0;

  uint32_t triangleCount() const { return uint32_t(indices.size() / 3); }
};

}  // namespace mcrt
