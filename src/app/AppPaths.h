#pragma once
#include <string>

namespace mcrt {

std::string lowerExt(const std::string& path);         // ".schem" (minúsculas)
std::string picturesDir();                              // Imágenes/mcrt (se crea si no existe)
std::string timestampName(const char* prefix);          // prefijo + AAAAMMDD_HHMMSS.png

}  // namespace mcrt
