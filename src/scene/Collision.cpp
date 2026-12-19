#include "scene/Collision.h"

#include <algorithm>
#include <cmath>

namespace mcrt {

namespace {
constexpr uint32_t kMatWater = 3u;  // MAT_WATER (shaders/shared.h)
int floorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
}  // namespace

int64_t VoxelCollider::key(int cx, int cy, int cz) {
  constexpr int64_t o = 1 << 20;
  return ((int64_t(cx) + o) << 42) | ((int64_t(cy) + o) << 21) | (int64_t(cz) + o);
}

void VoxelCollider::set(int x, int y, int z) {
  const int cx = floorDiv(x, kChunk), cy = floorDiv(y, kChunk), cz = floorDiv(z, kChunk);
  auto& c = chunks_[key(cx, cy, cz)];
  if (!c) c = std::make_unique<Chunk>(Chunk{});
  const int i = ((y - cy * kChunk) * kChunk + (z - cz * kChunk)) * kChunk + (x - cx * kChunk);
  const uint64_t bit = 1ull << (i & 63);
  if (!((*c)[i >> 6] & bit)) ++cells_;
  (*c)[i >> 6] |= bit;
}

bool VoxelCollider::get(int x, int y, int z) const {
  const int cx = floorDiv(x, kChunk), cy = floorDiv(y, kChunk), cz = floorDiv(z, kChunk);
  auto it = chunks_.find(key(cx, cy, cz));
  if (it == chunks_.end()) return false;
  const int i = ((y - cy * kChunk) * kChunk + (z - cz * kChunk)) * kChunk + (x - cx * kChunk);
  return ((*it->second)[i >> 6] >> (i & 63)) & 1ull;
}

void VoxelCollider::build(const SceneData& s) {
  chunks_.clear();
  cells_ = 0;
  const size_t triCount = s.indices.size() / 3;
  for (size_t t = 0; t < triCount; ++t) {
    const uint32_t m = t < s.triMaterial.size() ? (s.triMaterial[t] & 0xFFFFu) : 0u;
    if (m < s.materials.size() && s.materials[m].type == kMatWater) continue;
    if (m < s.materialNames.size() && s.materialNames[m].find("lava") != std::string::npos) continue;
    const glm::vec3 p0 = s.vertices[s.indices[t * 3 + 0]].pos;
    const glm::vec3 p1 = s.vertices[s.indices[t * 3 + 1]].pos;
    const glm::vec3 p2 = s.vertices[s.indices[t * 3 + 2]].pos;
    const glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
    const glm::vec3 an = glm::abs(n);
    const int ax = an.x >= an.y && an.x >= an.z ? 0 : (an.y >= an.z ? 1 : 2);
    const float len = an[ax];
    if (len < 1e-8f) continue;
    const int au = (ax + 1) % 3, av = (ax + 2) % 3;
    if (an[au] > len * 1e-3f || an[av] > len * 1e-3f) continue;  // no alineada con los ejes
    const float plane2 = p0[ax] * 2.0f;                       // en medios bloques
    const float rp = std::round(plane2);
    if (std::abs(plane2 - rp) > 0.02f) continue;              // antorchas, enredaderas...
    // El sólido está detrás de la cara (normal hacia fuera, glTF CCW)
    const int layer = n[ax] > 0.0f ? int(rp) - 1 : int(rp);
    // Celdas cuyo centro cae dentro del triángulo (en el plano, en medios bloques)
    const glm::vec2 a(p0[au] * 2.0f, p0[av] * 2.0f), b(p1[au] * 2.0f, p1[av] * 2.0f), c(p2[au] * 2.0f, p2[av] * 2.0f);
    const int i0 = int(std::floor(std::min({a.x, b.x, c.x}))), i1 = int(std::ceil(std::max({a.x, b.x, c.x})));
    const int j0 = int(std::floor(std::min({a.y, b.y, c.y}))), j1 = int(std::ceil(std::max({a.y, b.y, c.y})));
    auto edge = [](glm::vec2 p, glm::vec2 q, glm::vec2 r) { return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x); };
    const float area = edge(a, b, c);
    if (std::abs(area) < 1e-8f) continue;
    const float sgn = area > 0.0f ? 1.0f : -1.0f;
    for (int j = j0; j < j1; ++j)
      for (int i = i0; i < i1; ++i) {
        const glm::vec2 q(float(i) + 0.5f, float(j) + 0.5f);
        const float e = -1e-4f;
        if (edge(a, b, q) * sgn < e || edge(b, c, q) * sgn < e || edge(c, a, q) * sgn < e) continue;
        int cell[3];
        cell[ax] = layer;
        cell[au] = i;
        cell[av] = j;
        set(cell[0], cell[1], cell[2]);
      }
  }
}

bool VoxelCollider::boxHits(const glm::vec3& mn, const glm::vec3& mx) const {
  const int x0 = int(std::floor(mn.x * 2.0f)), x1 = int(std::ceil(mx.x * 2.0f)) - 1;
  const int y0 = int(std::floor(mn.y * 2.0f)), y1 = int(std::ceil(mx.y * 2.0f)) - 1;
  const int z0 = int(std::floor(mn.z * 2.0f)), z1 = int(std::ceil(mx.z * 2.0f)) - 1;
  for (int y = y0; y <= y1; ++y)
    for (int z = z0; z <= z1; ++z)
      for (int x = x0; x <= x1; ++x)
        if (get(x, y, z)) return true;
  return false;
}

