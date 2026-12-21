// Integración con agentes de IA: herramientas MCP sobre el estado de la app, y el botón "IA"
// (arriba a la izquierda) con el prompt y la configuración para copiar en el cliente del agente.
#include "app/App.h"
#include "app/AppPaths.h"
#include "app/PassExport.h"
#include "app/CaptureGuides.h"
#include "app/UiSounds.h"
#include "convert/Process.h"
#include "mcp/McpServer.h"
#include "renderer/ImageExport.h"
#include "scene/Environment.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <stb_image_write.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace mcrt {

namespace {

json vec3j(const glm::vec3& v) { return json::array({v.x, v.y, v.z}); }

// --- JSON Schema compacto para los parámetros (los modelos locales siguen mejor un esquema explícito)
json num(const char* d, double lo, double hi) { return {{"type", "number"}, {"description", d}, {"minimum", lo}, {"maximum", hi}}; }
json integer(const char* d, int lo, int hi) { return {{"type", "integer"}, {"description", d}, {"minimum", lo}, {"maximum", hi}}; }
json boolean(const char* d) { return {{"type", "boolean"}, {"description", d}}; }
json str(const char* d) { return {{"type", "string"}, {"description", d}}; }
json color(const char* d) {
  return {{"type", "array"}, {"description", std::string(d) + " (RGB lineal, 0-1; >1 = más intenso)"},
          {"items", {{"type", "number"}, {"minimum", 0}}}, {"minItems", 3}, {"maxItems", 3}};
}
json group(const char* d, json props) {
  return {{"type", "object"}, {"description", d}, {"properties", std::move(props)}, {"additionalProperties", false}};
}

json settingsSchema() {
  return {
      {"type", "object"},
      {"description", "Ajustes parciales en el formato de los presets JSON: incluye solo los grupos y claves a cambiar."},
      {"properties",
       {{"sun", group("Sol procedural",
                      {{"timeOfDay", num("Hora del día en horas (6 amanecer, 12 mediodía, 18 atardecer, 0 medianoche)", 0, 24)},
                       {"azimuth", num("Azimut del sol en grados (0 = norte/-Z, 90 = este/+X)", 0, 360)},
                       {"colorByTime", boolean("Teñir sol y cielo según la hora (naranja al atardecer)")},
                       {"color", color("Color del sol")},
                       {"intensity", num("Intensidad del sol (UI: 0-12)", 0, 100)},
                       {"size", num("Diámetro angular del sol en grados (más grande = sombras más suaves)", 0.05, 10)}})},
        {"sky", group("Cielo procedural",
                      {{"enabled", boolean("Cielo y sol activos (false = solo luces emisivas)")},
                       {"intensity", num("Intensidad del cielo (UI: 0-4)", 0, 20)},
                       {"zenith", color("Color del cénit")},
                       {"horizon", color("Color del horizonte")},
                       {"ground", color("Color del suelo bajo el horizonte")}})},
        {"hdri", group("Iluminación por HDRI (mapa .hdr equirectangular)",
                       {{"enabled", boolean("Iluminar con el HDRI en lugar del cielo procedural")},
                        {"file", str("Nombre de un HDRI incluido (ver get_state.hdri.bundled) o ruta absoluta a un .hdr")},
                        {"rotation", num("Rotación del HDRI en grados", -360, 360)},
                        {"intensity", num("Intensidad del HDRI (UI: 0-8)", 0, 100)},
                        {"visible", boolean("Mostrar el HDRI como fondo (false = solo ilumina y la cámara ve el cielo procedural)")},
                        {"keepSun", boolean("Sumar el sol procedural como luz extra")}})},
        {"texturePack", group("Texture pack de Minecraft (LabPBR si trae mapas _n/_s). Cambiar file o maxRes recarga la escena",
                              {{"file", str("Ruta a un .zip o carpeta (ver get_state.texturePack.available); \"\" = vanilla")},
                               {"maxRes", num("Texels por bloque máximos del atlas HD (16, 32, 64, 128 o 256)", 16, 256)},
                               {"normalStrength", num("Relieve del normal map (0 = plano, UI: 0-2)", 0, 4)},
                               {"specular", boolean("Reflejos, rugosidad y metales del mapa _s")},
                               {"emission", num("Emisión del pack (alfa de _s; UI: 0-4)", 0, 20)},
                               {"ao", num("Oclusión ambiental del canal azul de _n (0-1)", 0, 1)}})},
        {"fog", group("Niebla volumétrica",
                      {{"enabled", boolean("Niebla con rayos de luz")},
                       {"density", num("Densidad (UI: 0.0005-0.1)", 0, 1)},
                       {"color", color("Color de la niebla")},
                       {"anisotropy", num("Dispersión hacia delante (0 = igual en todas direcciones, 0.95 = haces muy marcados hacia el sol)", 0, 0.95)},
                       {"falloff", num("Bloques en los que la densidad cae a 1/e al subir (0 = homogénea)", 0, 512)},
                       {"baseY", num("Altura Y donde la densidad vale 'density' (se ajusta a la escena al cargarla)", -2048, 4096)},
                       {"rays", num("Intensidad de los rayos de luz: multiplica la luz del sol dispersada (UI: 0-12)", 0, 50)},
                       {"haze", num("Neblina: cuánto tapa la niebla el paisaje y cuánta luz del cielo recibe (0 = solo los rayos de luz, 1 = niebla física)", 0, 1)},
                       {"patchiness", num("Irregularidad: bancos y jirones de niebla en vez de una capa uniforme", 0, 1)}})},
        {"integrator", group("Path tracing",
                             {{"maxBounces", integer("Rebotes de luz", 1, 8)},
                              {"samplesPerFrame", integer("Muestras por frame (más = converge antes, menos fluido)", 1, 64)},
                              {"maxSamples", integer("Deja de acumular al llegar aquí (0 = sin límite)", 0, 1048576)},
                              {"renderScale", num("Resolución interna relativa a la ventana", 0.25, 2)},
                              {"emissives", boolean("Bloques emisivos (glowstone, lava, linternas...) iluminan")},
                              {"emissiveScale", num("Fuerza de la luz emisiva (UI: 0-8)", 0, 100)},
                              {"reflectiveWater", boolean("Agua reflectiva y refractiva")},
                              {"pixelLighting", boolean("Sombras pixel art: luz y sombra por texel de 1/16 de bloque")},
                              {"edgeHighlight", num("Bordes iluminados (estilo Dungeons): brillo extra de los cantos convexos y siluetas (0 = no)", 0, 2)},
                              {"edgeWidth", integer("Grosor de los bordes iluminados en píxeles de pantalla", 1, 8)}})},
        {"water", group("Agua (solo con integrator.reflectiveWater)",
                        {{"color", color("Color del agua: transmitancia lineal tras recorrer 'clarity' bloques")},
                         {"clarity", num("Bloques hasta que el agua toma su color (UI: 1-64)", 0.25, 1000)},
                         {"turbidity", num("Dispersión en el volumen; 0 = cristalina (UI: 0-1.5)", 0, 4)},
                         {"waveStrength", num("Pendiente de las olas; 0 = espejo (UI: 0-1)", 0, 2)},
                         {"waveScale", num("Longitud de la ola dominante en bloques (UI: 1-32)", 0.25, 256)},
                         {"style", integer("Estilo: 0 realista, 1 cozy/anime (cáusticas celulares, destellos en estrella)", 0, 1)},
                         {"foam", num("Espuma en las orillas (0-1)", 0, 1)},
                         {"sparkles", num("Destellos en estrella, solo estilo cozy (0-1)", 0, 1)},
                         {"caustics", num("Intensidad de las cáusticas (UI: 0-2)", 0, 3)},
                         {"whitecaps", num("Espuma en las crestas de las olas (0-1)", 0, 1)},
                         {"shore", num("Franja clara donde el agua es poco profunda (0-1)", 0, 1)},
                         {"falls", num("Vetas y espuma en cascadas (0-1)", 0, 1)},
                         {"pixelArt", boolean("Agua pixel art: píxeles de 1/16 de bloque, como las texturas")},
                         {"ocean", boolean("Plano de océano infinito")},
                         {"oceanY", num("Altura Y de la superficie del océano", -4096, 4096)}})},
        {"advanced", group("Iluminación avanzada",
                           {{"sharc", boolean("Caché de radiancia SHaRC (luz indirecta con rebotes casi infinitos, menos ruido en interiores)")},
                            {"sharcSceneScale", num("Detalle de la caché: 1/tamaño de vóxel (UI: 10-200)", 5, 500)},
                            {"sharcAccumFrames", integer("Frames que promedia la caché", 1, 1024)},
                            {"restir", boolean("ReSTIR DI para luces emisivas (antorchas, lava, linternas)")},
                            {"restirCandidates", integer("Candidatos iniciales por píxel", 1, 64)},
                            {"restirSpatial", integer("Vecinos del reuso espacial (0 = desactivado)", 0, 16)},
                            {"restirTemporal", boolean("Reuso temporal")}})},
        {"denoise", group("Denoisers (solo NVIDIA RTX; ver get_state.render)",
                          {{"dlssRR", boolean("DLSS Ray Reconstruction en el visor")},
                           {"dlssPreset", {{"type", "integer"}, {"enum", {6, 5, 4, 0}},
                                           {"description", "Modelo de RR: 6 = DLSS 4.5 (preset F), 5 = preset E, 4 = preset D, 0 = el del driver"}}},
                           {"optix", boolean("Denoiser OptiX (visor y exportación PNG)")},
                           {"optixEveryNFrames", integer("Ejecutar OptiX cada N muestras", 1, 1024)}})},
        {"camera", group("Lente como la de Blender, 1 bloque = 1 m (la posición se cambia con set_camera; el punto de "
                         "enfoque, mejor con set_focus por celda de la retícula de capture_view guides)",
                         {{"fov", num("Campo de visión vertical en grados (distancia focal en mm = 12 / tan(fov / 2), "
                                      "sensor full frame de 24 mm de alto)", 5, 150)},
                          {"dof", boolean("Profundidad de campo (false = todo enfocado, cámara estenopeica)")},
                          {"fStop", num("Número f: radio de la lente = focal / (2 f). A escala de bloques: f/0.02 maqueta muy "
                                        "marcada, f/0.05 desenfoque suave de una casa entera, f/0.2-4 solo en primeros planos "
                                        "(UI: 0.01-4)", 0.005, 64)},
                          {"blades", integer("Aspas del diafragma: 0 = redondo, 3-16 = polígono (forma del bokeh)", 0, 16)},
                          {"bladeRotation", num("Rotación de las aspas en grados", -360, 360)},
                          {"ratio", num("Anamórfico: 1 = bokeh redondo; otro valor lo estira (Ratio de Blender)", 0.1, 10)},
                          {"clipStart", num("Lo más cerca que ve la cámara (bloques, en su eje)", 0, 1000)},
                          {"clipEnd", num("Lo más lejos que ve la cámara (bloques; 100000 = sin límite)", 0.01, 100000)},
                          {"focusMode", {{"type", "string"}, {"enum", {"point", "distance"}},
                                         {"description", "point = la distancia sigue a focusPoint al mover la cámara; distance = fija"}}},
                          {"focusPoint", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3},
                                          {"description", "Punto de enfoque [x, y, z] en el mundo (con focusMode point)"}}},
                          {"focusDistance", num("Distancia de enfoque en bloques, en el eje de la cámara", 0.05, 5000)},
                          {"aperture", num("Obsoleto (presets antiguos): radio de la lente en bloques; se convierte a dof + fStop", 0, 10)},
                          {"moveSpeed", num("Velocidad de WASD", 0.01, 100)}})},
        {"clouds", group("Nubes estilizadas (celdas como las de Minecraft con aristas redondeadas, estilo Rethinking Voxels)",
                         {{"enabled", boolean("Nubes en el cielo y en los reflejos, con sombra sobre el terreno")},
                          {"height", num("Y de la base de la capa (se sube por encima de la escena si la corta)", -2048, 4096)},
                          {"thickness", num("Grosor en bloques (UI: 1-24)", 0.5, 64)},
                          {"cellSize", num("Lado de cada celda en bloques (Minecraft: 12; UI: 4-48)", 1, 128)},
                          {"coverage", num("Fracción del cielo con nubes (0-1)", 0, 1)},
                          {"roundness", num("Redondez de las aristas: 0 = cajas, 1 = muy redondeadas", 0, 1)},
                          {"shadows", num("Fuerza de la sombra de las nubes sobre el terreno (0-1)", 0, 1)}})},
        {"planet", group("Mundo esférico (petit planet): la vista se curva alrededor del centro de la escena",
                         {{"enabled", boolean("Curvar el mundo: estructura, océano y nubes caen hacia el borde del planeta")},
                          {"radius", num("Radio de curvatura en bloques (más pequeño = planeta más pequeño; UI: 24-4000)", 16, 100000)}})},
        {"post", group("Imagen (no reinicia la acumulación)",
                       {{"exposure", num("Exposición en EV", -20, 20)},
                        {"contrast", num("Contraste (UI: 0.5-1.8)", 0, 4)},
                        {"saturation", num("Saturación (UI: 0-2)", 0, 4)},
                        {"vibrance", num("Vibrance (UI: -1-1.5)", -1, 4)},
                        {"gamma", num("Gamma", 0.5, 5)},
                        {"tonemapper", integer("0 lineal, 1 ACES 1.0 fitted, 2 curva HDR ajustable, 3 Reinhard, 4 AgX Punchy, 5 ACES 2.0 (aproximación en shader)", 0, 5)},
                        {"hdrPeak", num("Curva HDR: valor que llega a blanco", 1.01, 1000)},
                        {"hdrShoulder", num("Curva HDR: hombro", 0.5, 2)},
                        {"hdrContrast", num("Curva HDR: contraste", 0.5, 4)},
                        {"warmth", num("Calidez: tono de atardecer, sombras rosadas y luces naranjas (0 = neutro, 1 = como la luz de las 17:30; UI: 0-1.5)", 0, 2)},
                        {"bloom", boolean("Bloom dual-Kawase: halo alrededor de lo más brillante (sol, HDRI, emisivos)")},
                        {"bloomIntensity", num("Fuerza del bloom (UI: 0-6)", 0, 10)},
                        {"bloomThreshold", num("Brillo HDR ya expuesto a partir del que algo brilla; una cara al sol vale ~0.2-0.5 (UI: 0.02-4)", 0, 100)},
                        {"bloomRadius", num("Radio del bloom: 0 = halo pegado, 1 = halo muy ancho", 0, 1)},
                        {"bloomLocalContrast", num("Solo brilla lo que supera k veces la media de su entorno: cantos al sol sí, cielo uniforme no (0 = umbral absoluto; UI: 0-4)", 0, 8)}})},
        {"export", group("Valores por defecto de export_png",
                         {{"width", integer("Ancho", 16, 3840)},
                          {"height", integer("Alto", 16, 2160)},
                          {"samples", integer("Muestras por píxel", 1, 1048576)}})}}},
      {"additionalProperties", false}};
}

