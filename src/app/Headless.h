#pragma once
#include "convert/Converter.h"
#include "convert/TopDownMap.h"

#include <string>

namespace mcrt {

struct HeadlessOptions {
  std::string input, output = "render.png", preset;
  std::string convertOnly;
  std::string mapOnly;      // --map mapa.png: solo el mapa 2D del selector de zona (sin GPU)
  BlockRect   zone;         // --zone: en un schematic, coordenadas locales (recorta antes de convertir)
  bool        hasZone = false;
  std::string hdri;         // --hdri nombre_incluido.hdr | ruta.hdr  // --convert salida.glb: solo convertir (sin GPU)
  std::string texturePack;  // --pack pack.zip|carpeta|vanilla (si no, el del preset)
  int         packMaxRes = 0;  // --pack-res: texels por bloque máximos (0 = el del preset)
  int width = 1280, height = 720, samples = 256;
  float yaw = -1000.0f, pitch = -1000.0f, zoom = 1.0f, timeOfDay = -1.0f;
  bool  hasTarget = false;
  float target[3] = {0, 0, 0};  // punto al que mira la cámara (coordenadas de la escena)
  bool optix = false, offline = false, validation = false;
  bool passes = false;  // --passes: también <salida>_pases.psd y la comprobación de que suman la imagen
  WorldSelection world;
};

int runHeadless(const HeadlessOptions& o);

}  // namespace mcrt
