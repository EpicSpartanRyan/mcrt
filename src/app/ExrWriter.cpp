#include "app/ExrWriter.h"

#include "convert/Process.h"

#include <glm/gtc/packing.hpp>
#include <miniz.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <thread>

namespace mcrt {
namespace {

void putI32(std::vector<uint8_t>& o, int32_t v) {
  for (int i = 0; i < 4; ++i) o.push_back(uint8_t(uint32_t(v) >> (8 * i)));
}
void putU64(std::vector<uint8_t>& o, uint64_t v) {
  for (int i = 0; i < 8; ++i) o.push_back(uint8_t(v >> (8 * i)));
}
void putF32(std::vector<uint8_t>& o, float f) {
  int32_t v;
  std::memcpy(&v, &f, 4);
  putI32(o, v);
}
void putStr(std::vector<uint8_t>& o, const std::string& s) {
  o.insert(o.end(), s.begin(), s.end());
  o.push_back(0);
}
void attr(std::vector<uint8_t>& o, const std::string& name, const std::string& type, const std::vector<uint8_t>& v) {
  putStr(o, name);
  putStr(o, type);
  putI32(o, int32_t(v.size()));
  o.insert(o.end(), v.begin(), v.end());
}

// Nombres de capa en ASCII: Krita 5.3 crea la capa pero no lee los canales de un nombre con acentos
// (medido: "Transmisión directa" salía negra)
std::string asciiName(const std::string& s) {
  static const char* from[] = {"á", "é", "í", "ó", "ú", "ñ", "Á", "É", "Í", "Ó", "Ú", "Ñ", "ü"};
  static const char* to[] = {"a", "e", "i", "o", "u", "n", "A", "E", "I", "O", "U", "N", "u"};
  std::string r = s;
  for (size_t k = 0; k < sizeof(from) / sizeof(from[0]); ++k)
    for (size_t at; (at = r.find(from[k])) != std::string::npos;) r.replace(at, std::strlen(from[k]), to[k]);
  for (char& c : r)
    if (uint8_t(c) >= 0x80) c = '_';
  return r;
}

struct Chan {
  std::string  name;
  const float* src;  // primer valor
  size_t       stride = 3;
  const float* alpha = nullptr;  // si alfa==0, el RGB sale 0 (Krita avisa y altera lo contrario)
};

}  // namespace

bool writeExrLayers(const std::string& path, uint32_t w, uint32_t h, const std::vector<ExrLayer>& layers,
                    std::string& error, const std::string& dofInfo) {
  for (const ExrLayer& L : layers)
    if (!L.rgb) { error = "capa EXR sin datos: " + L.name; return false; }
  // Canales en orden alfabético (lo exige el formato)
  std::vector<Chan> ch;
  for (const ExrLayer& L : layers) {
    for (int c = 0; c < 3; ++c) {
      const std::string n = (L.name.empty() ? std::string() : asciiName(L.name) + ".") + "RGB"[c];
      if (n.size() > 31) {
        error = "nombre de canal EXR demasiado largo: " + n;
        return false;
      }
      ch.push_back({n, L.rgb + c, 3, L.alpha});
    }
    if (L.alpha) ch.push_back({(L.name.empty() ? std::string() : asciiName(L.name) + ".") + "A", L.alpha, 1, nullptr});
  }
  std::sort(ch.begin(), ch.end(), [](const Chan& a, const Chan& b) { return a.name < b.name; });

  std::vector<uint8_t> o = {0x76, 0x2f, 0x31, 0x01, 2, 0, 0, 0};
  std::vector<uint8_t> v;
  for (const Chan& c : ch) {
    putStr(v, c.name);
    putI32(v, 1);  // HALF
    v.insert(v.end(), {0, 0, 0, 0});
    putI32(v, 1);
    putI32(v, 1);
  }
  v.push_back(0);
  attr(o, "channels", "chlist", v);
  {  // Krita: orden, modo de fusión y visibilidad (el mismo XML que escribe Krita al guardar EXR)
    std::string x = "<!DOCTYPE krita-extra-layers-info>\n<root>\n";
    for (const ExrLayer& L : layers) {
      const std::string n = L.name.empty() ? "HDR Layer" : asciiName(L.name);
      x += " <layer compositeop=\"" + L.op +
           "\" opacity=\"255\" nodetype=\"paintlayer\" channelflags=\"\" colorspacename=\"RGBAF16\" name=\"" + n +
           "\" collapsed=\"0\" intimeline=\"0\" locked=\"0\" channellockflags=\"\" exr_name=\"" + n +
           "\" visible=\"" + (L.visible ? "1" : "0") + "\" colorlabel=\"0\" onionskin=\"0\"/>\n";
    }
    x += "</root>\n";
    attr(o, "krita_layers_info", "string", std::vector<uint8_t>(x.begin(), x.end()));
  }
  attr(o, "compression", "compression", {3});  // ZIP, bloques de 16 líneas
  v.clear();
  putI32(v, 0), putI32(v, 0), putI32(v, int32_t(w) - 1), putI32(v, int32_t(h) - 1);
  attr(o, "dataWindow", "box2i", v);
  attr(o, "displayWindow", "box2i", v);
  attr(o, "lineOrder", "lineOrder", {0});
  if (!dofInfo.empty()) attr(o, "mcrt_dof", "string", std::vector<uint8_t>(dofInfo.begin(), dofInfo.end()));
  v.clear();
  putF32(v, 1.0f);
  attr(o, "pixelAspectRatio", "float", v);
  v.clear();
  putF32(v, 0.0f), putF32(v, 0.0f);
  attr(o, "screenWindowCenter", "v2f", v);
  v.clear();
  putF32(v, 1.0f);
  attr(o, "screenWindowWidth", "float", v);
  o.push_back(0);

  const uint32_t blocks = (h + 15) / 16;
  const size_t tableAt = o.size();
  o.resize(o.size() + size_t(blocks) * 8);
  // PARA CLAUDE (2026-12-20, pedido de Bryan: cero píxeles afectados): los bloques de 16 líneas
  // se comprimen en paralelo y se ensamblan en orden; mz_compress2 es determinista, así que el
  // EXR sale byte a byte idéntico al de la versión en serie.
  std::vector<std::vector<uint8_t>> packed(blocks);
  std::atomic<uint32_t> next{0};
  std::atomic<bool> failed{false};
  // PARA CLAUDE (2026-12-21, crash de Bryan a 3840x2160): hilos acotados a 8 como en el PSD;
  // cada bloque reserva raw+tmp+z y con todos los nucleos el transitorio sumaba cientos de MB
  // sobre los pases en RAM.
  const unsigned workers =
      std::max(1u, std::min<unsigned>({blocks, std::thread::hardware_concurrency(), 8u}));
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < workers; ++t)
    pool.emplace_back([&] {
      std::vector<uint8_t> raw, tmp;
      for (uint32_t b = next.fetch_add(1); b < blocks && !failed.load(); b = next.fetch_add(1)) {
        const uint32_t y0 = b * 16, y1 = std::min(h, y0 + 16);
        raw.clear();
        for (uint32_t y = y0; y < y1; ++y)
          for (const Chan& c : ch)
            for (uint32_t x = 0; x < w; ++x) {
              const size_t px = size_t(y) * w + x;
              const float v = (c.alpha && c.alpha[px] == 0.0f) ? 0.0f : c.src[px * c.stride];
              const uint16_t hv = uint16_t(glm::packHalf1x16(v));
              raw.push_back(uint8_t(hv));
              raw.push_back(uint8_t(hv >> 8));
            }
        // ZIP de OpenEXR: bytes pares e impares por separado, luego diferencias (predictor), luego zlib
        tmp.resize(raw.size());
        const size_t half = (raw.size() + 1) / 2;
        for (size_t i = 0; i < raw.size(); ++i) tmp[(i & 1) ? half + i / 2 : i / 2] = raw[i];
        for (size_t i = tmp.size() - 1; i > 0; --i) tmp[i] = uint8_t(int(tmp[i]) - int(tmp[i - 1]) + 128 + 256);
        mz_ulong len = mz_compressBound(mz_ulong(tmp.size()));
        std::vector<uint8_t> z(len);
        if (mz_compress2(z.data(), &len, tmp.data(), mz_ulong(tmp.size()), 6) != MZ_OK) {
          failed.store(true);
          return;
        }
        const bool useZ = len < raw.size();  // si no reduce, el bloque va sin comprimir
        std::vector<uint8_t>& blk = packed[b];
        putI32(blk, int32_t(y0));
        putI32(blk, int32_t(useZ ? len : raw.size()));
        if (useZ) blk.insert(blk.end(), z.begin(), z.begin() + len);
        else blk.insert(blk.end(), raw.begin(), raw.end());
      }
    });
  for (auto& t : pool) t.join();
  if (failed.load()) {
    error = "no se pudo comprimir el EXR";
    return false;
  }
  // PARA CLAUDE (2026-12-21): streaming como el PSD, sin copiar todos los bloques a otro vector.
  std::vector<uint64_t> offsets(blocks);
  uint64_t at = o.size();
  for (uint32_t b = 0; b < blocks; ++b) {
    offsets[b] = at;
    at += packed[b].size();
  }
  std::vector<uint8_t> table;
  for (uint64_t off : offsets) putU64(table, off);
  std::memcpy(o.data() + tableAt, table.data(), table.size());

  std::ofstream f(u8path(path), std::ios::binary);
  bool ok = bool(f.write(reinterpret_cast<const char*>(o.data()), std::streamsize(o.size())));
  for (const auto& blk : packed)
    ok = ok && bool(f.write(reinterpret_cast<const char*>(blk.data()), std::streamsize(blk.size())));
  f.flush();
  if (!ok || !f) {
    error = "no se pudo escribir " + path;
    return false;
  }
  return true;
}

}  // namespace mcrt
