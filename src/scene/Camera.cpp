#include "scene/Camera.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace mcrt {

glm::vec3 Camera::forward() const {
  float y = glm::radians(yaw), p = glm::radians(pitch);
  // la cámara mira hacia el pivote desde 'position'
  return -glm::normalize(glm::vec3(std::cos(p) * std::sin(y), std::sin(p), std::cos(p) * std::cos(y)));
}
glm::vec3 Camera::position() const { return target - forward() * distance; }
glm::vec3 Camera::right() const { return glm::normalize(glm::cross(forward(), glm::vec3(0, 1, 0))); }

glm::mat4 Camera::view() const { return glm::lookAt(position(), target, glm::vec3(0, 1, 0)); }

glm::mat4 Camera::projection(float aspect) const {
  glm::mat4 p = glm::perspective(glm::radians(fovY), aspect, nearPlane, farPlane);
  p[1][1] *= -1.0f;  // Vulkan: Y de clip hacia abajo -> fila 0 de la imagen = arriba
  return p;
}

void Camera::orbit(float dxDeg, float dyDeg) {
  yaw = std::fmod(yaw - dxDeg + 360.0f, 360.0f);
  pitch = std::clamp(pitch + dyDeg, -89.0f, 89.0f);
}

void Camera::pan(float dx, float dy) {
  glm::vec3 up = glm::normalize(glm::cross(right(), forward()));
  target += (-right() * dx + up * dy) * distance;
}

void Camera::zoom(float steps) { distance = std::clamp(distance * std::pow(0.88f, steps), 0.5f, 4000.0f); }

void Camera::move(const glm::vec3& d) {
  glm::vec3 f = forward();
  glm::vec3 flat = glm::normalize(glm::vec3(f.x, 0.0f, f.z) + glm::vec3(1e-6f));
  target += right() * d.x + glm::vec3(0, 1, 0) * d.y + flat * d.z;
}

void Camera::frameCenter(const glm::vec3& bmin, const glm::vec3& bmax) {
  target = (bmin + bmax) * 0.5f;
  const float diagonal = glm::length(bmax - bmin);
  if (pitch < 10.0f) pitch = 26.4f;  // casi horizontal no puede estar sobre el mapa mirando al centro
  const float heightAboveTarget = (bmax.y - target.y) + diagonal / 16.0f;
  distance = std::max(2.0f, heightAboveTarget / std::sin(glm::radians(pitch)));
  farPlane = std::max(1000.0f, distance * 20.0f + diagonal);
}

void Camera::frame(const glm::vec3& bminIn, const glm::vec3& bmax, float floorY) {
  glm::vec3 bmin = bminIn;
  for (int pass = 0; pass < 2; ++pass) {
    if (pass == 1) {  // la cámara quedó bajo el agua: solo cuenta lo que hay por encima de ella
      if (floorY >= bmax.y) break;
      bmin.y = std::max(bmin.y, floorY);
    }
  float radius = glm::length(bmax - bmin) * 0.5f;
  // Desplazamiento del pivote medido en la vista de inicio de demo_house (yaw 311.7, pitch 26.4):
  // 0.365 del radio hacia la cámara, 0.212 a la derecha y 0.137 abajo
  const float kBack = 0.3647f, kRight = 0.2117f, kUp = -0.1367f;
  const float y = glm::radians(yaw);
  const glm::vec3 back(std::sin(y), 0.0f, std::cos(y)), side(std::cos(y), 0.0f, -std::sin(y));
  target = (bmin + bmax) * 0.5f + radius * (kBack * back + kRight * side + glm::vec3(0.0f, kUp, 0.0f));
  distance = std::max(2.0f, radius / std::tan(glm::radians(fovY) * 0.5f) * 0.95f);
  farPlane = std::max(1000.0f, distance * 20.0f);
    if (position().y > floorY + 1.0f) break;
  }
}

}  // namespace mcrt