// Claves recibidas que no existen en los ajustes (se ignoran; se avisa al agente)
void unknownKeys(const json& in, const json& ref, const std::string& prefix, std::vector<std::string>& out) {
  if (!in.is_object()) return;
  for (auto it = in.begin(); it != in.end(); ++it) {
    if (!ref.contains(it.key())) {
      out.push_back(prefix + it.key());
    } else if (it.value().is_object() && ref[it.key()].is_object()) {
      unknownKeys(it.value(), ref[it.key()], prefix + it.key() + ".", out);
    }
  }
}

std::string base64(const std::vector<uint8_t>& data) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((data.size() + 2) / 3 * 4);
  for (size_t i = 0; i < data.size(); i += 3) {
    uint32_t v = uint32_t(data[i]) << 16;
    if (i + 1 < data.size()) v |= uint32_t(data[i + 1]) << 8;
    if (i + 2 < data.size()) v |= data[i + 2];
    out += t[(v >> 18) & 63];
    out += t[(v >> 12) & 63];
    out += i + 1 < data.size() ? t[(v >> 6) & 63] : '=';
    out += i + 2 < data.size() ? t[v & 63] : '=';
  }
  return out;
}

// Reducción por promedio de bloques (factor entero) a RGB
int previewFactor(int w, int h, int maxSize) {
  return std::max(1, int(std::ceil(float(std::max(w, h)) / float(std::max(64, maxSize)))));
}
std::vector<uint8_t> reducePreview(const std::vector<uint8_t>& rgba, int w, int h, int maxSize, int& ow, int& oh) {
  const int f = previewFactor(w, h, maxSize);
  ow = std::max(1, w / f);
  oh = std::max(1, h / f);
  std::vector<uint8_t> small(size_t(ow) * oh * 3);
  for (int y = 0; y < oh; ++y)
    for (int x = 0; x < ow; ++x)
      for (int c = 0; c < 3; ++c) {
        uint32_t sum = 0;
        for (int dy = 0; dy < f; ++dy)
          for (int dx = 0; dx < f; ++dx) sum += rgba[(size_t(y * f + dy) * w + size_t(x * f + dx)) * 4 + c];
        small[(size_t(y) * ow + x) * 3 + c] = uint8_t(sum / uint32_t(f * f));
      }
  return small;
}
std::vector<uint8_t> encodePngRgb(const std::vector<uint8_t>& rgb, int w, int h) {
  std::vector<uint8_t> png;
  stbi_write_png_to_func(
      [](void* ctx, void* data, int size) {
        auto* v = static_cast<std::vector<uint8_t>*>(ctx);
        v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
      },
      &png, w, h, 3, rgb.data(), w * 3);
  return png;
}
// Reducción + PNG en memoria
std::vector<uint8_t> encodePreview(const std::vector<uint8_t>& rgba, int w, int h, int maxSize, int& ow, int& oh) {
  const std::vector<uint8_t> small = reducePreview(rgba, w, h, maxSize, ow, oh);  // antes: fija ow y oh
  return encodePngRgb(small, ow, oh);
}
GuideLens guideLens(const RenderSettings& s) {
  GuideLens l;
  l.dof = s.dof;
  l.focus = s.focusDistance;
  l.radius = s.lensRadius();
  l.tanHalfFovY = std::tan(glm::radians(s.fov) * 0.5f);
  return l;
}
// Enfoque y lente tal como los usa el render (get_state.camera.lens, set_focus, capture_view guides)
json focusInfoJson(const RenderSettings& s, const std::string& block, const glm::vec3& blockPoint, VkExtent2D out) {
  json j = {{"mode", s.focusMode == 1 ? "point" : "distance"}, {"distance", s.focusDistance}, {"dof", s.dof},
            {"fStop", s.fStop}, {"focalLengthMm", s.focalLengthMm()}, {"lensRadius", s.lensRadius()},
            {"blades", s.blades}, {"clipStart", s.clipStart}, {"clipEnd", s.clipEnd}};
  if (s.focusMode == 1) {
    j["point"] = vec3j(s.focusPoint);
    if (!block.empty() && blockPoint == s.focusPoint) j["block"] = block;
  }
  if (!s.dof) {
    j["sharpRange"] = "DOF apagado: todo nítido";
  } else {
    float n = 0, f = -1;
    sharpRange(guideLens(s), int(std::max(1u, out.height)), n, f);
    j["sharpRange"] = {{"near", n}, {"far", f < 0 ? json("infinito") : json(f)},
                       {"criterion", "círculo de confusión < 1 px del visor (" + std::to_string(out.width) + "x" +
                                         std::to_string(out.height) + ")"}};
  }
  return j;
}
std::string fmt(const char* f, double v) {
  char b[48];
  std::snprintf(b, sizeof(b), f, v);
  return b;
}

// Ruta de entrada: absoluta, relativa al directorio actual o a la carpeta de mcrt.exe
std::string resolveInputPath(const std::string& p) {
  std::error_code ec;
  fs::path path = u8path(p);
  if (path.is_absolute() || fs::exists(path, ec)) return pathToUtf8(fs::absolute(path, ec));
  fs::path rel = u8path(executableDir()) / path;
  if (fs::exists(rel, ec)) return pathToUtf8(rel);
  return p;
}

// Ruta de salida: relativa = dentro de Imágenes/mcrt
std::string resolveOutputPath(const std::string& p, const char* ext) {
  fs::path path = u8path(p);
  if (!path.is_absolute()) path = u8path(picturesDir()) / path;
  if (lowerExt(pathToUtf8(path)) != ext) path += ext;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  return pathToUtf8(path);
}

std::vector<std::string> listFiles(const std::string& dir, const char* ext) {
  std::vector<std::string> out;
  std::error_code ec;
  for (auto& e : fs::directory_iterator(u8path(dir), ec))
    if (e.is_regular_file() && lowerExt(pathToUtf8(e.path())) == ext) out.push_back(pathToUtf8(e.path().filename()));
  std::sort(out.begin(), out.end());
  return out;
}


// Lo que capture_view con guides se lleva del hilo principal: la sonda y los ajustes de ese frame
struct GuideCapture {
  std::vector<PathTracer::ProbeHit> hits;   // 16 x 9 centros de celda (por filas) y después la rejilla dw x dh
  std::vector<std::string>          names;  // bloque en cada centro de celda
  RenderSettings                    s;
  std::string                       focusBlock;
  glm::vec3                         focusBlockPoint{0.0f};
  VkExtent2D                        out{0, 0};
  int                               dw = 0, dh = 0;
  std::string                       probeError;
  double                            probeMs = 0.0;
};

