#include "app/PsdWriter.h"

#include "convert/Process.h"

#include <miniz.h>

#include <algorithm>

#include <atomic>
#include <cstring>
#include <fstream>
#include <thread>

namespace mcrt {
namespace {

void put16(std::vector<uint8_t>& o, uint32_t v) {
  o.push_back(uint8_t(v >> 8));
  o.push_back(uint8_t(v));
}
void put32(std::vector<uint8_t>& o, uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) o.push_back(uint8_t(v >> s));
}
void set32(std::vector<uint8_t>& o, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) o[at + i] = uint8_t(v >> (24 - 8 * i));
}
void putFloat(std::vector<uint8_t>& o, float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  put32(o, u);
}

// UTF-8 -> UTF-16 (BMP; lo demás como '?')
std::vector<uint16_t> utf16(const std::string& s) {
  std::vector<uint16_t> r;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    uint32_t cp = '?';
    size_t n = 1;
    if (c < 0x80) cp = c;
    else if ((c >> 5) == 6 && i + 1 < s.size()) cp = ((c & 31u) << 6) | (uint8_t(s[i + 1]) & 63u), n = 2;
    else if ((c >> 4) == 14 && i + 2 < s.size())
      cp = ((c & 15u) << 12) | ((uint8_t(s[i + 1]) & 63u) << 6) | (uint8_t(s[i + 2]) & 63u), n = 3;
    else if ((c >> 3) == 30) n = 4;
    r.push_back(uint16_t(cp > 0xFFFF ? '?' : cp));
    i += n;
  }
  return r;
}

// Un canal (plano de floats big-endian) comprimido con ZIP sin predicción (compresión 2)
bool zipPlane(const float* src, size_t count, size_t stride, std::vector<uint8_t>& out) {
  std::vector<uint8_t> raw;
  raw.reserve(count * 4);
  for (size_t i = 0; i < count; ++i) putFloat(raw, src ? src[i * stride] : 1.0f);
  mz_ulong len = mz_compressBound(mz_ulong(raw.size()));
  out.assign(2 + len, 0);
  out[0] = 0;
  out[1] = 2;
  if (mz_compress2(out.data() + 2, &len, raw.data(), mz_ulong(raw.size()), 6) != MZ_OK) return false;
  out.resize(2 + len);
  return true;
}

}  // namespace

