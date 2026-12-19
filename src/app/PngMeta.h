#pragma once
// Texto dentro de un PNG (chunk iTXt): los ajustes de mcrt viajan con la imagen exportada.
#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

// Copia del PNG con un chunk iTXt (sin comprimir) 'key' = 'utf8' antes de IEND
std::vector<uint8_t> pngWithText(const std::vector<uint8_t>& png, const std::string& key, const std::string& utf8);
// Lee el iTXt/tEXt 'key' de un archivo PNG. false con el motivo si no es PNG o no lo tiene.
bool pngReadText(const std::string& path, const std::string& key, std::string& out, std::string& error);

}  // namespace mcrt