// Relleno por caracteres (no bytes: "—" y los acentos ocupan uno)
std::string padTo(const std::string& t, size_t w) {
  size_t n = 0;
  for (unsigned char c : t) n += (c & 0xC0) != 0x80;
  return n >= w ? t : std::string(w - n, ' ') + t;
}

std::string guideTable(const GuideCapture& g) {
  const RenderSettings& s = g.s;
  std::string t;
  if (s.focusMode == 1) {
    t += "Enfoque: punto fijo (" + fmt("%.2f", s.focusPoint.x) + ", " + fmt("%.2f", s.focusPoint.y) + ", " +
         fmt("%.2f", s.focusPoint.z) + ")";
    if (!g.focusBlock.empty() && g.focusBlockPoint == s.focusPoint) t += " = " + g.focusBlock;
    t += " a " + fmt("%.2f", s.focusDistance) + " bloques (la distancia sigue al punto al mover la cámara)\n";
  } else {
    t += "Enfoque: distancia fija de " + fmt("%.2f", s.focusDistance) + " bloques\n";
  }
  t += "Lente: DOF " + std::string(s.dof ? "encendido" : "APAGADO") + ", f/" + fmt("%.3g", s.fStop) + ", focal " +
       fmt("%.0f", s.focalLengthMm()) + " mm (FOV " + fmt("%.0f", s.fov) + "°), radio de la lente " +
       fmt("%.3g", s.lensRadius()) + " bloques, " + (s.blades >= 3 ? std::to_string(s.blades) + " aspas" : "diafragma redondo") +
       ", clip " + fmt("%.2f", s.clipStart) + " a " + (s.clipEnd >= 99999.0f ? std::string("sin límite") : fmt("%.0f", s.clipEnd)) + "\n";
  if (!s.dof) {
    t += "Nitidez: DOF apagado, todo nítido (la imagen 3 sale entera en verde)\n";
  } else {
    float n = 0, f = -1;
    sharpRange(guideLens(s), int(std::max(1u, g.out.height)), n, f);
    t += "Nítido de " + fmt("%.2f", n) + " a " + (f < 0 ? std::string("infinito") : fmt("%.2f", f)) +
         " bloques (círculo de confusión < 1 px del visor " + std::to_string(g.out.width) + "x" +
         std::to_string(g.out.height) + ")\n";
  }
  t += "Para enfocar otra cosa: set_focus {\"cell\": \"F4\"}, con x, y opcionales en [-1, 1] dentro de la celda.\n\n";
  if (!g.probeError.empty() || g.hits.size() < size_t(kGuideCols * kGuideRows)) {
    t += "Sin tabla de distancias: " + (g.probeError.empty() ? std::string("la sonda no devolvió nada") : g.probeError) + "\n";
    return t;
  }
  t += "Distancia (bloques, en el eje de la cámara) al centro de cada celda; — = cielo o más allá del clip end:\n   ";
  for (int i = 0; i < kGuideCols; ++i) t += padTo(std::string(1, char('A' + i)), 7);
  t += "\n";
  for (int j = 0; j < kGuideRows; ++j) {
    t += std::to_string(j + 1) + "  ";
    for (int i = 0; i < kGuideCols; ++i) {
      const PathTracer::ProbeHit& h = g.hits[size_t(j * kGuideCols + i)];
      t += padTo(h.type == 0 || h.type == 4 ? std::string("—") : fmt(h.depth < 100.0f ? "%.1f" : "%.0f", h.depth), 7);
    }
    t += "\n";
  }
  t += "\nBloque en el centro de cada celda (* = nombre del material: casilla de textura sin identificar):\n";
  for (int j = 0; j < kGuideRows; ++j) {
    t += std::to_string(j + 1) + ":";
    for (int i = 0; i < kGuideCols; ++i)
      t += std::string(i ? " |" : "") + " " + char('A' + i) + " " + g.names[size_t(j * kGuideCols + i)];
    t += "\n";
  }
  return t;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
void App::startMcp() {
  if (!mcp_) {
    mcp_ = std::make_unique<McpServer>();
    mcp_->setWakeCallback([] { glfwPostEmptyEvent(); });
    registerMcpTools();
  }
  if (!mcpEnabled_) {
    mcp_->stop();
    mcpStatus_ = "Servidor MCP desactivado";
    return;
  }
  std::string err;
  if (mcp_->start(opts_.mcpPort, err)) {
    mcpStatus_ = mcp_->url();
    std::printf("[mcp] %s\n", mcp_->url().c_str());
  } else {
    mcpStatus_ = "ERROR: " + err;
    std::fprintf(stderr, "[mcp] %s\n", err.c_str());
  }
}

void App::registerMcpTools() {
  McpServer& srv = *mcp_;
  srv.setInstructions(
      "mcrt renderiza construcciones de Minecraft con path tracing en tiempo real. Flujo típico: get_state -> "
      "open_file (.schem/.litematic/.nbt/.zip/.glb/.hdr/.json) -> set_parameters/set_camera -> capture_view para ver "
      "el resultado -> export_png. La imagen se refina sola con cada muestra; cualquier cambio reinicia la acumulación.");

  // Espera (en el hilo del handler) hasta que check() devuelva un JSON no nulo
  auto waitFor = [this](std::function<json()> check, double timeoutS) -> json {
    auto t0 = std::chrono::steady_clock::now();
    while (!mcp_->stopping()) {
      auto r = mcp_->runOnMain(check);
      if (r && !r->is_null()) return *r;
      if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > timeoutS) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return nullptr;
  };
  auto onMain = [this](std::function<json()> fn) -> json {
    auto r = mcp_->runOnMain(std::move(fn));
    if (!r) throw std::runtime_error("mcrt no respondió a tiempo (¿un diálogo de archivo abierto?)");
    return *r;
  };

  // ---- get_state
  srv.addTool({"get_state", "Estado de mcrt",
               "Devuelve el estado completo: escena cargada (ruta, bloques, límites en coordenadas del render), "
               "conversión en curso, muestras acumuladas, GPU y denoisers disponibles, exportación, cámara, HDRIs y "
               "presets incluidos, último mensaje y TODOS los ajustes actuales (mismo formato que set_parameters).",
               {{"type", "object"}, {"properties", json::object()}},
               true,
               [this, onMain](const json&) {
                 return mcpJson(onMain([this]() -> json {
                   const auto& si = tracer_.sceneInfo();
                   json st;
                   st["app"] = {{"version", MCRT_VERSION}, {"folder", executableDir()}, {"picturesFolder", picturesDir()}};
                   st["scene"] = {{"loaded", tracer_.hasScene()},
                                  {"path", si.sourcePath},
                                  {"blocks", si.blockCount},
                                  {"triangles", si.indices.size() / 3},
                                  {"emissiveBlocks", si.emissiveBlockCount},
                                  {"boundsMin", vec3j(si.boundsMin)},
                                  {"boundsMax", vec3j(si.boundsMax)},
                                  {"converting", converter_.busy()},
                                  {"convertStage", converter_.busy() ? converter_.stage() : std::string()}};
                   st["render"] = {{"gpu", ctx_.deviceName},
                                   {"samples", view_.accumulated},
                                   {"framesSinceReset", viewFramesShown_},
                                   {"dlssActive", stats_.dlssActive},
                                   {"maxSamples", settings_.maxSamples},
                                   {"converged", settings_.maxSamples > 0 && view_.accumulated >= uint32_t(settings_.maxSamples)},
                                   {"frameMs", renderMs_ > 0.0f ? renderMs_ : frameMs_},  // frame de render completo
                                   {"uiMs", frameMs_},  // vuelta del bucle: la UI no espera al render
                                   {"renderSize", {view_.renderSize.width, view_.renderSize.height}},
                                   {"outputSize", {view_.outputSize.width, view_.outputSize.height}},
                                   {"dlssRR", {{"available", dlss_.available()}, {"status", dlss_.status()}}},
                                   {"optix", {{"available", optix_.available()}, {"status", optix_.status()}}},
                                   {"sharc", {{"available", tracer_.sharcAvailable()}, {"status", tracer_.sharcStatus()}}},
                                   {"curvedWorld", {{"status", tracer_.curveStatus()}}}};
                   st["export"] = {{"active", export_.active},
                                   {"progress", export_.total ? float(export_.samplesDone) / float(export_.total) : 0.0f},
                                   {"path", export_.active ? export_.path : std::string()}};
                   st["camera"] = {{"target", vec3j(camera_.target)},
                                   {"yaw", camera_.yaw},
                                   {"pitch", camera_.pitch},
                                   {"distance", camera_.distance},
                                   {"position", vec3j(camera_.position())},
                                   {"lens", focusInfoJson(settings_, focusBlock_, focusBlockPoint_, view_.outputSize)}};
                   st["hdri"] = {{"bundled", hdriNames_}, {"loaded", loadedHdri_}};
                   {
                     json avail = json::array();
                     for (const auto& p : packs_) avail.push_back({{"name", p.name}, {"path", p.path}});
                     // Cambiar de pack: set_parameters {"texturePack": {"file": "<path>"}} (recarga la escena)
                     st["texturePack"] = {{"current", settings_.texturePack},
                                          {"inScene", scenePack_},
                                          {"status", packStatus_},
                                          {"available", avail}};
                   }
                   st["presets"] = listFiles(pathToUtf8(u8path(executableDir()) / "presets"), ".json");
                   st["samples"] = listFiles(pathToUtf8(u8path(executableDir()) / "samples"), ".schem");
                   st["message"] = stats_.message;
                   st["settings"] = json::parse(settingsToJsonText(settings_));
                   return st;
                 }));
               }});

  // ---- set_parameters
  srv.addTool({"set_parameters", "Cambiar ajustes de render",
               "Cambia cualquier ajuste del panel en vivo (sol, cielo, HDRI, niebla, path tracing, denoisers, lente, "
               "post-proceso, valores de exportación). Pasa solo lo que quieras cambiar, p. ej. "
               "{\"settings\": {\"sun\": {\"timeOfDay\": 18}, \"post\": {\"exposure\": 0.5}}}. Devuelve los ajustes "
               "resultantes y las claves ignoradas. Los cambios de luz reinician la acumulación; los de post no.",
               {{"type", "object"}, {"properties", {{"settings", settingsSchema()}}}, {"required", json::array({"settings"})}},
               false,
               [this, onMain](const json& args) {
                 json in = args.value("settings", json::object());
                 return onMain([this, in]() -> json {
                   std::vector<std::string> ignored;
                   json ref = json::parse(settingsToJsonText(settings_));
                   unknownKeys(in, ref, "", ignored);
                   std::string err;
                   if (!applySettingsJsonText(settings_, in.dump(), err)) return mcpError(err);
                   json out = {{"settings", json::parse(settingsToJsonText(settings_))}, {"ignoredKeys", ignored}};
                   return mcpJson(out);
                 });
               }});

  // ---- set_camera
  srv.addTool({"set_camera", "Mover la cámara",
               "Coloca la cámara orbital. frame_scene encuadra toda la escena (se aplica primero); después se aplican "
               "los valores dados. yaw: grados alrededor del eje Y; pitch: grados sobre el horizonte (positivo = mirar "
               "desde arriba); distance: bloques al pivote; target: pivote [x,y,z] en coordenadas del render (ver "
               "get_state.scene.boundsMin/boundsMax); fov en grados. Coordenadas Y hacia arriba.",
               {{"type", "object"},
                {"properties",
                 {{"frame_scene", boolean("Encuadrar la escena completa antes de aplicar el resto")},
                  {"yaw", num("Grados alrededor de Y", -360, 360)},
                  {"pitch", num("Grados sobre el horizonte", -89, 89)},
                  {"distance", num("Distancia al pivote en bloques", 0.5, 4000)},
                  {"target", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3},
                              {"description", "Pivote [x, y, z]"}}},
                  {"fov", num("Campo de visión vertical en grados", 5, 150)},
                  {"focus_on_target", boolean("Poner la distancia de enfoque (DOF) en el pivote")}}}},
               false,
               [this, onMain](const json& args) {
                 return onMain([this, args]() -> json {
                   if (args.contains("yaw")) camera_.yaw = args["yaw"].get<float>();
                   if (args.contains("pitch")) camera_.pitch = std::clamp(args["pitch"].get<float>(), -89.0f, 89.0f);
                   if (args.value("frame_scene", false) && tracer_.hasScene())  // después del yaw: el pivote depende de él
                     camera_.frame(tracer_.sceneInfo().boundsMin, tracer_.sceneInfo().boundsMax, cameraFloorY(settings_));
                   if (args.contains("distance")) camera_.distance = std::clamp(args["distance"].get<float>(), 0.5f, 4000.0f);
                   if (args.contains("target") && args["target"].is_array() && args["target"].size() == 3)
                     camera_.target = {args["target"][0].get<float>(), args["target"][1].get<float>(), args["target"][2].get<float>()};
                   if (args.contains("fov")) settings_.fov = std::clamp(args["fov"].get<float>(), 5.0f, 150.0f);
                   if (args.value("focus_on_target", false)) {
                     settings_.focusMode = 0;
                     settings_.focusDistance = camera_.distance;
                   }
                   return mcpJson({{"target", vec3j(camera_.target)}, {"yaw", camera_.yaw}, {"pitch", camera_.pitch},
                                   {"distance", camera_.distance}, {"fov", settings_.fov},
                                   {"position", vec3j(camera_.position())}});
                 });
               }});

  // La vista está al día: lo que se ve (y los uniforms que usa la sonda) es la cámara y los ajustes actuales
  auto viewCurrent = [this]() {
    return !needReset_ && camera_ == lastCamera_ && settings_.renderHash() == lastHash_ && viewFramesShown_ > 0;
  };

  // ---- set_focus
  srv.addTool(
      {"set_focus", "Enfocar",
       "Fija el enfoque de la profundidad de campo. cell: celda de la retícula 16 x 9 de capture_view con guides "
       "(columnas A-P de izquierda a derecha, filas 1-9 de arriba abajo, p. ej. \"F4\"); x, y opcionales en [-1, 1] "
       "dentro de la celda (0, 0 = centro, +x derecha, +y abajo). Se lanza un rayo desde la cámara por ese punto y lo "
       "primero que toca queda como punto de enfoque: al mover la cámara la distancia lo sigue, y la toma activa lo "
       "guarda. point: un punto [x, y, z] del mundo. distance: distancia fija en bloques. dof: encender/apagar la "
       "profundidad de campo a la vez. Devuelve el bloque enfocado, la distancia y el rango nítido.",
       {{"type", "object"},
        {"properties",
         {{"cell", str("Celda de la retícula: letra A-P + número 1-9 (\"F4\")")},
          {"x", num("Desplazamiento horizontal dentro de la celda (-1 borde izquierdo, 1 derecho)", -1, 1)},
          {"y", num("Desplazamiento vertical dentro de la celda (-1 borde de arriba, 1 de abajo)", -1, 1)},
          {"point", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3},
                     {"description", "Punto del mundo [x, y, z] a enfocar"}}},
          {"distance", num("Distancia de enfoque fija en bloques", 0.05, 5000)},
          {"dof", boolean("Encender o apagar la profundidad de campo")},
          {"timeout_s", num("Espera máxima a que la vista esté al día (por defecto 30)", 1, 600)}}}},
       false,
       [this, onMain, waitFor, viewCurrent](const json& args) {
         const int modes = int(args.contains("cell")) + int(args.contains("point")) + int(args.contains("distance"));
         if (modes > 1) return mcpError("Pasa solo uno de cell, point o distance");
         std::string cell;
         float u = 0.5f, v = 0.5f;
         if (args.contains("cell")) {
           if (!args["cell"].is_string()) return mcpError("cell es un texto como \"F4\"");
           std::string err;
           const float x = args.value("x", 0.0f), y = args.value("y", 0.0f);
           if (!cellToUv(args["cell"].get<std::string>(), x, y, u, v, err)) return mcpError(err);
           cell = uvToCell(u, v);
         }
         if (args.contains("point") && !(args["point"].is_array() && args["point"].size() == 3))
           return mcpError("point es [x, y, z]");
         json r = onMain([this, args]() -> json {
           if (args.contains("dof")) settings_.dof = args["dof"].get<bool>();
           if (args.contains("distance")) {
             settings_.focusMode = 0;
             settings_.focusDistance = std::clamp(args["distance"].get<float>(), 0.05f, 5000.0f);
           } else if (args.contains("point")) {
             settings_.focusMode = 1;
             settings_.focusPoint = {args["point"][0].get<float>(), args["point"][1].get<float>(), args["point"][2].get<float>()};
             updateFocusPoint();
           }
           return json::object();
         });
         if (!cell.empty()) {
           const double timeout = args.value("timeout_s", 30.0);
           r = waitFor([this, u, v, viewCurrent]() -> json {
             if (!tracer_.hasScene()) return {{"error", "No hay escena cargada"}};
             if (!viewCurrent()) return nullptr;
             PathTracer::ProbeHit hit;
             std::string err;
             if (!focusAtImagePoint(u, v, hit, err)) return {{"error", err}};
             return {{"hitDistance", hit.depth}};
           }, timeout);
           if (r.is_null()) return mcpError("La vista no se puso al día a tiempo");
           if (r.contains("error")) return mcpError("Enfoque sin cambios: " + r["error"].get<std::string>() + " (celda " + cell + ")");
         }
         json info = onMain([this]() -> json {
           json j = focusInfoJson(settings_, focusBlock_, focusBlockPoint_, view_.outputSize);
           const bool curve = settings_.curvedWorld && tracer_.curvePipelinesReady();
           if (settings_.focusMode == 1 && focusPointDepth(settings_, camera_, curve, walk_.active) <= 0.01f)
             j["warning"] = "El punto queda detrás de la cámara: se mantiene la distancia anterior";
           return j;
         });
         if (!cell.empty()) info["cell"] = cell;
         if (!info.value("dof", false)) info["note"] = "La profundidad de campo está apagada: el enfoque se guarda pero no se ve (dof: true)";
         return mcpJson(info);
       }});

  // ---- open_file
  srv.addTool(
      {"open_file", "Abrir archivo",
       "Abre un archivo como si se arrastrara a la ventana: escenas .schem .schematic .litematic .nbt .mcstructure "
       ".glb; mundos Java .zip (se convierte una zona: world.center_x/center_z/radius/min_y/max_y, por defecto "
       "alrededor del spawn; sin límite de tamaño, las zonas grandes se convierten por baldosas); HDRI .hdr (activa la iluminación por HDRI); presets .json; PNG exportados por mcrt (restaura su escena con la zona, la cámara y todos los ajustes). Rutas relativas: a la carpeta "
       "de mcrt (p. ej. samples/demo_house.schem, presets/atardecer.json, hdri/quarry_01_1k.hdr). Con wait=true "
       "(por defecto) espera a que la escena esté lista.",
       {{"type", "object"},
        {"properties",
         {{"path", str("Ruta del archivo")},
          {"wait", boolean("Esperar a que termine la conversión (por defecto true)")},
          {"timeout_s", num("Espera máxima en segundos (por defecto 600)", 1, 3600)},
          {"world", {{"type", "object"},
                     {"description", "Solo para mundos .zip"},
                     {"properties",
                      {{"center_x", integer("Centro X (bloques)", -30000000, 30000000)},
                       {"center_z", integer("Centro Z (bloques)", -30000000, 30000000)},
                       {"radius", integer("Radio en bloques, sin límite fijo (zonas grandes se parten en baldosas; cuidado con RAM/VRAM)", 1, 1000000)},
                       {"min_y", integer("Y mínima", -64, 320)},
                       {"max_y", integer("Y máxima", -64, 320)},
                       {"dimension", {{"type", "string"}, {"enum", {"overworld", "nether", "end"}}}}}}}}}},
        {"required", json::array({"path"})}},
       false,
       [this, onMain, waitFor](const json& args) {
         const std::string path = resolveInputPath(args.value("path", ""));
         const bool wait = args.value("wait", true);
         const double timeout = args.value("timeout_s", 600.0);
         const std::string ext = lowerExt(path);
         std::error_code ec;
         if (!fs::is_regular_file(u8path(path), ec)) return mcpError("No existe el archivo: " + path);

         json started = onMain([this, path, ext, args]() -> json {
           if (ext == ".png") {  // PNG exportado por mcrt: su escena, cámara y ajustes
             const uint64_t serial = convertSerial_;
             openFile(path);
             if (converter_.busy()) return {{"kind", "scene"}, {"serial", serial}, {"message", stats_.message}};
             return {{"kind", "png"}, {"message", stats_.message}};
           }
           if (ext == ".exr") {  // EXR editado (Krita): look de su render -> PNG al lado
             openFile(path);
             return {{"kind", "look"}, {"message", stats_.message}};
           }
           if (ext == ".hdr" || ext == ".json") {
             openFile(path);
             return {{"kind", ext == ".hdr" ? "hdri" : "preset"}, {"message", stats_.message}};
           }
           if (converter_.busy()) return {{"error", "Ya hay una conversión en curso"}};
           uint64_t serial = convertSerial_;
           if (ext == ".zip") {
             WorldInfo info = converter_.queryWorld(path);
             if (!info.ok) return {{"error", "Mundo no válido: " + info.error}};
             WorldSelection sel;
             sel.minY = std::max(-64, info.spawnY - 40);
             // PARA CLAUDE: maxY por defecto = altura maxima (320), no spawn+60,
             // para que nada alto salga cortado (Bryan, 2026-12-21).
             sel.maxY = 320;
             json w = args.value("world", json::object());
             const int cx = w.value("center_x", info.spawnX), cz = w.value("center_z", info.spawnZ);
             const int radius = std::clamp(w.value("radius", 48), 1, 1000000);
             sel.setCenterRadius(cx, cz, radius);
             sel.minY = std::clamp(w.value("min_y", sel.minY), -64, 320);
             sel.maxY = std::clamp(w.value("max_y", sel.maxY), sel.minY, 320);
             sel.dimension = w.value("dimension", sel.dimension);
             converter_.configure(executableDir(), settings_.offlineConversion);
             setShotsSource(path, "world " + sel.dimension + " " + std::to_string(sel.x0) + " " + std::to_string(sel.z0) +
                                      " " + std::to_string(sel.x1) + " " + std::to_string(sel.z1) + " " +
                                      std::to_string(sel.minY) + " " + std::to_string(sel.maxY));
             converter_.startWorld(path, sel);
             stats_.message = "Convirtiendo zona del mundo...";
             return {{"kind", "world"}, {"serial", serial},
                     {"world", {{"name", info.name}, {"version", info.version}, {"spawn", {info.spawnX, info.spawnY, info.spawnZ}},
                                {"selection", {{"center_x", cx}, {"center_z", cz}, {"radius", radius},
                                               {"x0", sel.x0}, {"z0", sel.z0}, {"x1", sel.x1}, {"z1", sel.z1},
                                               {"min_y", sel.minY}, {"max_y", sel.maxY}, {"dimension", sel.dimension}}}}}};
           }
           openFile(path, false);  // agentes: sin selector de zona
           if (!converter_.busy()) return {{"error", stats_.message}};
           return {{"kind", "scene"}, {"serial", serial}};
         });
         if (started.contains("error")) return mcpError(started["error"].get<std::string>());
         const std::string kind = started["kind"];
         if (kind == "preset") return mcpJson(started);
         if (kind == "png") {
           const std::string m = started["message"];
           return mcpJson(started, m.rfind("Ajustes", 0) != 0);
         }
         if (kind == "hdri") {
           // El HDRI se carga en el siguiente frame
           json r = waitFor([this]() -> json {
             if (settings_.useHdri && loadedHdri_.empty()) return nullptr;
             return {{"loaded", loadedHdri_}, {"message", stats_.message}};
           }, 30);
           return mcpJson(r.is_null() ? started : r, !r.is_null() && r["loaded"].get<std::string>().empty());
         }
         if (!wait) return mcpJson({{"started", true}, {"note", "Conversión en curso: consulta get_state"}, {"info", started}});
         const uint64_t serial = started["serial"];
         json done = waitFor([this, serial]() -> json {
           if (convertSerial_ == serial) return nullptr;
           const auto& si = tracer_.sceneInfo();
           return {{"ok", lastConvertOk_}, {"message", lastConvertMsg_}, {"blocks", si.blockCount},
                   {"boundsMin", vec3j(si.boundsMin)}, {"boundsMax", vec3j(si.boundsMax)}};
         }, timeout);
         if (done.is_null()) return mcpJson({{"started", true}, {"note", "Sigue convirtiendo: consulta get_state"}, {"info", started}});
         if (started.contains("world")) done["world"] = started["world"];
         return mcpJson(done, !done.value("ok", false));
       }});

  // ---- capture_view
  srv.addTool({"capture_view", "Ver el render",
               "Devuelve una imagen PNG de lo que se ve ahora en el visor (con post-proceso y denoiser), reducida a "
               "max_size píxeles por lado. min_samples espera hasta tener esas muestras acumuladas (útil tras un cambio, "
               "p. ej. 32-64) para que no salga con ruido. Con guides=true devuelve 4 imágenes del mismo frame: "
               "1 retícula 16 x 9 (columnas A-P abajo, filas 1-9 a la izquierda; el punto es el centro de la celda, el "
               "que enfoca set_focus {cell}); 2 espiral áurea (ojo abajo a la derecha) y tercios; 3 zona de nitidez "
               "real (verde nítido, azul más cerca, naranja más lejos que el rango nítido) y focus peaking en rojo; "
               "4 rejilla phi, triángulos áureos, recorte 1:1 y zonas seguras (acción 93 %, título 80 %). Además, una "
               "tabla de texto con el enfoque, la lente, el rango nítido y la distancia y el bloque de cada celda. Las "
               "guías nunca salen en export_png.",
               {{"type", "object"},
                {"properties",
                 {{"max_size", integer("Lado mayor de la imagen devuelta (por defecto 1024)", 64, 2048)},
                  {"min_samples", integer("Esperar a acumular al menos estas muestras (por defecto 16; con DLSS-RR "
                                          "activo cuentan los frames, que no acumulan)", 0, 100000)},
                  {"timeout_s", num("Espera máxima (por defecto 120)", 1, 1800)},
                  {"guides", boolean("Devolver las 4 imágenes con guías y la tabla de distancias por celda (por defecto false)")}}}},
               true,
               [this, waitFor](const json& args) {
                 const int maxSize = std::clamp(args.value("max_size", 1024), 64, 2048);
                 const uint32_t minSamples = uint32_t(std::max(0, args.value("min_samples", 16)));
                 const double timeout = args.value("timeout_s", 120.0);
                 const bool guides = args.value("guides", false);
                 auto px = std::make_shared<std::vector<uint8_t>>();
                 auto gc = std::make_shared<GuideCapture>();
                 json info = waitFor([this, px, minSamples, guides, gc, maxSize]() -> json {
                   if (!view_.valid()) return {{"error", "El visor aún no está listo"}};
                   // La vista tiene que estar al día (un set_camera o set_parameters recién llegado
                   // aún no ha reiniciado nada) y tener al menos un frame presentado tras el reinicio
                   const bool current = !needReset_ && camera_ == lastCamera_ && settings_.renderHash() == lastHash_;
                   if (tracer_.hasScene() && (!current || viewFramesShown_ == 0)) return nullptr;
                   bool cap = settings_.maxSamples > 0 && view_.accumulated >= uint32_t(settings_.maxSamples);
                   // Con DLSS-RR cada frame es 1 muestra nueva (no se acumula): cuentan los frames
                   const uint32_t have = stats_.dlssActive ? viewFramesShown_ : view_.accumulated;
                   if (have < minSamples && !cap && tracer_.hasScene()) return nullptr;
                   vkDeviceWaitIdle(ctx_.device);
                   readImageRgba(ctx_, view_.ldr, *px);
                   if (guides && tracer_.hasScene()) {
                     // Sonda del mismo frame: centros de las 16 x 9 celdas y una rejilla a la mitad de la imagen devuelta
                     const int W = int(view_.ldr.extent.width), H = int(view_.ldr.extent.height);
                     const int f = previewFactor(W, H, maxSize);
                     gc->dw = std::max(1, W / f / 2);
                     gc->dh = std::max(1, H / f / 2);
                     const float rw = float(view_.renderSize.width), rh = float(view_.renderSize.height);
                     std::vector<glm::vec2> pts;
                     pts.reserve(size_t(kGuideCols * kGuideRows + gc->dw * gc->dh));
                     for (int j = 0; j < kGuideRows; ++j)
                       for (int i = 0; i < kGuideCols; ++i)
                         pts.push_back({(i + 0.5f) / kGuideCols * rw, (j + 0.5f) / kGuideRows * rh});
                     for (int y = 0; y < gc->dh; ++y)
                       for (int x = 0; x < gc->dw; ++x) pts.push_back({(x + 0.5f) / gc->dw * rw, (y + 0.5f) / gc->dh * rh});
                     const auto t0 = std::chrono::steady_clock::now();
                     if (!tracer_.probe(view_, pts, gc->hits, gc->probeError)) gc->hits.clear();
                     gc->probeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                     for (size_t k = 0; k < gc->hits.size() && k < size_t(kGuideCols * kGuideRows); ++k)
                       gc->names.push_back(blockNameAt(gc->hits[k]));
                     gc->s = settings_;
                     gc->focusBlock = focusBlock_;
                     gc->focusBlockPoint = focusBlockPoint_;
                     gc->out = view_.outputSize;
                   }
                   return {{"width", view_.ldr.extent.width}, {"height", view_.ldr.extent.height},
                           {"samples", view_.accumulated}, {"frames", viewFramesShown_},
                           {"dlss", stats_.dlssActive}, {"scene", tracer_.hasScene()}};
                 }, timeout);
                 if (info.is_null()) return mcpError("No se pudo capturar a tiempo");
                 if (info.contains("error")) return mcpError(info["error"].get<std::string>());
                 int ow = 0, oh = 0;
                 if (guides && info["scene"].get<bool>()) {
                   const auto t0 = std::chrono::steady_clock::now();
                   std::vector<uint8_t> small = reducePreview(*px, info["width"], info["height"], maxSize, ow, oh);
                   GuideInput gi;
                   gi.w = ow;
                   gi.h = oh;
                   gi.rgb = &small;
                   gi.lens = guideLens(gc->s);
                   gi.cocHeightPx = int(gc->out.height);
                   const size_t cells = size_t(kGuideCols * kGuideRows);
                   if (gc->hits.size() == cells + size_t(gc->dw * gc->dh)) {
                     gi.dw = gc->dw;
                     gi.dh = gc->dh;
                     gi.depth.resize(size_t(gc->dw * gc->dh));
                     for (size_t k = 0; k < gi.depth.size(); ++k) {
                       const PathTracer::ProbeHit& h = gc->hits[cells + k];
                       gi.depth[k] = h.type == 0 || h.type == 4 ? -1.0f : h.depth;
                     }
                   }
                   const GuideImages g = drawGuides(gi);
                   const char* labels[4] = {
                       "1/4 Retícula 16 x 9: columnas A-P abajo, filas 1-9 a la izquierda; el punto es el centro de cada celda",
                       "2/4 Espiral áurea (ojo abajo a la derecha) y regla de tercios (discontinua)",
                       "3/4 Zona de nitidez: verde nítido, azul más cerca, naranja más lejos; rojo = bordes en foco (peaking)",
                       "4/4 Rejilla phi (naranja), triángulos áureos (violeta), recorte 1:1 y zonas seguras"};
                   const std::vector<uint8_t>* imgs[4] = {&g.grid, &g.golden, &g.focus, &g.composition};
                   json content = json::array();
                   for (int k = 0; k < 4; ++k) {
                     content.push_back({{"type", "text"}, {"text", labels[k]}});
                     content.push_back({{"type", "image"}, {"data", base64(encodePngRgb(*imgs[k], ow, oh))}, {"mimeType", "image/png"}});
                   }
                   const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                   std::string head = "Visor " + std::to_string(info["width"].get<int>()) + "x" + std::to_string(info["height"].get<int>()) +
                                      " -> " + std::to_string(ow) + "x" + std::to_string(oh) + ", " +
                                      (info["dlss"].get<bool>() ? std::to_string(info["frames"].get<int>()) + " frames de DLSS-RR"
                                                                : std::to_string(info["samples"].get<int>()) + " muestras") +
                                      ". Sonda " + fmt("%.0f", gc->probeMs) + " ms, guías " + fmt("%.0f", ms) + " ms.\n";
                   content.push_back({{"type", "text"}, {"text", head + guideTable(*gc)}});
                   return json{{"content", content}, {"isError", false}};
                 }
                 auto png = encodePreview(*px, info["width"], info["height"], maxSize, ow, oh);
                 std::string text = "Visor " + std::to_string(info["width"].get<int>()) + "x" +
                                    std::to_string(info["height"].get<int>()) + " -> " + std::to_string(ow) + "x" +
                                    std::to_string(oh) + ", " +
                                    (info["dlss"].get<bool>()
                                         ? std::to_string(info["frames"].get<int>()) + " frames de DLSS-RR (no acumula muestras)"
                                         : std::to_string(info["samples"].get<int>()) + " muestras") +
                                    (info["scene"].get<bool>() ? "" : " (sin escena cargada)");
                 return json{{"content", json::array({{{"type", "image"}, {"data", base64(png)}, {"mimeType", "image/png"}},
                                                      {{"type", "text"}, {"text", text}}})},
                             {"isError", false}};
               }});

  // ---- export_png
  srv.addTool({"export_png", "Exportar PNG + JPG",
               "Renderiza y guarda un PNG final (hasta 3840x2160) y, junto a él, un JPG SDR de la misma imagen "
               "(calidad 92, 4:4:4, para web), con la cámara y los ajustes actuales, acumulando "
               "'samples' muestras por píxel (OptiX se aplica si está activo). Ruta relativa = carpeta Imágenes/mcrt. "
               "Con wait=true (por defecto) devuelve cuando el archivo está escrito. Con passes=true (por defecto) "
               "escribe también <nombre>_pases.psd (32 bits lineal) y <nombre>_pases.exr (multicapa, half): capas de luz que se suman (difuso, glossy, "
               "transmisión directos/indirectos, volumen, nubes, emisión, entorno), utilidades ocultas y la final.",
               {{"type", "object"},
                {"properties",
                 {{"path", str("Archivo .png de salida (por defecto mcrt_render_<fecha>.png)")},
                  {"width", integer("Ancho (por defecto settings.export.width)", 16, 3840)},
                  {"height", integer("Alto (por defecto settings.export.height)", 16, 2160)},
                  {"samples", integer("Muestras por píxel (por defecto settings.export.samples)", 1, 1048576)},
                  {"wait", boolean("Esperar a que termine (por defecto true)")},
                  {"passes", boolean("Exportar también el PSD y el EXR con pases de render (por defecto true)")},
                  {"timeout_s", num("Espera máxima en segundos (por defecto 1800)", 1, 7200)}}}},
               false,
               [this, onMain, waitFor](const json& args) {
                 std::string path = args.contains("path") ? resolveOutputPath(args["path"].get<std::string>(), ".png")
                                                          : pathToUtf8(u8path(picturesDir()) / timestampName("mcrt_render_"));
                 json st = onMain([this, path, args]() -> json {
                   if (!tracer_.hasScene()) return {{"error", "No hay escena cargada (usa open_file)"}};
                   if (export_.active) return {{"error", "Ya hay una exportación en curso"}};
                   uint32_t w = uint32_t(args.value("width", settings_.exportWidth > 0 ? settings_.exportWidth : 1920));
                   uint32_t h = uint32_t(args.value("height", settings_.exportHeight > 0 ? settings_.exportHeight : 1080));
                   uint32_t spp = uint32_t(std::max(1, args.value("samples", settings_.exportSamples)));
                   if (!startExport(path, w, h, spp, args.value("passes", true) ? 1 : 0)) return {{"error", stats_.message}};
                   return {{"path", path}, {"width", export_.target.renderSize.width},
                           {"height", export_.target.renderSize.height}, {"samples", export_.total},
                           {"restir", export_.restirNote}};
                 });
                 if (st.contains("error")) return mcpError(st["error"].get<std::string>());
                 if (!args.value("wait", true)) return mcpJson({{"started", st}, {"note", "Progreso en get_state.export"}});
                 json done = waitFor([this]() -> json {
                   if (export_.active) return nullptr;
                   json r = {{"message", stats_.message}, {"jpg", jpgSiblingPath(export_.path)}};
                   if (!export_.psdPath.empty()) {
                     r["psd"] = export_.psdPath;
                     r["exr"] = passesExrPath(export_.path);
                   }
                   return r;
                 }, args.value("timeout_s", 1800.0));
                 if (done.is_null()) return mcpJson({{"started", st}, {"note", "Sigue exportando: consulta get_state.export"}});
                 const std::string msg = done["message"].get<std::string>();
                 bool ok = msg.rfind("PNG", 0) == 0 && msg.find("exportado") != std::string::npos;
                 st["message"] = done["message"];
                 if (msg.rfind("PNG y JPG exportados", 0) == 0) st["jpg"] = done["jpg"];
                 if (done.contains("psd")) st["psd"] = done["psd"], st["exr"] = done["exr"];
                 return mcpJson(st, !ok);
               }});

  // ---- save_preset
  srv.addTool({"save_preset", "Guardar preset",
               "Guarda todos los ajustes actuales como preset JSON (se carga luego con open_file). Ruta relativa = "
               "carpeta Imágenes/mcrt.",
               {{"type", "object"}, {"properties", {{"path", str("Archivo .json de salida")}}}, {"required", json::array({"path"})}},
               false,
               [this, onMain](const json& args) {
                 std::string path = resolveOutputPath(args.value("path", "preset.json"), ".json");
                 return onMain([this, path]() -> json {
                   std::string err;
                   if (!saveSettingsJson(settings_, path, err)) return mcpError(err);
                   lastSaveAt_ = glfwGetTime();
                   lastSaveAuto_ = false;
                   stats_.message = "Preset guardado: " + path;
                   return mcpJson({{"path", path}});
                 });
               }});
}

