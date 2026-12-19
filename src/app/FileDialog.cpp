#include "app/FileDialog.h"

#include "convert/Process.h"

#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

namespace mcrt {

#ifdef _WIN32
static std::string narrow(const wchar_t* w) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}

static const wchar_t* filterFor(FileKind k) {
  switch (k) {
    case FileKind::Scene:
      return L"Minecraft, PNG o EXR de mcrt (*.schem;*.schematic;*.litematic;*.nbt;*.zip;*.glb;*.png;*.exr)\0*.schem;*.schematic;*.litematic;*.nbt;*.zip;*.glb;*.png;*.exr\0"
             L"Todos los archivos\0*.*\0";
    case FileKind::Preset: return L"Preset JSON (*.json)\0*.json\0";
    case FileKind::Png: return L"Imagen PNG (*.png)\0*.png\0";
    case FileKind::Hdri: return L"HDRI Radiance (*.hdr)\0*.hdr\0";
    case FileKind::TexturePack: return L"Texture pack de Minecraft (*.zip)\0*.zip\0";
  }
  return L"*.*\0*.*\0";
}

std::string openFileDialog(FileKind kind) {
  wchar_t buf[MAX_PATH * 4] = L"";
  OPENFILENAMEW ofn{sizeof(ofn)};
  ofn.lpstrFilter = filterFor(kind);
  ofn.lpstrFile = buf;
  ofn.nMaxFile = MAX_PATH * 4;
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  return GetOpenFileNameW(&ofn) ? narrow(buf) : std::string();
}

std::string saveFileDialog(FileKind kind, const std::string& defaultName) {
  wchar_t buf[MAX_PATH * 4] = L"";
  MultiByteToWideChar(CP_UTF8, 0, defaultName.c_str(), -1, buf, MAX_PATH * 4);
  OPENFILENAMEW ofn{sizeof(ofn)};
  ofn.lpstrFilter = filterFor(kind);
  ofn.lpstrFile = buf;
  ofn.nMaxFile = MAX_PATH * 4;
  ofn.lpstrDefExt = kind == FileKind::Png ? L"png" : L"json";
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  return GetSaveFileNameW(&ofn) ? narrow(buf) : std::string();
}
#else
static std::string zenity(std::vector<std::string> args) {
  std::string out;
  args.insert(args.begin(), "zenity");
  int code = runProcess(args, out);
  if (code != 0) return {};
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
  // zenity puede imprimir avisos GTK antes de la ruta: quedarse con la última línea
  auto nl = out.rfind('\n');
  return nl == std::string::npos ? out : out.substr(nl + 1);
}

std::string openFileDialog(FileKind kind) {
  const char* filter = kind == FileKind::Scene ? "--file-filter=Minecraft | *.schem *.schematic *.litematic *.nbt *.zip *.glb *.png *.exr"
                       : kind == FileKind::Preset ? "--file-filter=Preset | *.json"
                       : kind == FileKind::Hdri   ? "--file-filter=HDRI | *.hdr"
                                                  : "--file-filter=PNG | *.png";
  return zenity({"--file-selection", "--title=Abrir", filter});
}

std::string saveFileDialog(FileKind, const std::string& defaultName) {
  return zenity({"--file-selection", "--save", "--confirm-overwrite", "--filename=" + defaultName});
}
#endif

}  // namespace mcrt
