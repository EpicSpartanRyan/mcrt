#pragma once
// Vértices de 12 bytes en la GPU (gpu::PackedVertex): posición en enteros de 1/2^k bloque.
// El shader (vtx() en pathtrace.glsl) y el BLAS usan exactamente las mismas posiciones decodificadas:
// k potencia de dos y enteros de menos de 24 bits, así que entero * 2^-k es exacto en float.
#include "scene/SceneData.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mcrt {

// Mayor k (hasta 9 = 1/512 de bloque) con el que caben todas las posiciones (x, z en 22 bits con signo,
// y en 20). -1 si ni con 1/16 de bloque (los modelos de Minecraft usan dieciseisavos): escena enorme.
inline int packedPositionBits(const std::vector<gpu::Vertex>& verts) {
  float mxz = 0.0f, my = 0.0f;
  for (const auto& v : verts) {
    mxz = std::max(mxz, std::max(std::abs(v.pos.x), std::abs(v.pos.z)));
    my = std::max(my, std::abs(v.pos.y));
  }
  for (int k = 9; k >= 4; --k) {
    const double s = std::ldexp(1.0, k);
    if (double(mxz) * s + 1.0 < double(1 << 21) && double(my) * s + 1.0 < double(1 << 19)) return k;
  }
  return -1;
}

inline gpu::PackedVertex packVertex(const gpu::Vertex& v, float scale /* 2^k */) {
  const uint32_t x = uint32_t(int32_t(std::lround(double(v.pos.x) * scale))) & 0x3FFFFFu;
  const uint32_t y = uint32_t(int32_t(std::lround(double(v.pos.y) * scale))) & 0xFFFFFu;
  const uint32_t z = uint32_t(int32_t(std::lround(double(v.pos.z) * scale))) & 0x3FFFFFu;
  return {x | ((y & 0x3FFu) << 22), z | ((y >> 10) << 22), v.uv};
}

inline glm::vec3 unpackPosition(const gpu::PackedVertex& p, float invScale /* 2^-k */) {
  const int32_t x = int32_t(p.p0 << 10) >> 10;
  const int32_t z = int32_t(p.p1 << 10) >> 10;
  const uint32_t uy = (p.p0 >> 22) | ((p.p1 >> 22) << 10);
  const int32_t y = int32_t(uy << 12) >> 12;
  return glm::vec3(float(x), float(y), float(z)) * invScale;
}

}  // namespace mcrt
