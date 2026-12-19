#pragma once
// Cámara orbital (arrastrar = orbitar, rueda = zoom, botón derecho = desplazar) con
// movimiento WASD/QE del punto de pivote. Matrices con convención Vulkan (Y hacia abajo en clip).
#include <glm/glm.hpp>

namespace mcrt {

struct Camera {
  glm::vec3 target{0.0f};
  // Vista de inicio: la que eligió el usuario en demo_house (frame() la reproduce en cualquier escena)
  float     yaw = 311.7f;    // grados alrededor de Y
  float     pitch = 26.4f;   // grados sobre el horizonte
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
  // Encuadra la escena con el yaw/pitch actuales: distancia para que quepa y pivote desplazado del
  // centro (hacia la cámara, a la derecha y abajo, en fracciones del radio) como en la vista de inicio
  // floorY: superficie del océano (o -inf). Si con el encuadre normal la cámara queda bajo el agua (zonas
  // de mundo altas: el centro de los límites cae bajo el mar), se encuadra solo lo que asoma encima.
  void frame(const glm::vec3& bmin, const glm::vec3& bmax, float floorY = -1e30f);
  // Vista al cargar un mapa: pivote en el centro y cámara a 1/16 de la diagonal sobre lo más alto
  void frameCenter(const glm::vec3& bmin, const glm::vec3& bmax);

  bool operator==(const Camera&) const = default;
};

}  // namespace mcrt
