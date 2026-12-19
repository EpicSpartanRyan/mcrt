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
// Copia una imagen RGBA8 (layout GENERAL) a CPU (alfa = 255).
void readImageRgba(const VulkanContext& ctx, const Image& img, std::vector<uint8_t>& pixels);
// Imagen de coma flotante (RGBA32F, RGBA16F o R32F) a 4 floats por píxel (R32F: el valor en .r)
void readImageFloat4(const VulkanContext& ctx, const Image& img, std::vector<float>& rgba);

}  // namespace mcrt
