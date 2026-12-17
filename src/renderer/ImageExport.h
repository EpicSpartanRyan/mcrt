#pragma once
#include "renderer/Resources.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

// Copia una imagen RGBA8 (layout GENERAL) a CPU y la guarda como PNG.
bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error);
// Copia una imagen RGBA8 (layout GENERAL) a CPU (alfa = 255).
void readImageRgba(const VulkanContext& ctx, const Image& img, std::vector<uint8_t>& pixels);

}  // namespace mcrt
