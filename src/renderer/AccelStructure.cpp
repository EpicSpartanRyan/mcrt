#include "renderer/AccelStructure.h"

#include <cstring>
#include <vector>

namespace mcrt {

static VkDeviceSize alignUp(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

static void createAS(const VulkanContext& ctx, AccelStructure& as, VkAccelerationStructureTypeKHR type, VkDeviceSize size) {
  as.buffer = createBuffer(ctx, size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, MemoryUsage::GpuOnly);
  VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
  ci.buffer = as.buffer.buffer;
  ci.size = size;
  ci.type = type;
  VK_CHECK(vkx.createAS(ctx.device, &ci, nullptr, &as.handle));
  VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
  ai.accelerationStructure = as.handle;
  as.address = vkx.getASAddress(ctx.device, &ai);
}

void SceneAccel::build(const VulkanContext& ctx, const Buffer& vertices, uint32_t vertexCount, uint32_t vertexStride,
                       const Buffer& indices, uint32_t triCount, uint32_t opaqueTris) {
  // --- BLAS ---------------------------------------------------------------
  std::vector<VkAccelerationStructureGeometryKHR> geoms;
  std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
  std::vector<uint32_t> primCounts;
  struct Part { uint32_t first, count; bool opaque; };
  Part parts[2] = {{0, opaqueTris, true}, {opaqueTris, triCount - opaqueTris, false}};
  for (auto& part : parts) {
    if (part.count == 0) continue;
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    g.flags = part.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
    auto& t = g.geometry.triangles;
    t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    t.vertexData.deviceAddress = vertices.address;
    t.vertexStride = vertexStride;
    t.maxVertex = vertexCount ? vertexCount - 1 : 0;
    t.indexType = VK_INDEX_TYPE_UINT32;
    t.indexData.deviceAddress = indices.address;
    geomOffset[geoms.size()] = part.first;
    geoms.push_back(g);
    VkAccelerationStructureBuildRangeInfoKHR r{};
    r.primitiveCount = part.count;
    r.primitiveOffset = part.first * 3 * sizeof(uint32_t);  // en bytes dentro del index buffer
    ranges.push_back(r);
    primCounts.push_back(part.count);
  }

  VkAccelerationStructureBuildGeometryInfoKHR bi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
  bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
  bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
  bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
  bi.geometryCount = uint32_t(geoms.size());
  bi.pGeometries = geoms.data();
  VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
  vkx.getASBuildSizes(ctx.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, primCounts.data(), &sizes);
  createAS(ctx, blas, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sizes.accelerationStructureSize);

  Buffer scratch = createBuffer(ctx, sizes.buildScratchSize + ctx.asScratchAlignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                MemoryUsage::GpuOnly);
  bi.dstAccelerationStructure = blas.handle;
  bi.scratchData.deviceAddress = alignUp(scratch.address, ctx.asScratchAlignment);
  const VkAccelerationStructureBuildRangeInfoKHR* pr = ranges.data();
  VkCommandBuffer cmd = ctx.beginOneTime();
  vkx.cmdBuildAS(cmd, 1, &bi, &pr);
  ctx.endOneTime(cmd);
  destroyBuffer(ctx, scratch);

  // --- TLAS -----------------------------------------------------------------
  VkAccelerationStructureInstanceKHR inst{};
  inst.transform.matrix[0][0] = inst.transform.matrix[1][1] = inst.transform.matrix[2][2] = 1.0f;
  inst.mask = 0xFF;
  inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
  inst.accelerationStructureReference = blas.address;
  instances = createDeviceBuffer(ctx, &inst, sizeof(inst),
                                 VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);

  VkAccelerationStructureGeometryKHR tg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
  tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
  tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
  tg.geometry.instances.data.deviceAddress = instances.address;
  VkAccelerationStructureBuildGeometryInfoKHR tbi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
  tbi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
  tbi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
  tbi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
  tbi.geometryCount = 1;
  tbi.pGeometries = &tg;
  uint32_t one = 1;
  VkAccelerationStructureBuildSizesInfoKHR tsizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
  vkx.getASBuildSizes(ctx.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tbi, &one, &tsizes);
  createAS(ctx, tlas, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, tsizes.accelerationStructureSize);
  Buffer tscratch = createBuffer(ctx, tsizes.buildScratchSize + ctx.asScratchAlignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                 MemoryUsage::GpuOnly);
  tbi.dstAccelerationStructure = tlas.handle;
  tbi.scratchData.deviceAddress = alignUp(tscratch.address, ctx.asScratchAlignment);
  VkAccelerationStructureBuildRangeInfoKHR tr{};
  tr.primitiveCount = 1;
  const VkAccelerationStructureBuildRangeInfoKHR* ptr = &tr;
  cmd = ctx.beginOneTime();
  vkx.cmdBuildAS(cmd, 1, &tbi, &ptr);
  ctx.endOneTime(cmd);
  destroyBuffer(ctx, tscratch);
}

void SceneAccel::destroy(const VulkanContext& ctx) {
  for (AccelStructure* as : {&tlas, &blas}) {
    if (as->handle) vkx.destroyAS(ctx.device, as->handle, nullptr);
    destroyBuffer(ctx, as->buffer);
    *as = AccelStructure{};
  }
  destroyBuffer(ctx, instances);
  geomOffset[0] = geomOffset[1] = 0;
}

}  // namespace mcrt