// ---------------------------------------------------------------------------------------------
std::string App::mcpClientConfig(bool stdio) const {
  nlohmann::ordered_json cfg;
  if (stdio) {
    nlohmann::ordered_json server = {{"command", executablePath()}, {"args", nlohmann::ordered_json::array({"--mcp-stdio"})}};
    if (opts_.mcpPort != kDefaultMcpPort) server["args"] = {"--mcp-stdio", "--mcp-port", std::to_string(opts_.mcpPort)};
    cfg["mcpServers"]["mcrt"] = server;
  } else {
    cfg["mcpServers"]["mcrt"] = {{"url", "http://127.0.0.1:" + std::to_string(opts_.mcpPort) + "/mcp"}};
  }
  return cfg.dump(2);
}

std::string App::agentPrompt() const {
  const std::string url = "http://127.0.0.1:" + std::to_string(opts_.mcpPort) + "/mcp";
  std::string toml = "[mcp_servers.mcrt]\ncommand = " + json(executablePath()).dump() + "\nargs = [\"--mcp-stdio\"" +
                     (opts_.mcpPort != kDefaultMcpPort ? ", \"--mcp-port\", \"" + std::to_string(opts_.mcpPort) + "\"" : "") +
                     "]";
  return
      "Vas a controlar mcrt, un renderizador de Minecraft con path tracing en tiempo real (Vulkan) que está abierto en "
      "este PC. mcrt incluye un servidor MCP con herramientas para cargar archivos, cambiar todos los ajustes, mover la "
      "cámara, ver el render y exportar imágenes.\n\n"
      "## Conexión\n"
      "Si todavía no tienes las herramientas de mcrt, pídeme que añada el servidor MCP a tu cliente con una de estas "
      "configuraciones y que te reinicie:\n\n"
      "A) Cliente que lanza procesos (Claude Desktop, LM Studio, Cursor, Cline...), en su mcp.json:\n" +
      mcpClientConfig(true) +
      "\n\nB) Cliente que acepta servidores por URL (Streamable HTTP; LM Studio, Open WebUI, VS Code...):\n" +
      mcpClientConfig(false) + "\n\nC) Codex CLI (~/.codex/config.toml):\n" + toml +
      "\n\nEl modo A abre mcrt si no está abierto. El servidor solo escucha en esta máquina (" + url +
      ").\n\n"
      "## Herramientas\n"
      "- get_state: estado completo (escena, muestras, GPU, cámara, HDRIs/presets incluidos y todos los ajustes).\n"
      "- open_file: abre .schem .litematic .nbt .mcstructure .glb, mundos Java .zip (zona por centro y radio), "
      "HDRI .hdr o presets .json. Rutas relativas a la carpeta de mcrt (samples/, hdri/, presets/).\n"
      "- set_parameters: cambia cualquier ajuste con JSON parcial, p. ej. {\"settings\": {\"sun\": {\"timeOfDay\": "
      "18}, \"fog\": {\"enabled\": true}}}. Grupos: sun, sky, hdri, fog, integrator, denoise, camera, post, export.\n"
      "- set_camera: encuadre (frame_scene), yaw, pitch, distance, target, fov.\n"
      "- capture_view: te devuelve la imagen actual para que la veas (usa min_samples 32-64 tras un cambio).\n"
      "- export_png: render final a PNG + JPG SDR (hasta 3840x2160, con N muestras por píxel).\n"
      "- save_preset: guarda los ajustes como preset JSON.\n\n"
      "## Cómo trabajar\n"
      "1. Empieza con get_state para conocer la escena y los ajustes actuales.\n"
      "2. Cambia pocos parámetros cada vez y comprueba el resultado con capture_view antes de seguir.\n"
      "3. La luz se controla con sun.timeOfDay/azimuth/intensity, sky, hdri (enabled, file, rotation, intensity) y "
      "fog; el aspecto final con post (exposure, contrast, saturation, tonemapper).\n"
      "4. Cuando te pida una imagen final, usa export_png y dime la ruta del archivo.\n"
      "5. Explícame en pocas palabras qué cambiaste y por qué.\n\n"
      "Mi petición: ";
}

