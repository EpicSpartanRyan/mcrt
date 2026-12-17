#pragma once
#include "convert/Converter.h"

#include <string>

namespace mcrt {

struct HeadlessOptions {
  std::string input, output = "render.png", preset;
  std::string convertOnly;
  std::string hdri;         // --hdri nombre_incluido.hdr | ruta.hdr  // --convert salida.glb: solo convertir (sin GPU)
  int width = 1280, height = 720, samples = 256;
  float yaw = -1000.0f, pitch = -1000.0f, zoom = 1.0f, timeOfDay = -1.0f;
  bool optix = false, offline = false, validation = false;
  WorldSelection world;
};

int runHeadless(const HeadlessOptions& o);

}  // namespace mcrt
