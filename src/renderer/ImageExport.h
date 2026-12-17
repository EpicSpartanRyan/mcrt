#pragma once
#include "renderer/Resources.h"

#include <string>

namespace mcrt {

// Copia una imagen RGBA8 (layout GENERAL) a CPU y la guarda como PNG.
bool saveImagePng(const VulkanContext& ctx, const Image& img, const std::string& path, std::string& error);

}  // namespace mcrt