// ---------------------------------------------------------------------------------------------
namespace {
// Valores de Minecraft (bloques/s): caminar, esprintar, agachado, volar
constexpr float kWalk = 4.317f, kSprint = 5.612f, kSneak = 1.31f, kFly = 10.92f, kFlyVertical = 7.5f;
constexpr float kGravity = 32.0f;         // 0.08 bloques/tick^2
constexpr float kDrag = 32.0f / 78.4f;    // velocidad terminal de caída: 78.4 bloques/s
constexpr float kJumpHeight = 1.25f;
constexpr float kStepUp = 0.5f;           // sube losas y escalones de medio bloque sin saltar
constexpr float kSubstep = 0.05f;
constexpr float kEps = 1e-3f;

float height(const PlayerState&, const PlayerInput& in) { return in.sneak ? 1.5f : kPlayerHeight; }

bool hits(const VoxelCollider& col, const glm::vec3& feet, float h) {
  return col.boxHits(feet - glm::vec3(kPlayerHalfWidth, 0.0f, kPlayerHalfWidth),
                     feet + glm::vec3(kPlayerHalfWidth, h, kPlayerHalfWidth));
}
}  // namespace

void unstuckPlayer(PlayerState& p, const VoxelCollider& col) {
  for (int i = 0; i < 256 && hits(col, p.feet, kPlayerHeight); ++i) p.feet.y = std::floor(p.feet.y * 2.0f + 1.0f) * 0.5f;
}

void stepPlayer(PlayerState& p, const PlayerInput& in, float yawRad, const VoxelCollider& col, const PlayerEnv& env,
                float dt) {
  dt = std::min(dt, 0.1f);  // tirones: no atravesar nada
  const glm::vec3 fwd(-std::sin(yawRad), 0.0f, -std::cos(yawRad)), right(std::cos(yawRad), 0.0f, -std::sin(yawRad));
  glm::vec3 wish = right * in.move.x + fwd * in.move.y;

  if (p.flying) {  // creativo: sin colisiones ni gravedad
    const float sp = kFly * (in.sprint ? 2.0f : 1.0f) * in.speedScale;
    p.vel = wish * sp;
    p.vel.y = (in.jump ? kFlyVertical : 0.0f) - (in.sneak ? kFlyVertical : 0.0f);
    p.vel.y *= in.speedScale;
    p.feet += p.vel * dt;
    p.onGround = false;
    return;
  }

  p.inWater = p.feet.y + 0.4f < env.oceanY;
  float sp = in.sneak ? kSneak : (in.sprint ? kSprint : kWalk);
  if (p.inWater) sp *= 0.5f;
  sp *= in.speedScale;
  p.vel.x = wish.x * sp;
  p.vel.z = wish.z * sp;
  if (p.inWater) {  // nadar: casi sin peso, Espacio sube
    p.vel.y += (in.jump ? 14.0f : -2.0f) * dt;
    p.vel.y -= p.vel.y * std::min(1.0f, 3.0f * dt);
    p.vel.y = std::clamp(p.vel.y, -3.0f, 3.0f);
  } else {
    if (in.jump && p.onGround) p.vel.y = std::sqrt(2.0f * kGravity * kJumpHeight);
    p.vel.y -= (kGravity + kDrag * p.vel.y) * dt;
  }

  const float h = height(p, in);
  const bool wasOnGround = p.onGround;
  p.onGround = false;

  // Vertical: en pasos pequeños, y al tocar se ajusta al borde de la celda de medio bloque
  {
    float remaining = p.vel.y * dt;
    while (std::abs(remaining) > 1e-6f) {
      const float d = std::clamp(remaining, -kSubstep, kSubstep);
      glm::vec3 next = p.feet + glm::vec3(0.0f, d, 0.0f);
      if (hits(col, next, h)) {
        if (d < 0.0f) {
          next.y = std::ceil(next.y * 2.0f) * 0.5f;  // encima del medio bloque tocado
          p.onGround = true;
        } else {
          next.y = std::floor((next.y + h) * 2.0f) * 0.5f - h - kEps;
        }
        if (!hits(col, next, h)) p.feet = next;
        p.vel.y = 0.0f;
        break;
      }
      p.feet = next;
      remaining -= d;
    }
  }
  if (p.feet.y < env.voidY) {  // bajo la escena: un suelo invisible en vez de caer sin fin
    p.feet.y = env.voidY;
    p.vel.y = 0.0f;
    p.onGround = true;
  }
  // Pisando: la celda justo debajo cuenta aunque no se haya movido este frame
  if (!p.onGround && p.vel.y <= 0.0f && hits(col, p.feet - glm::vec3(0.0f, 0.02f, 0.0f), 0.02f)) p.onGround = true;

  // Horizontal: cada eje por separado (se desliza por las paredes), con escalón de medio bloque
  for (int axis : {0, 2}) {
    float remaining = p.vel[axis] * dt;
    while (std::abs(remaining) > 1e-6f) {
      const float d = std::clamp(remaining, -kSubstep, kSubstep);
      glm::vec3 next = p.feet;
      next[axis] += d;
      if (hits(col, next, h)) {
        glm::vec3 up = next + glm::vec3(0.0f, kStepUp, 0.0f);
        if ((p.onGround || wasOnGround) && !hits(col, p.feet + glm::vec3(0.0f, kStepUp, 0.0f), h) && !hits(col, up, h)) {
          next = up;  // losa o escalón: se sube
        } else {
          p.vel[axis] = 0.0f;
          break;
        }
      }
      // Agachado no se cae de los bordes (como en Minecraft)
      if (in.sneak && p.onGround && !hits(col, next - glm::vec3(0.0f, 0.1f, 0.0f), 0.1f)) {
        p.vel[axis] = 0.0f;
        break;
      }
      p.feet = next;
      remaining -= d;
    }
  }
}

}  // namespace mcrt
