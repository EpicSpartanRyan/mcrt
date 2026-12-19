#pragma once
// Colisiones del modo Minecraft: rejilla de medio bloque sacada de las caras de la malla y física
// del jugador (caminar con gravedad, saltar, nadar en el océano; volar sin colisiones).
#include "scene/SceneData.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace mcrt {

// Celdas de 1/2 bloque ocupadas. Se marcan desde las caras alineadas con los ejes cuyo plano cae en
// un múltiplo de medio bloque (bloques enteros, losas, escaleras); las demás (plantas en cruz,
// antorchas, enredaderas) y el agua/lava no bloquean. Solo la cáscara de los sólidos queda marcada
// (las caras interiores no existen tras el greedy meshing), y el jugador no cabe por ella.
class VoxelCollider {
 public:
  void build(const SceneData& scene);
  void clear() { chunks_.clear(); }
  bool empty() const { return chunks_.empty(); }
  // ¿Algún sólido dentro de la caja (coordenadas de bloque)?
  bool boxHits(const glm::vec3& mn, const glm::vec3& mx) const;
  size_t cellCount() const { return cells_; }

 private:
  static constexpr int kChunk = 32;  // celdas de medio bloque por lado (16 bloques)
  using Chunk = std::array<uint64_t, kChunk * kChunk * kChunk / 64>;
  static int64_t key(int cx, int cy, int cz);
  void set(int x, int y, int z);
  bool get(int x, int y, int z) const;
  std::unordered_map<int64_t, std::unique_ptr<Chunk>> chunks_;
  size_t cells_ = 0;
};

struct PlayerInput {
  glm::vec2 move{0.0f};          // x = derecha, y = adelante (ya normalizado)
  bool      jump = false;        // Espacio mantenido
  bool      sneak = false;       // Shift mantenido
  bool      sprint = false;      // Ctrl
  float     speedScale = 1.0f;   // ajuste del usuario (rueda, velocidad WASD)
};

struct PlayerEnv {
  float oceanY = -1e30f;         // superficie del océano infinito (o -inf sin océano)
  float voidY = -1e30f;          // suelo de seguridad bajo la escena (no se cae para siempre)
};

struct PlayerState {
  glm::vec3 feet{0.0f};          // centro de los pies (coordenadas planas de bloque)
  glm::vec3 vel{0.0f};           // bloques/s
  bool      flying = true;       // volar = sin colisiones (no clip)
  bool      onGround = false;
  bool      inWater = false;
};

constexpr float kPlayerEye = 1.62f, kPlayerEyeSneak = 1.27f, kPlayerHeight = 1.8f, kPlayerHalfWidth = 0.3f;

// Avanza la física dt segundos (gravedad, salto y velocidades de Minecraft en continuo).
// yawRad: hacia dónde mira el jugador (adelante = -sin, -cos como Camera).
void stepPlayer(PlayerState& p, const PlayerInput& in, float yawRad, const VoxelCollider& col, const PlayerEnv& env,
                float dt);
// Saca al jugador de dentro de un sólido (al pasar de volar a caminar): lo sube hasta que quepa
void unstuckPlayer(PlayerState& p, const VoxelCollider& col);

}  // namespace mcrt
