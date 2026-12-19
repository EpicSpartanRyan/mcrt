#pragma once
// El "look" de mcrt (exposición -> tonemapper -> calidez -> contraste/saturación/vibrance -> gamma, todo lo
// del post que va por píxel) como LUT 3D .cube con codificación log2, y una config OCIO que lo usa.
#include "../../shaders/shared.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace mcrt {

// Rango de la codificación log2 de la entrada del LUT (luz lineal antes de la exposición)
constexpr float kLookLog2Min = -14.0f, kLookLog2Max = 10.0f;
constexpr int   kLookCubeSize = 65;

// Port en CPU de post.comp después del bloom: c = luz expuesta + bloom (lineal) -> valor de pantalla 0..1
glm::vec3 postLook(const gpu::PostParams& pp, glm::vec3 c);

// LUT (tamaño^3, rgb) de la luz lineal antes de la exposición (en log2) al valor de pantalla del PNG
std::vector<float> buildLookLut(const gpu::PostParams& pp);
// Aplica el LUT con interpolación trilineal (para comprobarlo contra el PNG)
glm::vec3 applyLookLut(const std::vector<float>& lut, glm::vec3 linear);

// El .cube lleva además una línea "# mcrt-post ..." con los parámetros del post: con ella el horneado usa el
// look exacto (sin la interpolación del LUT)
bool writeLookCube(const std::string& path, const std::vector<float>& lut, const gpu::PostParams& pp,
                   std::string& error);
// Lee un .cube de mcrt (o cualquiera con la misma codificación log2). hasPost = traía los parámetros.
bool readLookCube(const std::string& path, std::vector<float>& lut, gpu::PostParams& pp, bool& hasPost,
                  std::string& error);
// Config OCIO junto al .cube: vista "mcrt" (el look) y "Raw"; espacio de trabajo lineal
bool writeLookOcio(const std::string& path, const std::string& cubeFileName, std::string& error);

}  // namespace mcrt
