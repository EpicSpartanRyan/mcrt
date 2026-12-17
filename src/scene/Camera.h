#pragma once
// Cámara orbital (arrastrar = orbitar, rueda = zoom, botón derecho = desplazar) con
// movimiento WASD/QE del punto de pivote. Matrices con convención Vulkan (Y hacia abajo en clip).
#include <glm/glm.hpp>

namespace mcrt {

struct Camera {
  glm::vec3 target{0.0f};
  float     yaw = 45.0f;     // grados alrededor de Y
  float     pitch = 30.0f;   // grados sobre el horizonte
  float     distance = 30.0f;
  float     fovY = 60.0f;    // grados
  float     nearPlane = 0.05f, farPlane = 5000.0f;

  glm::vec3 position() const;
  glm::vec3 forward() const;
  glm::vec3 right() const;
  glm::mat4 view() const;
  glm::mat4 projection(float aspect) const;

  void orbit(float dxDeg, float dyDeg);
  void pan(float dx, float dy);         // en fracciones de la distancia
  void zoom(float steps);
  void move(const glm::vec3& localDelta);  // x = derecha, y = arriba (mundo), z = adelante (plano)
  void frame(const glm::vec3& bmin, const glm::vec3& bmax);  // encuadra la escena

  bool operator==(const Camera&) const = default;
};

}  // namespace mcrt
