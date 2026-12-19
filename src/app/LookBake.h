#pragma once
// Hornear el look de mcrt en un EXR editado (Krita): compone sus capas como las ve Krita, aplica el post del
// render (tonemap, grading, gamma) y guarda un PNG.
#include <string>
#include <vector>

namespace mcrt {

struct ExrImageData;

// Composición de las capas visibles (atributo de Krita: normal / add / subtract, opacidad, alfa
// premultiplicado) o, si no lo hay, los canales R G B. rgb = w*h*3.
bool compositeExr(const ExrImageData& exr, std::vector<float>& rgb, std::string& error);

// El *_look.cube de ese render en la carpeta del EXR: el de nombre más largo que sea prefijo del del EXR,
// o el único que haya
bool findLookCube(const std::string& exrPath, std::string& cubePath, std::string& error);

// "foto_pases.exr" -> "foto_pases_look.png"
std::string bakedPngPath(const std::string& exrPath);

// Todo junto. lookPath vacío = buscarlo. message = qué se hizo (look exacto o por LUT).
bool bakeLookPng(const std::string& exrPath, const std::string& lookPath, const std::string& pngPath,
                 std::string& message, std::string& error);

}  // namespace mcrt