namespace {
// Iconos dibujados como vectores (no hay fuente de iconos): estrella de 4 puntas y rayo
void drawSparkle(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
  const ImVec2 tip[4] = {{c.x, c.y - r}, {c.x + r, c.y}, {c.x, c.y + r}, {c.x - r, c.y}};
  const float k = r * 0.12f;  // los lados se curvan hacia el centro
  const ImVec2 ctl[4] = {{c.x + k, c.y - k}, {c.x + k, c.y + k}, {c.x - k, c.y + k}, {c.x - k, c.y - k}};
  // Puntos de las 4 curvas sin repetir el primero al cerrar: el relleno cóncavo de ImGui se cuelga
  // con vértices duplicados
  constexpr int kSeg = 8;
  ImVec2 pts[4 * kSeg];
  for (int i = 0; i < 4; ++i) {
    const ImVec2 a = tip[i], b = ctl[i], e = tip[(i + 1) % 4];
    for (int j = 0; j < kSeg; ++j) {
      const float t = float(j) / float(kSeg), u = 1.0f - t;
      pts[i * kSeg + j] = ImVec2(u * u * a.x + 2 * u * t * b.x + t * t * e.x, u * u * a.y + 2 * u * t * b.y + t * t * e.y);
    }
  }
  dl->AddConcavePolyFilled(pts, 4 * kSeg, col);
}
void drawBolt(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // o = esquina superior izquierda
  // Un cuadrilátero arriba y un triángulo abajo que se cruzan en el centro: la Z del rayo (convexos, sin triangulación cóncava)
  auto P = [&](float x, float y) { return ImVec2(o.x + x * sz, o.y + y * sz); };
  dl->AddQuadFilled(P(0.48f, 0.00f), P(0.84f, 0.00f), P(0.60f, 0.60f), P(0.14f, 0.60f), col);
  dl->AddTriangleFilled(P(0.40f, 0.40f), P(0.88f, 0.40f), P(0.26f, 1.00f), col);
}
void drawBlockFigure(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // muñeco de bloques genérico
  auto R = [&](float x0, float y0, float x1, float y1, ImU32 c) {
    dl->AddRectFilled(ImVec2(o.x + x0 * sz, o.y + y0 * sz), ImVec2(o.x + x1 * sz, o.y + y1 * sz), c);
  };
  R(0.34f, 0.04f, 0.66f, 0.36f, col);  // cabeza
  R(0.40f, 0.18f, 0.47f, 0.25f, IM_COL32(40, 40, 48, 255));  // ojos
  R(0.53f, 0.18f, 0.60f, 0.25f, IM_COL32(40, 40, 48, 255));
  R(0.34f, 0.39f, 0.66f, 0.70f, col);  // cuerpo
  R(0.19f, 0.39f, 0.31f, 0.68f, col);  // brazos
  R(0.69f, 0.39f, 0.81f, 0.68f, col);
  R(0.34f, 0.72f, 0.48f, 0.98f, col);  // piernas
  R(0.52f, 0.72f, 0.66f, 0.98f, col);
}
void drawCamera(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // cámara de fotos
  auto P = [&](float x, float y) { return ImVec2(o.x + x * sz, o.y + y * sz); };
  dl->AddRectFilled(P(0.30f, 0.18f), P(0.62f, 0.32f), col, sz * 0.04f);  // visor
  dl->AddRectFilled(P(0.04f, 0.28f), P(0.96f, 0.86f), col, sz * 0.10f);  // cuerpo
  dl->AddCircleFilled(P(0.50f, 0.57f), sz * 0.21f, IM_COL32(40, 40, 48, 255), 24);  // objetivo
  dl->AddCircleFilled(P(0.50f, 0.57f), sz * 0.12f, col, 24);
}
void drawFloppy(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // disquete de guardado
  auto P = [&](float x, float y) { return ImVec2(o.x + x * sz, o.y + y * sz); };
  dl->AddRectFilled(P(0.08f, 0.08f), P(0.92f, 0.92f), col, sz * 0.06f);
  dl->AddRectFilled(P(0.28f, 0.08f), P(0.72f, 0.42f), IM_COL32(40, 40, 48, 255));  // ventana
  dl->AddRectFilled(P(0.22f, 0.58f), P(0.78f, 0.92f), IM_COL32(40, 40, 48, 255));  // etiqueta
}
void drawPhiGrid(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // marco con la rejilla áurea
  auto P = [&](float x, float y) { return ImVec2(o.x + x * sz, o.y + y * sz); };
  const float t = std::max(1.0f, sz * 0.06f);
  dl->AddRect(P(0.14f, 0.22f), P(0.86f, 0.78f), col, 0.0f, 0, t);
  for (float f : {0.382f, 0.618f}) {
    const float x = 0.14f + 0.72f * f, y = 0.22f + 0.56f * f;
    dl->AddLine(P(x, 0.22f), P(x, 0.78f), col, t);
    dl->AddLine(P(0.14f, y), P(0.86f, y), col, t);
  }
}
void drawGamepad(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // mando de control
  auto P = [&](float x, float y) { return ImVec2(o.x + x * sz, o.y + y * sz); };
  dl->AddRectFilled(P(0.04f, 0.28f), P(0.96f, 0.78f), col, sz * 0.24f);  // cuerpo
  const ImU32 dark = IM_COL32(40, 40, 48, 255);
  dl->AddRectFilled(P(0.24f, 0.40f), P(0.36f, 0.66f), dark);  // cruceta vertical
  dl->AddRectFilled(P(0.17f, 0.47f), P(0.43f, 0.59f), dark);  // cruceta horizontal
  dl->AddCircleFilled(P(0.68f, 0.44f), sz * 0.07f, dark, 16);  // botones
  dl->AddCircleFilled(P(0.82f, 0.58f), sz * 0.07f, dark, 16);
}
void drawSpeakerBase(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // altavoz (cono)
  auto P = [&](float x, float y) { return ImVec2(o.x + x * sz, o.y + y * sz); };
  dl->AddRectFilled(P(0.10f, 0.40f), P(0.30f, 0.60f), col);  // imán
  dl->AddTriangleFilled(P(0.30f, 0.40f), P(0.30f, 0.60f), P(0.58f, 0.82f), col);  // cono
  dl->AddTriangleFilled(P(0.30f, 0.40f), P(0.58f, 0.18f), P(0.58f, 0.82f), col);
}
void drawSpeakerOn(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // altavoz con ondas
  drawSpeakerBase(dl, o, sz, col);
  const float t = std::max(1.0f, sz * 0.07f);
  dl->PathArcTo(ImVec2(o.x + 0.58f * sz, o.y + 0.50f * sz), sz * 0.20f, -0.9f, 0.9f, 12);
  dl->PathStroke(col, 0, t);
  dl->PathArcTo(ImVec2(o.x + 0.58f * sz, o.y + 0.50f * sz), sz * 0.34f, -0.9f, 0.9f, 12);
  dl->PathStroke(col, 0, t);
}
void drawSpeakerOff(ImDrawList* dl, ImVec2 o, float sz, ImU32 col) {  // altavoz silenciado (X)
  drawSpeakerBase(dl, o, sz, col);
  const float t = std::max(1.0f, sz * 0.08f);
  dl->AddLine(ImVec2(o.x + 0.66f * sz, o.y + 0.36f * sz), ImVec2(o.x + 0.90f * sz, o.y + 0.64f * sz), col, t);
  dl->AddLine(ImVec2(o.x + 0.90f * sz, o.y + 0.36f * sz), ImVec2(o.x + 0.66f * sz, o.y + 0.64f * sz), col, t);
}
// Botón cuadrado con un icono; devuelve si se pulsó
bool iconButton(const char* id, bool active, ImVec4 onColor, void (*draw)(ImDrawList*, ImVec2, float, ImU32)) {
  const float s = ImGui::GetFrameHeight() + 6.0f;
  ImGui::PushStyleColor(ImGuiCol_Button, active ? onColor : ImVec4(0.30f, 0.30f, 0.33f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(onColor.x + 0.1f, onColor.y + 0.1f, onColor.z + 0.1f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, onColor);
  const bool pressed = ImGui::Button(id, ImVec2(s, s));
  ImGui::PopStyleColor(3);
  const ImVec2 a = ImGui::GetItemRectMin();
  draw(ImGui::GetWindowDrawList(), a, s, IM_COL32(255, 255, 255, 240));
  return pressed;
}
}  // namespace

void App::setFastMode(bool on) {
  if (on == fast_.on) return;
  RenderSettings& s = settings_;
  constexpr float kScale = 0.5f;  // DLSS rendimiento: la mitad de resolución por eje
  constexpr int kSpp = 1, kBounces = 2, kCand = 4, kSpatial = 1;
  if (on) {
    fast_.renderScale = s.renderScale;
    fast_.samplesPerFrame = s.samplesPerFrame;
    fast_.maxBounces = s.maxBounces;
    fast_.restirCandidates = s.restirCandidates;
    fast_.restirSpatial = s.restirSpatial;
    fast_.dlssRR = s.dlssRR;
    s.renderScale = std::min(s.renderScale, kScale);
    s.samplesPerFrame = std::min(s.samplesPerFrame, kSpp);
    s.maxBounces = std::min(s.maxBounces, kBounces);
    s.restirCandidates = std::min(s.restirCandidates, kCand);
    s.restirSpatial = std::min(s.restirSpatial, kSpatial);
    s.dlssRR = true;  // sin DLSS disponible no hace nada (el estado del panel lo dice)
  } else {
    // Solo vuelve lo que sigue con el valor del modo rápido: lo que se cambió a mano se queda
    if (s.renderScale == std::min(fast_.renderScale, kScale)) s.renderScale = fast_.renderScale;
    if (s.samplesPerFrame == std::min(fast_.samplesPerFrame, kSpp)) s.samplesPerFrame = fast_.samplesPerFrame;
    if (s.maxBounces == std::min(fast_.maxBounces, kBounces)) s.maxBounces = fast_.maxBounces;
    if (s.restirCandidates == std::min(fast_.restirCandidates, kCand)) s.restirCandidates = fast_.restirCandidates;
    if (s.restirSpatial == std::min(fast_.restirSpatial, kSpatial)) s.restirSpatial = fast_.restirSpatial;
    if (s.dlssRR) s.dlssRR = fast_.dlssRR;
  }
  fast_.on = on;
  needReset_ = true;
}

void App::drawSavePanel() {
  if (!showSavePanel_) return;
  ImGui::SetNextWindowPos(ImVec2(8, 44), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(380, 0), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Guardar", &showSavePanel_, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::End();
    return;
  }
  ImGui::TextWrapped("El preset guarda la configuración global y las %zu tomas con sus overrides.", shots_.size());
  if (ImGui::Button("Guardar preset ahora")) requests_.savePreset = true;
  ImGui::SameLine();
  if (ImGui::Button("Guardar como...")) requests_.savePresetAs = true;
  ImGui::Checkbox("Guardado incremental", &incrementalSave_);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Al guardar sobre un preset ya guardado (Ctrl+S), escribe <nombre>_1.json,\n"
                      "<nombre>_2.json, ... en la misma carpeta, sin sobrescribir.\n"
                      "Desactivado: sobrescribe el mismo archivo.");
  ImGui::Checkbox("Autoguardado cada 5 minutos", &autosave_);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Escribe <nombre>_autosave_HH_MM.json junto al último preset manual\n"
                      "(o en %%APPDATA%%/mcrt/autosave/ si aún no guardaste ninguno).");
  if (!presetPath_.empty()) ImGui::TextDisabled("Último preset: %s", presetPath_.c_str());
  ImGui::End();
}