bool writePsd32(const std::string& path, uint32_t w, uint32_t h, const std::vector<PsdLayer>& layers,
                const float* merged, std::string& error) {
  if (w == 0 || h == 0 || w > 30000 || h > 30000) {
    error = "tamaño fuera de los límites del PSD (30000 px)";
    return false;
  }
  const size_t n = size_t(w) * h;
  if (!merged) { error = "sin imagen compuesta para el PSD"; return false; }
  for (const PsdLayer& L : layers)
    if (!L.rgb) { error = "capa PSD sin datos: " + L.name; return false; }
  // Datos de canal por capa: alfa (-1, opaco) + R G B
  std::vector<std::vector<uint8_t>> chans(layers.size() * 4);
  // PARA CLAUDE (2026-12-20, pedido de Bryan: cero píxeles afectados): los canales se comprimen
  // en paralelo (antes en serie: PSD+EXR eran 23.7 s de su exportación). Cada canal es
  // independiente y mz_compress2 es determinista, así que el archivo sale byte a byte idéntico.
  // El alfa es el mismo plano constante en todas las capas: se comprime una vez y se copia.
  {
    std::vector<uint8_t> alpha;
    if (!layers.empty() && !zipPlane(nullptr, n, 3, alpha)) {
      error = "no se pudo comprimir la capa " + layers[0].name;
      return false;
    }
    for (size_t l = 0; l < layers.size(); ++l) {
      if (layers[l].alpha) {
        if (!zipPlane(layers[l].alpha, n, 1, chans[l * 4])) {
          error = "no se pudo comprimir el alfa de " + layers[l].name;
          return false;
        }
      } else chans[l * 4] = alpha;
    }
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    const size_t jobs = layers.size() * 3;
    // PARA CLAUDE (2026-12-21, crash de Bryan a 3840x2160): cada hilo reserva el plano crudo
    // (31 MiB a 4K) + su comprimido; con 24 hilos eso solo ya pasa de 1.5 GB transitorios sobre
    // los ~2 GB de pases/utilidades en RAM y la app moria sin guardar (bad_alloc sin capturar).
    // 8 hilos acotan el transitorio sin perder casi nada (mz_compress2 satura antes).
    const unsigned workers =
        std::max(1u, std::min<unsigned>({unsigned(jobs), std::thread::hardware_concurrency(), 8u}));
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < workers; ++t)
      pool.emplace_back([&] {
        for (size_t j = next.fetch_add(1); j < jobs && !failed.load(); j = next.fetch_add(1)) {
          const size_t l = j / 3, c = j % 3;
          if (!zipPlane(layers[l].rgb + c, n, 3, chans[l * 4 + 1 + c])) failed.store(true);
        }
      });
    for (auto& t : pool) t.join();
    if (failed.load()) {
      error = "no se pudo comprimir una capa del PSD";
      return false;
    }
  }
  uint64_t total = 0;
  for (const auto& d : chans) total += d.size();
  if (total + uint64_t(n) * 12 > 0x7FFF0000ull) {
    error = "el PSD pasaría de 2 GB; baja la resolución";
    return false;
  }

  // Información de capas (va en el bloque 'Lr32', como la escribe Photoshop a 32 bits)
  std::vector<uint8_t> li;
  put16(li, uint32_t(layers.size()));
  for (size_t l = 0; l < layers.size(); ++l) {
    const PsdLayer& L = layers[l];
    put32(li, 0);
    put32(li, 0);
    put32(li, h);
    put32(li, w);
    put16(li, 4);
    const int ids[4] = {-1, 0, 1, 2};
    for (int c = 0; c < 4; ++c) {
      put16(li, uint32_t(uint16_t(int16_t(ids[c]))));
      put32(li, uint32_t(chans[l * 4 + c].size()));
    }
    li.insert(li.end(), {'8', 'B', 'I', 'M'});
    li.insert(li.end(), L.blend, L.blend + 4);
    li.push_back(255);                        // opacidad
    li.push_back(0);                          // recorte
    li.push_back(L.visible ? 0x08 : 0x0A);    // bit 1: oculta; bit 3: el bit 4 tiene sentido
    li.push_back(0);
    const size_t extraAt = li.size();
    put32(li, 0);
    put32(li, 0);  // máscara
    put32(li, 0);  // rangos de fusión
    // Nombre Pascal (ASCII), relleno a múltiplo de 4
    std::string ascii;
    for (char ch : L.name) ascii.push_back((uint8_t(ch) < 0x80) ? ch : '_');
    if (ascii.size() > 255) ascii.resize(255);
    li.push_back(uint8_t(ascii.size()));
    li.insert(li.end(), ascii.begin(), ascii.end());
    for (size_t p = (ascii.size() + 1) % 4; p != 0 && p < 4; ++p) li.push_back(0);
    // Nombre Unicode ('luni')
    const std::vector<uint16_t> u = utf16(L.name);
    li.insert(li.end(), {'8', 'B', 'I', 'M', 'l', 'u', 'n', 'i'});
    put32(li, uint32_t(4 + u.size() * 2 + (u.size() % 2 ? 2 : 0)));
    put32(li, uint32_t(u.size()));
    for (uint16_t ch : u) put16(li, ch);
    if (u.size() % 2) put16(li, 0);
    set32(li, extraAt, uint32_t(li.size() - extraAt - 4));
  }
  // PARA CLAUDE (2026-12-21, crash de Bryan a 3840x2160): antes todo el PSD se montaba en RAM
  // tres veces (chans + li con copia de chans + o con copia de li y la compuesta): a 4K eso
  // sumaba ~3 GB sobre los pases y la app moria sin guardar. Ahora se escribe en streaming:
  // cabecera, info de capas, canales tal cual y la compuesta por planos, sin copias enteras.
  uint64_t chansBytes = 0;
  for (const auto& d : chans) chansBytes += d.size();
  const uint64_t liSize = (li.size() + chansBytes + 3) & ~uint64_t(3);
  std::vector<uint8_t> o;
  o.insert(o.end(), {'8', 'B', 'P', 'S'});
  put16(o, 1);
  for (int i = 0; i < 6; ++i) o.push_back(0);
  put16(o, 3);   // canales
  put32(o, h);
  put32(o, w);
  put16(o, 32);  // bits por canal
  put16(o, 3);   // RGB
  put32(o, 0);   // modo de color
  put32(o, 0);   // recursos de imagen
  put32(o, uint32_t(4 + 4 + 12 + liSize));  // capas y máscaras
  put32(o, 0);   // info de capas vacía (las capas van en Lr32)
  put32(o, 0);   // máscara global
  o.insert(o.end(), {'8', 'B', 'I', 'M', 'L', 'r', '3', '2'});
  put32(o, uint32_t(liSize));

  std::ofstream f(u8path(path), std::ios::binary);
  auto write = [&](const uint8_t* data, size_t size) {
    return size == 0 || bool(f.write(reinterpret_cast<const char*>(data), std::streamsize(size)));
  };
  bool ok = write(o.data(), o.size()) && write(li.data(), li.size());
  for (const auto& d : chans) ok = ok && write(d.data(), d.size());
  const uint8_t pad[3] = {0, 0, 0};
  ok = ok && write(pad, size_t(liSize - li.size() - chansBytes));
  chans.clear();
  chans.shrink_to_fit();
  // Imagen compuesta: sin comprimir, planos R, G, B (por filas, sin montar el plano entero)
  std::vector<uint8_t> row;
  row.reserve(size_t(w) * 4 + 2);
  put16(row, 0);
  ok = ok && write(row.data(), row.size());
  for (int c = 0; c < 3 && ok; ++c)
    for (uint32_t y = 0; y < h && ok; ++y) {
      row.clear();
      for (uint32_t x = 0; x < w; ++x) putFloat(row, merged[(size_t(y) * w + x) * 3 + c]);
      ok = write(row.data(), row.size());
    }
  f.flush();
  if (!ok || !f) {
    error = "no se pudo escribir " + path;
    return false;
  }
  return true;
}

}  // namespace mcrt
