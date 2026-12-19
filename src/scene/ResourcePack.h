#pragma once
// Texture packs de Minecraft (.zip o carpeta), con mapas LabPBR si los trae:
//   _n: normal en formato DirectX (rg), AO (b), altura (a)
//   _s: suavidad perceptual (r), F0 lineal 0-229 / metales 230-255 (g), porosidad/SSS (b), emisión (a)
// mcschemora no admite packs y su GLB trae un atlas vanilla sin nombres de textura. Cada casilla del
// atlas que usa la escena se identifica comparando sus píxeles con las texturas vanilla de la caché de
// mcschemora; las que el pack sustituye se copian a un atlas HD aparte (color sRGB + normal + especular
// lineales) y sus triángulos pasan a apuntar ahí. Lo que no se identifica o el pack no trae sigue vanilla.
#include "scene/SceneData.h"

#include <string>
#include <vector>

namespace mcrt {

struct PackEntry {
  std::string path;  // .zip o carpeta (UTF-8)
  std::string name;  // nombre para la UI
};

// Packs de las carpetas conocidas: texture-packs/ junto al ejecutable, en la carpeta de trabajo y en
// la raíz del repo (desarrollo: build/Release/../../), y resourcepacks/ de Minecraft (%APPDATA%/.minecraft)
std::vector<PackEntry> findTexturePacks(const std::string& exeDir);
std::string texturePackName(const std::string& path);  // "Bare Bones PBR" (sin extensión)

struct PackReport {
  bool     applied = false;
  size_t   tilesUsed = 0;       // casillas del atlas distintas que usa la escena
  size_t   tilesReplaced = 0;   // con algo del pack (color, _n o _s)
  size_t   withNormal = 0, withSpecular = 0;
  size_t   unidentified = 0;    // casillas usadas que no coinciden con ninguna textura vanilla
  uint32_t texelsPerBlock = 16;
  uint64_t bytes = 0;           // atlas HD (los tres mapas)
  float    seconds = 0.0f;
  std::string summary;          // una línea para la UI y el log
};

// maxRes: texels por bloque máximos en el atlas HD (las texturas mayores se reducen). Devuelve false
// solo ante un error (pack ilegible, sin texturas vanilla de referencia, atlas HD demasiado grande);
// la escena queda entonces tal cual y 'error' dice por qué.
// Identifica las casillas de los atlas vanilla de la escena (scene.tileNames) con las texturas de la
// caché de mcschemora. Sin caché quedan vacías y la UI dice el nombre del material.
void nameAtlasTiles(SceneData& scene);
// Nombre de la textura en (textura, uv), "" si esa zona no se identificó
std::string tileNameAt(const SceneData& scene, int texture, glm::vec2 uv);

bool applyTexturePack(SceneData& scene, const std::string& packPath, int maxRes, PackReport& report,
                      std::string& error);

}  // namespace mcrt
