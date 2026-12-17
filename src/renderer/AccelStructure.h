#pragma once
// BLAS con dos geometrías (opaca / no opaca con alpha test) + TLAS de una instancia.
#include "renderer/Resources.h"

namespace mcrt {

struct AccelStructure {
  VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
  Buffer                     buffer;
  VkDeviceAddress            address = 0;
};

struct SceneAccel {
  AccelStructure blas, tlas;
  Buffer         instances;
  uint32_t       geomOffset[2] = {0, 0};   // triángulo global inicial de cada geometría

  // opaqueTris: triángulos [0, opaqueTris) opacos; [opaqueTris, triCount) con any-hit (alpha).
  void build(const VulkanContext& ctx, const Buffer& vertices, uint32_t vertexCount, uint32_t vertexStride,
             const Buffer& indices, uint32_t triCount, uint32_t opaqueTris);
  void destroy(const VulkanContext& ctx);
};

}  // namespace mcrt
