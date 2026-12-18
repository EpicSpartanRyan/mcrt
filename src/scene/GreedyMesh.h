#pragma once
// Greedy meshing de las caras de bloque: une cuadrados 1x1 vecinos del mismo plano que tienen el
// mismo material, la misma textura (rectángulo del atlas) y la misma orientación de UV en
// rectángulos más grandes. La textura se repite por bloque en el shader: los vértices de un
// rectángulo fusionado guardan coordenadas enteras "en bloques" y el triángulo apunta a su
// rectángulo del atlas (ver surfaceUV en pathtrace.glsl).
#include "scene/SceneData.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

struct MeshTri {
  uint32_t a, b, c;
  uint32_t material;
  uint32_t tile = 0;   // 0 = UV normales; si no, índice+1 en tileRects (cara fusionada)
  uint32_t randomRotation = 0;  // el bloque tiene variantes de rotación aleatoria en Minecraft
  uint32_t leaves = 0;          // cara de un bloque de hojas (ver cullInteriorFaces)
};

// Bloques cuyas variantes de modelo en Minecraft son rotaciones/espejos al azar (blockstates)
bool hasRandomRotation(const std::string& blockId);

struct GreedyStats {
  size_t trianglesIn = 0, trianglesOut = 0, facesMerged = 0, rectangles = 0;
};

// Fusiona en 'tris' (in situ). Añade vértices nuevos a 'verts' (los que quedan sin usar se
// eliminan después con compactVertices). Las caras emisivas no se tocan (NEE por triángulo).
GreedyStats greedyMerge(std::vector<MeshTri>& tris, std::vector<gpu::Vertex>& verts,
                        const std::vector<gpu::Material>& materials, std::vector<glm::vec4>& tileRects,
                        uint32_t maxSize = 64);

// Quita las caras 1x1 que dos bloques marcados con 'leaves' comparten (la +X de uno y la -X del vecino en
// el mismo plano...): nunca se ven desde fuera de la copa del árbol. Devuelve cuántas caras quitó.
size_t cullInteriorFaces(std::vector<MeshTri>& tris, const std::vector<gpu::Vertex>& verts);

// Elimina los vértices que ningún triángulo usa y renumera los índices.
void compactVertices(std::vector<std::vector<MeshTri>*> lists, std::vector<gpu::Vertex>& verts);

}  // namespace mcrt
