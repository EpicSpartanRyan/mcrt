#pragma once
// Ejecuta un proceso externo capturando stdout+stderr (sin consola extra en Windows).
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace mcrt {

// Devuelve el código de salida (o -1 si no se pudo lanzar). 'onLine' recibe cada línea en vivo.
int runProcess(const std::vector<std::string>& args, std::string& output,
               const std::function<void(const std::string&)>& onLine = {});

std::string executableDir();   // carpeta del ejecutable actual (UTF-8)
std::string executablePath();  // ruta completa del ejecutable actual (UTF-8)
// Lanza un proceso independiente (sin heredar consola ni stdin/stdout). false si no se pudo.
bool spawnDetached(const std::vector<std::string>& args);

// Ruta desde un std::string UTF-8 (en MSVC, path(std::string) usaría la página de códigos ANSI
// y rompería rutas con acentos como C:\Users\José).
inline std::filesystem::path u8path(const std::string& s) {
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
inline std::string pathToUtf8(const std::filesystem::path& p) {
  auto u = p.u8string();
  return std::string(u.begin(), u.end());
}

}  // namespace mcrt
