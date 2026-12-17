#pragma once
// Estructuras de aceleración: un BLAS por bloque de triángulos (opacos o con alpha test) y un TLAS
// con una instancia por BLAS. Por bloques porque así la memoria temporal de construcción es la de
// un bloque y cada BLAS se compacta al terminar: un mapa de decenas de millones de triángulos cabe
// en una GPU de 12 GB.
#include "renderer/Resources.h"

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

  static constexpr uint32_t kTrisPerBlas = 2u << 20;

  // Tamaño aproximado que ocupará (BLAS compactados + memoria temporal de construcción)
  static uint64_t estimateBytes(uint32_t triCount, uint32_t vertexCount);

  // opaqueTris: triángulos [0, opaqueTris) opacos; [opaqueTris, triCount) con any-hit (alpha).
  // Lanza VkError si falla una reserva (dentro de un VkThrowScope).
  void build(const VulkanContext& ctx, const Buffer& vertices, uint32_t vertexCount, uint32_t vertexStride,
             const Buffer& indices, uint32_t triCount, uint32_t opaqueTris);
  void destroy(const VulkanContext& ctx);
};

}  // namespace mcrt
