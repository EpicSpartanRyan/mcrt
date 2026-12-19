#include "app/ExrRead.h"

#include "convert/Process.h"

#include <miniz.h>

#define TINYEXR_IMPLEMENTATION
#define TINYEXR_USE_MINIZ 1
#define TINYEXR_USE_THREAD 0
#include <tinyexr.h>

#include <cstring>
#include <fstream>
#include <iterator>

namespace mcrt {

int ExrImageData::channel(const std::string& name) const {
  for (size_t i = 0; i < names.size(); ++i)
    if (names[i] == name) return int(i);
  return -1;
}

bool readExr(const std::string& path, ExrImageData& out, std::string& error) {
  // Desde memoria: así la ruta UTF-8 (acentos) la abre u8path y no fopen
  std::ifstream f(u8path(path), std::ios::binary);
  if (!f) {
    error = "no se pudo abrir " + path;
    return false;
  }
  const std::vector<unsigned char> mem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  EXRVersion ver;
  if (ParseEXRVersionFromMemory(&ver, mem.data(), mem.size()) != TINYEXR_SUCCESS) {
    error = "no es un EXR";
    return false;
  }
  if (ver.multipart || ver.non_image || ver.tiled) {
    error = "EXR multiparte o por tiles: no soportado (expórtalo desde Krita como EXR normal)";
    return false;
  }
  EXRHeader hdr;
  InitEXRHeader(&hdr);
  const char* err = nullptr;
  if (ParseEXRHeaderFromMemory(&hdr, &ver, mem.data(), mem.size(), &err) != TINYEXR_SUCCESS) {
    error = std::string("cabecera EXR: ") + (err ? err : "?");
    FreeEXRErrorMessage(err);
    return false;
  }
  for (int i = 0; i < hdr.num_custom_attributes; ++i)
    if (std::strcmp(hdr.custom_attributes[i].name, "krita_layers_info") == 0)
      out.kritaLayers.assign(reinterpret_cast<const char*>(hdr.custom_attributes[i].value),
                             size_t(hdr.custom_attributes[i].size));
  for (int i = 0; i < hdr.num_channels; ++i)
    if (hdr.pixel_types[i] == TINYEXR_PIXELTYPE_HALF) hdr.requested_pixel_types[i] = TINYEXR_PIXELTYPE_FLOAT;
  EXRImage img;
  InitEXRImage(&img);
  if (LoadEXRImageFromMemory(&img, &hdr, mem.data(), mem.size(), &err) != TINYEXR_SUCCESS) {
    error = std::string("datos EXR: ") + (err ? err : "?");
    FreeEXRErrorMessage(err);
    FreeEXRHeader(&hdr);
    return false;
  }
  out.w = uint32_t(img.width);
  out.h = uint32_t(img.height);
  const size_t n = size_t(out.w) * out.h;
  for (int c = 0; c < hdr.num_channels; ++c) {
    out.names.push_back(hdr.channels[c].name);
    std::vector<float> v(n, 0.0f);
    if (hdr.requested_pixel_types[c] == TINYEXR_PIXELTYPE_FLOAT)
      std::memcpy(v.data(), img.images[c], n * sizeof(float));
    else  // UINT (ids, máscaras): se pasa a float
      for (size_t i = 0; i < n; ++i) v[i] = float(reinterpret_cast<const uint32_t*>(img.images[c])[i]);
    out.chans.push_back(std::move(v));
  }
  FreeEXRImage(&img);
  FreeEXRHeader(&hdr);
  return true;
}

}  // namespace mcrt
