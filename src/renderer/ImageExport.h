#pragma once
#include "renderer/Resources.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

// Dithering al cuantizar a 8 bits el PNG/JPG final. Mismos valores que ExportDither
// (ui/Settings.h); se duplica aquí para no acoplar el renderer a la UI.
enum class DitherMode : int { None = 0, BlueNoise512 = 1, FloydSteinberg = 2, BlueNoiseFloyd = 3 };

// Copia una imagen (RGBA16F tonemapeada o RGBA8, layout GENERAL) a CPU y la guarda como PNG.
// metaJson no vacío: se guarda en el PNG (chunk iTXt "mcrt") para restaurar el render al abrirlo
bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                  const std::string& metaJson = {});
// Ruta del JPG hermano de un PNG exportado: mismo nombre, extensión .jpg.
std::string jpgSiblingPath(const std::string& pngPath);
// Como saveImagePng y además escribe el JPG SDR (calidad 92, 4:4:4) de la misma imagen
// tonemapeada junto al PNG, para web. Si el PNG sale pero el JPG no, devuelve true y deja el
// motivo en jpgError (el PNG es el archivo principal: lleva los ajustes dentro).
// overlayText no vacío: se quema en la esquina inferior izquierda del PNG y del JPG (nombre de
// la toma, para preselección), después del dithering para que la placa quede limpia. No toca
// los pases PSD/EXR, que se exportan por otro camino en flotante y no llevan dithering.
// Desglose de tiempos de guardado para nerd statistics (reloj de pared, ms).
struct SaveTimings {
  double readbackMs = 0;   // copia GPU -> CPU
  double quantizeMs = 0;   // cuantización 8 bits + dithering (+ nombre de la toma)
  double pngMs = 0;        // codificar + escribir PNG
  double jpgMs = 0;        // empaquetar RGB + codificar + escribir JPG
};
// Igual, pero desde un RGBA flotante tonemapeado en CPU (w*h*4, 0..1): el PNG final con DOF compuesto
// desde los pases nitidos, sin pasar por la GPU. Mismo dithering, overlay, metadatos y JPG hermano.
bool saveFloatPngAndJpg(const std::vector<float>& rgba, uint32_t w, uint32_t h, const std::string& path,
                        std::string& error, const std::string& metaJson, std::string& jpgPath, std::string& jpgError,
                        const std::string& overlayText = {}, DitherMode dither = DitherMode::BlueNoise512,
                        SaveTimings* timings = nullptr);
bool saveImagePngAndJpg(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                        const std::string& metaJson, std::string& jpgPath, std::string& jpgError,
                        bool withJpg = true, const std::string& overlayText = {},
                        DitherMode dither = DitherMode::BlueNoise512, SaveTimings* timings = nullptr);
// Copia una imagen (RGBA16F o RGBA8, layout GENERAL) a CPU como RGBA8 sin dithering (alfa = 255).
void readImageRgba(const VulkanContext& ctx, const Image& img, std::vector<uint8_t>& pixels);
// Imagen de coma flotante (RGBA32F, RGBA16F o R32F) a 4 floats por píxel (R32F: el valor en .r)
void readImageFloat4(const VulkanContext& ctx, const Image& img, std::vector<float>& rgba);

}  // namespace mcrt
