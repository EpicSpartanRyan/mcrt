#pragma once
// Diálogos nativos de abrir/guardar (Win32 en Windows; zenity en Linux si está instalado).
#include <string>

namespace mcrt {

enum class FileKind { Scene, Preset, Png, Hdri, TexturePack };

std::string openFileDialog(FileKind kind);                              // "" si se cancela
std::string saveFileDialog(FileKind kind, const std::string& defaultName);

}  // namespace mcrt