void App::drawHotkeysPanel() {
  if (!showHotkeys_) { rebinding_ = -1; return; }
  ImGui::SetNextWindowPos(ImVec2(8, 44), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(380, 0), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Atajos de teclado", &showHotkeys_,
                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::End();
    return;
  }
  ImGui::TextWrapped("Pulsa una acción y luego la tecla o combinación nueva (Esc cancela). "
                     "Se guardan en %%APPDATA%%/mcrt/hotkeys.json.");
  const char* labels[4] = {"Guardar preset", "Guardar toma", "Modo rápido (on/off)",
                           "Modo navegación Minecraft (on/off)"};
  for (int i = 0; i < 4; ++i) {
    ImGui::Text("%s", labels[i]);
    ImGui::SameLine(190);
    const std::string text = rebinding_ == i ? "pulsa una tecla..." : hotkeyText(i);
    if (ImGui::Button((text + "##hotkey" + std::to_string(i)).c_str(), ImVec2(150, 0)))
      rebinding_ = rebinding_ == i ? -1 : i;
  }
  if (ImGui::Button("Restablecer (Ctrl+S / R / F / Z)")) {
    hotkeys_ = {Hotkey{ImGuiKey_S, true}, Hotkey{ImGuiKey_R}, Hotkey{ImGuiKey_F}, Hotkey{ImGuiKey_Z}};
    rebinding_ = -1;
    saveHotkeys();
  }
  ImGui::TextDisabled("Encuadrar sigue en Inicio, el . del teclado numérico y su botón.");
  // Captura de la tecla nueva: cualquier tecla nombrada que no sea un modificador
  if (rebinding_ >= 0) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      rebinding_ = -1;
    } else {
      for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
        const ImGuiKey key = ImGuiKey(k);
        if (key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper) continue;  // modificadores
        if (!ImGui::IsKeyPressed(key, false)) continue;
        const ImGuiIO& io = ImGui::GetIO();
        Hotkey h{k, io.KeyCtrl, io.KeyShift, io.KeyAlt};
        for (int i = 0; i < 4; ++i)  // si otra acción tenía esa combinación, queda sin asignar
          if (i != rebinding_ && hotkeys_[size_t(i)].key == h.key && hotkeys_[size_t(i)].ctrl == h.ctrl &&
              hotkeys_[size_t(i)].shift == h.shift && hotkeys_[size_t(i)].alt == h.alt)
            hotkeys_[size_t(i)] = Hotkey{};
        hotkeys_[size_t(rebinding_)] = h;
        rebinding_ = -1;
        saveHotkeys();
        break;
      }
    }
  }
  ImGui::End();
}

