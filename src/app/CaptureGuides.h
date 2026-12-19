#pragma once
// Guías de cámara para agentes (capture_view con guides): se dibujan en CPU sobre la captura del
// visor. Solo cálculo, sin Vulkan ni MCP: la app captura, lanza la sonda y monta la respuesta.
#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

// Lente fina de la cámara tal como la traza el shader (1 bloque = 1 m)
struct GuideLens {
  bool  dof = false;
  float focus = 20.0f;        // distancia de enfoque en el eje de la cámara (bloques)
  float radius = 0.0f;        // radio de la lente (bloques)
  float tanHalfFovY = 0.577f; // tan(fov vertical / 2)
};

// Diámetro del círculo de confusión en píxeles de una imagen de 'heightPx' de alto, para un punto a
// 'depth' bloques (en el eje de la cámara). depth <= 0 = infinito (cielo).
float circleOfConfusionPx(const GuideLens& l, float depth, int heightPx);
// Rango nítido (CoC < 1 px de esa imagen): near..far en bloques; far < 0 = hasta el infinito
void sharpRange(const GuideLens& l, int heightPx, float& nearD, float& farD);

struct GuideInput {
  int                         w = 0, h = 0;  // tamaño de la imagen devuelta
  const std::vector<uint8_t>* rgb = nullptr; // w*h*3
  // Distancias de la sonda en una rejilla reducida (dw x dh); <= 0 = cielo o más allá del clip end
  std::vector<float> depth;
  int                dw = 0, dh = 0;
  GuideLens          lens;
  int                cocHeightPx = 0;  // la nitidez se mide en píxeles de una imagen de este alto (el visor)
};

struct GuideImages {
  std::vector<uint8_t> grid;         // 1: retícula 16 x 9 con letras (A-P) abajo y números (1-9) a la izquierda
  std::vector<uint8_t> golden;       // 2: espiral áurea (abajo a la derecha) + regla de tercios
  std::vector<uint8_t> focus;        // 3: zona de nitidez (verde / azul cerca / naranja lejos) + focus peaking
  std::vector<uint8_t> composition;  // 4: rejilla phi, triángulos áureos, recorte 1:1 y zonas seguras
};
GuideImages drawGuides(const GuideInput& in);

// Celda "F4" (+ desplazamiento x, y en [-1, 1] dentro de ella) -> punto en [0, 1]^2 de la imagen.
// false con el error si la celda no existe.
bool cellToUv(const std::string& cell, float x, float y, float& u, float& v, std::string& error);
// Nombre de la celda que contiene un punto [0, 1]^2 ("F4")
std::string uvToCell(float u, float v);

constexpr int kGuideCols = 16, kGuideRows = 9;

}  // namespace mcrt
