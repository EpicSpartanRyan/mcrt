#pragma once
// OpenEXR multicapa (half, compresión ZIP): una capa por pase ("Difuso directo.R", ...) y la imagen
// principal sin prefijo (R, G, B). Lo abren Krita, Blender, Nuke, Photoshop (con plugin), etc.
#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

struct ExrLayer {
  std::string  name;           // "" = canales principales R, G, B
  const float* rgb = nullptr;  // w*h*3, lineal
  std::string  op = "normal";  // Krita: modo de fusión ("normal", "add", "subtract")
  bool         visible = true; // Krita: visible al abrir
  const float* alpha = nullptr;  // w*h opcional -> canal .A (dof/profundidad: cielo transparente)
};

// Las capas van de abajo arriba; su modo y visibilidad van en el atributo "krita_layers_info" (lo lee Krita;
// los demás programas lo ignoran y ven las capas por nombre).
// 'dofInfo' no vacio: va como atributo de cabecera "mcrt_dof" (foco, rango, mapeo) dentro del EXR.
bool writeExrLayers(const std::string& path, uint32_t w, uint32_t h, const std::vector<ExrLayer>& layers,
                    std::string& error, const std::string& dofInfo = {});

}  // namespace mcrt