void App::drawAiButtonAndPanel() {
  // Botones arriba a la izquierda (siempre visibles, también con el panel oculto): IA, modo rápido,
  // modo Minecraft y tomas de cámara
  ImGui::SetNextWindowPos(ImVec2(8, 8));
  ImGui::SetNextWindowBgAlpha(0.75f);
  ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
  if (ImGui::Begin("##ia", nullptr, fl)) {
    const bool on = mcp_ && mcp_->running();
    if (iconButton("##iaBtn", on, ImVec4(0.20f, 0.45f, 0.85f, 1.0f), [](ImDrawList* dl, ImVec2 a, float s, ImU32 col) {
          drawSparkle(dl, ImVec2(a.x + s * 0.5f, a.y + s * 0.5f), s * 0.36f, col);
        }))
      showAiPanel_ = !showAiPanel_;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Controlar mcrt con agentes de IA (MCP)\n%s", mcpStatus_.c_str());
    ImGui::SameLine();
    if (iconButton("##fastBtn", fast_.on, ImVec4(0.85f, 0.55f, 0.10f, 1.0f), [](ImDrawList* dl, ImVec2 a, float s, ImU32 col) {
          drawBolt(dl, ImVec2(a.x + s * 0.18f, a.y + s * 0.16f), s * 0.68f, col);
        }))
      setFastMode(!fast_.on);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Modo rápido %s: vista previa fluida para buscar encuadres.\n"
                        "Resolución interna 0.5x (DLSS-RR en rendimiento), 1 muestra por frame, 2 rebotes\n"
                        "y ReSTIR ligero. Al apagarlo vuelven tus ajustes; exportar PNG lo apaga.%s",
                        fast_.on ? "(activo)" : "(apagado)",
                        dlss_.available() ? "" : "\nDLSS-RR no está disponible: sin él la imagen se ve más pixelada.");
    ImGui::SameLine();
    if (iconButton("##mcBtn", walk_.active && walk_.minecraft, ImVec4(0.25f, 0.60f, 0.25f, 1.0f),
                   [](ImDrawList* dl, ImVec2 a, float s, ImU32 col) {
                     drawBlockFigure(dl, ImVec2(a.x + s * 0.18f, a.y + s * 0.14f), s * 0.64f, col);
                   }) &&
        tracer_.hasScene())
      setWalk(true, false, true);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Navegar como en Minecraft: captura el ratón. Empieza volando sin colisiones\n"
                        "(Espacio sube, Shift baja); doble Espacio para caminar con gravedad y colisiones\n"
                        "(Espacio salta, Shift se agacha, en el océano se nada). WASD moverse, Ctrl esprintar,\n"
                        "rueda velocidad. Esc o Win para salir.");
    ImGui::SameLine();
    if (iconButton("##shotBtn", showShots_, ImVec4(0.55f, 0.30f, 0.75f, 1.0f), [](ImDrawList* dl, ImVec2 a, float s, ImU32 col) {
          drawCamera(dl, ImVec2(a.x + s * 0.16f, a.y + s * 0.16f), s * 0.68f, col);
        }))
      showShots_ = !showShots_;
    if (ImGui::IsItemHovered()) {
      const std::string name = activeShot_ >= 0 && activeShot_ < int(shots_.size()) ? shots_[size_t(activeShot_)].name : "";
      ImGui::SetTooltip("Tomas de cámara: guarda hasta %zu posiciones y ángulos, cada una con su\n"
                        "propio override de los ajustes sobre la configuración global.%s%s",
                        kMaxShots, name.empty() ? "" : "\nActiva: ", name.c_str());
    }
    ImGui::SameLine();
    if (iconButton("##guideBtn", showComposition_, ImVec4(0.85f, 0.45f, 0.10f, 1.0f), drawPhiGrid))
      showComposition_ = !showComposition_;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Guías de composición %s: rejilla áurea (phi, 38,2 %% y 61,8 %%) y recorte 1:1\n"
                        "sobre el visor. Solo se ven aquí: no salen en las capturas ni en los PNG.",
                        showComposition_ ? "(visibles)" : "(ocultas)");
    ImGui::SameLine();
    if (iconButton("##saveBtn", showSavePanel_, ImVec4(0.20f, 0.55f, 0.45f, 1.0f), drawFloppy))
      showSavePanel_ = !showSavePanel_;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Guardar preset (ajustes + tomas con sus overrides).\nAutoguardado cada 5 minutos: %s",
                        autosave_ ? "activo" : "desactivado");
    ImGui::SameLine();
    if (iconButton("##hotkeysBtn", showHotkeys_, ImVec4(0.35f, 0.45f, 0.75f, 1.0f), [](ImDrawList* dl, ImVec2 a, float s, ImU32 col) {
          drawGamepad(dl, ImVec2(a.x + s * 0.12f, a.y + s * 0.18f), s * 0.76f, col);
        }))
      showHotkeys_ = !showHotkeys_;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Atajos de teclado: guardar preset (%s), guardar toma (%s),\nmodo rápido (%s), navegación Minecraft (%s). Pulsa para cambiarlos.",
                        hotkeyText(0).c_str(), hotkeyText(1).c_str(), hotkeyText(2).c_str(),
                        hotkeyText(3).c_str());
    ImGui::SameLine();
    if (iconButton("##soundBtn", uiSounds_, ImVec4(0.75f, 0.60f, 0.20f, 1.0f),
                   uiSounds_ ? drawSpeakerOn : drawSpeakerOff)) {
      uiSounds_ = !uiSounds_;
      saveUiSounds();
      if (!uiSounds_) stopUiSounds();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Sonidos de la interfaz %s: obturador al guardar una toma, escritura al\n"
                        "guardar un preset a mano (el autoguardado no suena). Pulsa para %s.",
                        uiSounds_ ? "(activos)" : "(silenciados)", uiSounds_ ? "silenciar" : "activar");
  }
  ImGui::End();
  if (showComposition_) drawCompositionOverlay();
  drawSavePanel();
  drawHotkeysPanel();
  if (!showAiPanel_) return;

  ImGui::SetNextWindowPos(ImVec2(8, 44), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(640, 620), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Agentes de IA (MCP)", &showAiPanel_, ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::End();
    return;
  }
  bool enabled = mcpEnabled_;
  if (ImGui::Checkbox("Servidor MCP activo", &enabled)) {
    mcpEnabled_ = enabled;
    startMcp();
  }
  ImGui::SameLine();
  bool on = mcp_ && mcp_->running();
  ImGui::TextColored(on ? ImVec4(0.4f, 0.9f, 0.4f, 1) : ImVec4(0.9f, 0.5f, 0.3f, 1), "%s", mcpStatus_.c_str());
  if (on) {
    std::string client = mcp_->lastClient();
    ImGui::TextDisabled("Peticiones: %llu%s%s", static_cast<unsigned long long>(mcp_->requestCount()),
                        client.empty() ? "" : "   último cliente: ", client.c_str());
  }
  ImGui::TextWrapped("Copia el prompt y pégalo en tu agente (ChatGPT/LLM local, Claude, Codex...). Incluye la "
                     "configuración para conectarlo y cómo usar las herramientas; añade tu petición al final.");

  const std::string prompt = agentPrompt();
  if (ImGui::Button("Copiar prompt")) ImGui::SetClipboardText(prompt.c_str());
  ImGui::SameLine();
  if (ImGui::Button("Copiar config (stdio)")) ImGui::SetClipboardText(mcpClientConfig(true).c_str());
  ImGui::SameLine();
  if (ImGui::Button("Copiar config (URL)")) ImGui::SetClipboardText(mcpClientConfig(false).c_str());
  if (ImGui::BeginChild("##prompt", ImVec2(-1, -1), ImGuiChildFlags_Borders)) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(prompt.c_str());
    ImGui::PopTextWrapPos();
  }
  ImGui::EndChild();
  ImGui::End();
}

}  // namespace mcrt
