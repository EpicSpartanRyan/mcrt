#pragma once
#include "renderer/Resources.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

// Copia una imagen RGBA8 (layout GENERAL) a CPU y la guarda como PNG.
// metaJson no vacío: se guarda en el PNG (chunk iTXt "mcrt") para restaurar el render al abrirlo
bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                  const std::string& metaJson = {});
// Ruta del JPG hermano de un PNG exportado: mismo nombre, extensión .jpg.
std::string jpgSiblingPath(const std::string& pngPath);
// Como saveImagePng y además escribe el JPG SDR (calidad 92, 4:4:4) de la misma imagen
// tonemapeada junto al PNG, para web. Si el PNG sale pero el JPG no, devuelve true y deja el
// motivo en jpgError (el PNG es el archivo principal: lleva los ajustes dentro).
// overlayText no vacío: se quema en la esquina inferior izquierda del PNG y del JPG (nombre de
// la toma, para preselección). No toca los pases PSD/EXR, que se exportan por otro camino.
bool saveImagePngAndJpg(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error,
                        const std::string& metaJson, std::string& jpgPath, std::string& jpgError,
                        bool withJpg = true, const std::string& overlayText = {});
// Copia una imagen RGBA8 (layout GENERAL) a CPU (alfa = 255).
void readImageRgba(const VulkanContext& ctx, const Image& img, std::vector<uint8_t>& pixels);
// Imagen de coma flotante (RGBA32F, RGBA16F o R32F) a 4 floats por píxel (R32F: el valor en .r)
void readImageFloat4(const VulkanContext& ctx, const Image& img, std::vector<float>& rgba);

}  // namespace mcrt
