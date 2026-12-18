#pragma once
// Estructuras de aceleración: un BLAS por bloque de triángulos (opacos o con alpha test) y un TLAS
// con una instancia por BLAS. Por bloques porque así la memoria temporal de construcción es la de
// un bloque y cada BLAS se compacta al terminar: un mapa de decenas de millones de triángulos cabe
// en una GPU de 12 GB.
#include "renderer/Resources.h"
#include "scene/SceneData.h"

#include <cstdint>
#include <vector>

namespace mcrt {

struct AccelStructure {
  VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
  Buffer                     buffer;
  VkDeviceAddress            address = 0;
};

struct SceneAccel {
  std::vector<AccelStructure> blas;
  AccelStructure tlas;
  Buffer         instances;
  Buffer         instanceBase;   // uint por instancia: primer triángulo global de su BLAS
  uint64_t       blasBytes = 0;  // tamaño final (compactado) de todos los BLAS
  uint64_t       buildPeakBytes = 0;  // BLAS sin compactar más grande + memoria temporal (transitorio)
  uint64_t       buildInputBytes = 0; // copia temporal de posiciones e índices del bloque más grande (RAM)

  static constexpr uint32_t kTrisPerBlas = 2u << 20;

  // Tamaño aproximado que ocupará (BLAS compactados + memoria temporal de construcción)
  static uint64_t estimateBytes(uint32_t triCount, uint32_t vertexCount);

  // opaqueTris: triángulos [0, opaqueTris) opacos; [opaqueTris, triCount) con any-hit (alpha).
  // Cada bloque se construye desde una copia temporal (RAM del sistema) de sus posiciones tal como las
  // decodifica el shader (PackedVertex a 'positionScale' = 2^k unidades por bloque) y de sus índices.
  // Lanza VkError si falla una reserva (dentro de un VkThrowScope).
  void build(const VulkanContext& ctx, const std::vector<gpu::Vertex>& vertices, const std::vector<uint32_t>& indices,
             float positionScale, uint32_t triCount, uint32_t opaqueTris);
  void destroy(const VulkanContext& ctx);
};

}  // namespace mcrt
