#pragma once
// Todos los ajustes ajustables desde la UI. Se guardan/cargan como presets JSON.
#include <glm/glm.hpp>

#include <cstdint>
#include <string>

namespace mcrt {

enum class Tonemapper : int { Linear = 0, ACES = 1, HDRCurve = 2, Reinhard = 3, AgXPunchy = 4, ACES2 = 5 };
constexpr int kTonemapperCount = 6;

// Dithering al cuantizar a 8 bits el PNG/JPG final (rompe el banding de cielos y niebla).
// Solo PNG/JPG: PSD (32 bits) y EXR (half) guardan flotante, ahí no hay cuantización que ditherear.
enum class ExportDither : int { None = 0, BlueNoise512 = 1, FloydSteinberg = 2, BlueNoiseFloyd = 3 };
constexpr int kExportDitherCount = 4;

struct RenderSettings {
  // --- Sol y cielo (reinician la acumulación) ---
  float     timeOfDay = 10.5f;     // horas 0-24
  float     sunAzimuth = 140.0f;   // grados desde el norte (-Z) hacia el este (+X)
  bool      sunColorByTime = true; // tiñe el sol/cielo según la altura (amanecer/atardecer)
  glm::vec3 sunColor{1.0f, 0.96f, 0.9f};
  float     sunIntensity = 3.2f;
  float     sunSize = 0.53f;       // diámetro angular en grados
  float     skyIntensity = 1.0f;
  glm::vec3 skyZenith{0.20f, 0.38f, 0.85f};
  glm::vec3 skyHorizon{0.72f, 0.82f, 0.95f};
  glm::vec3 groundColor{0.30f, 0.31f, 0.33f};
  bool      skyEnabled = true;

  // --- HDRI (iluminación por mapa de entorno) ---
  bool        useHdri = true;
  std::string hdri = "quarry_01_1k.hdr";  // nombre de un HDRI incluido (carpeta hdri/) o ruta a un .hdr
  float       hdriRotation = 0.0f; // grados
  float       hdriIntensity = 3.92f;
  bool        hdriVisible = false; // se ve de fondo (por defecto solo ilumina; la cámara ve el cielo procedural)
  bool        hdriKeepSun = false; // sumar el sol procedural al HDRI

  // --- Niebla ---
  bool      fogEnabled = true;
  float     fogDensity = 0.02f;
  glm::vec3 fogColor{0.85f, 0.88f, 0.95f};
  float     fogAnisotropy = 0.3f;  // dispersión hacia delante (Henyey-Greenstein g): rayos brillantes mirando al sol
  float     fogFalloff = 8.0f;    // bloques en los que la densidad cae a 1/e al subir (0 = homogénea)
  float     fogBaseY = 62.9f;      // altura donde la densidad es fogDensity (fitFogToScene la ajusta a la escena)
  float     fogSunScale = 5.0f;    // intensidad de los rayos de luz (multiplica la luz del sol dispersada)
  float     fogPatchiness = 0.8f;  // irregularidad: bancos y jirones de niebla en vez de una capa uniforme (0-1)
  float     fogHaze = 0.05f;       // neblina: cuánto tapa la niebla el paisaje y cuánta luz del cielo recibe (0 = solo rayos)

  // --- Nubes estilizadas (celdas como las de Minecraft con aristas redondeadas, estilo Rethinking Voxels) ---
  bool      clouds = true;
  float     cloudHeight = 192.0f;    // Y de la base (fitCloudsToScene la ajusta a la escena)
  float     cloudThickness = 6.0f;   // grosor en bloques
  float     cloudCellSize = 12.0f;   // lado de cada celda en bloques (Minecraft: 12)
  float     cloudCoverage = 0.4f;    // fracción del cielo con nubes (0-1)
  float     cloudRoundness = 1.0f;   // 0 = cajas de aristas vivas, 1 = muy redondeadas
  float     cloudShadows = 0.6f;     // fuerza de su sombra sobre el terreno (0-1)

  // --- Mundo esférico (petit planet): la vista se curva alrededor del centro de la escena ---
  bool      curvedWorld = true;
  float     planetRadius = 362.0f;   // radio de curvatura en bloques (más pequeño = planeta más pequeño)

  // --- Texture pack (ResourcePack.h): cambiar de pack recarga la escena; lo demás solo el shader ---
  std::string texturePack;          // "" = texturas vanilla de mcschemora; ruta a un .zip o carpeta
  int         packMaxRes = 128;     // texels por bloque máximos en el atlas HD (16-256)
  float       pbrNormalStrength = 1.0f;  // relieve del normal map LabPBR (0 = plano)
  bool        pbrSpecular = true;   // reflejos, metales y rugosidad del mapa _s
  float       pbrEmission = 1.0f;   // emisión del canal alfa de _s (0 = apagada)
  float       pbrAo = 1.0f;         // oclusión ambiental del canal azul de _n (0 = sin AO)

  // --- Integrador ---
  int   maxBounces = 8;            // 1-8
  int   samplesPerFrame = 10;
  int   maxSamples = 4096;         // 0 = sin límite
  float renderScale = 1.0f;        // resolución interna relativa a la ventana
  bool  emissivesEnabled = true;
  float emissiveScale = 1.0f;
  bool  waterReflective = true;
  bool  pixelLighting = true;    // sombras y luz por texel de 1/16 de bloque (pixel art)
  float edgeHighlight = 1.36f;     // bordes iluminados (estilo Dungeons): brillo extra del canto, 0 = no, 0-2
  int   edgeWidth = 8;            // grosor del borde en píxeles de pantalla (1-8)

  // --- Agua (shader de agua: olas, Fresnel, refracción, absorción y dispersión en el volumen) ---
  // Valores por defecto = estilo Cozy (applyWaterStyle pone los de cada estilo)
  int       waterStyle = 1;         // 0 realista, 1 cozy/anime (cáusticas celulares y destellos en estrella)
  glm::vec3 waterColor{0.05f, 0.50f, 0.85f};  // transmitancia (lineal) tras recorrer 'waterClarity' bloques
  float     waterClarity = 13.9f;    // bloques: distancia a la que el agua toma su color
  float     waterTurbidity = 1.6f;  // dispersión en el volumen (0 = agua cristalina, sin color propio)
  float     waveStrength = 0.35f;   // pendiente de las olas (0 = espejo)
  float     waveScale = 2.8f;       // longitud de la ola dominante en bloques
  float     waterFoam = 0.71f;       // espuma en las orillas (0 = sin espuma)
  float     waterSparkles = 0.0f;   // destellos en estrella (solo estilo cozy)
  float     waterCaustics = 1.38f;   // intensidad de las cáusticas
  float     waterWhitecaps = 0.93f;  // espuma en las crestas de las olas (océano)
  float     waterShore = 0.6f;      // franja clara donde el agua es poco profunda
  float     waterFalls = 0.7f;      // vetas y espuma en cascadas y agua inclinada
  bool      waterPixelArt = true;   // agua en píxeles de 1/16 de bloque (como las texturas)
  bool      ocean = true;           // plano de agua infinito (fitOceanToScene lo pone a la altura de la escena)
  float     oceanY = 62.9f;         // altura de su superficie (Y de la escena)

  // --- Iluminación avanzada ---
  bool  sharc = true;             // caché de radiancia SHaRC (luz indirecta con rebotes "infinitos")
  float sharcSceneScale = 20.0f;  // 1/tamaño de vóxel: a 30 bloques de la cámara, vóxel ~ 0.8 bloques
  int   sharcAccumFrames = 32;    // ventana de acumulación temporal de la caché
  bool  restir = true;            // ReSTIR DI para luces emisivas
  int   restirCandidates = 16;    // candidatos iniciales por píxel
  int   restirSpatial = 4;        // vecinos del reuso espacial (0 = sin reuso espacial)
  bool  restirTemporal = true;    // reuso temporal (frame anterior)

  // --- Denoisers ---
  bool  dlssRR = true;
  int   dlssPreset = 6;           // modelo de RR: 6 = F (DLSS 4.5), 5 = E, 4 = D, 0 = el del driver
  bool  optixDenoiser = true;
  int   optixEveryNFrames = 4;

  // --- Cámara: lente como la de Blender (1 bloque = 1 m, sensor full frame de 24 mm de alto) ---
  float     fov = 60.0f;              // campo de visión vertical (grados): la focal en mm sale de aquí
  bool      dof = false;              // profundidad de campo (apagada: cámara estenopeica, todo nítido)
  float     fStop = 0.05f;            // radio de lente = focal / (2 f-stop)
  int       blades = 0;               // aspas del diafragma: 0 = redondo, 3-16 = polígono
  float     bladeRotation = 0.0f;     // grados
  float     apertureRatio = 1.0f;     // anamórfico: > 1 = bokeh más alto que ancho
  bool      dofRecompose = false;   // recomposición post render: con pases + DOF traza dos veces (doble
                                    // tiempo) para pases nítidos + capa "DOF final" con slider de opacidad.
                                    // Apagado: un solo trace físico, pases con el DOF horneado y capa dof
                                    // (máscara, gratis desde la profundidad) sin capa slider. PARA CLAUDE:
                                    // Bryan lo pidió el 2026-12-21 al ver que el render tardaba el doble.
  float     clipStart = 0.0f;         // bloques: los rayos de cámara empiezan aquí (ver a través de lo cercano)
  float     clipEnd = 100000.0f;      // bloques: más allá, la cámara no ve geometría (>= 1e5 = sin límite)
  int       focusMode = 0;            // 0 = distancia fija, 1 = punto del mundo (la distancia lo sigue)
  glm::vec3 focusPoint{0.0f};
  float     focusDistance = 20.0f;    // en modo punto se recalcula cada frame
  float     moveSpeed = 1.0f;
  float focalLengthMm() const;        // a partir de fov
  void  setFocalLengthMm(float mm);
  float lensRadius() const;           // bloques; 0 sin profundidad de campo

  // --- Post (no reinician la acumulación) ---
  float      exposure = 0.55f;    // EV (+0.55 con ACES 2.0: misma luma media que la curva HDR a 0 EV en demo_house)
  float      contrast = 1.0f;
  float      saturation = 1.0f;
  float      vibrance = 0.15f;
  float      gamma = 2.2f;
  Tonemapper tonemapper = Tonemapper::ACES2;  // tono de la lava preservado (+1.3°), sol a blanco limpio
  float      hdrPeak = 16.0f;
  float      hdrShoulder = 0.97f;
  float      hdrContrast = 1.35f;
  float      warmth = 1.0f;          // calidez: tono de atardecer (0 = neutro, 1 = como a las 17:30)
  // Bloom dual-Kawase en HDR (antes del tonemapping)
  bool       bloom = true;
  // Calibrado en demo_house y forest2: una cara al sol vale 0.2-0.5 en HDR, la sombra 0.06-0.1, el
  // cielo ~0.9, la lava ~5. Contraste local > 1 hace que brillen cantos y bordes al sol y no el cielo
  // ni el agua lisa. Valores por defecto: los que el usuario ajustó a ojo en demo_house con ACES 2.0.
  float      bloomIntensity = 1.9f;   // cuánto se suma el halo
  float      bloomThreshold = 0.07f;  // brillo (ya expuesto) a partir del que algo brilla
  float      bloomRadius = 0.7f;      // 0-1: halo pegado al objeto -> halo muy ancho
  float      bloomLocalContrast = 2.05f; // brilla solo lo que supera k veces su entorno (0 = umbral absoluto)

  // --- Exportación ---
  int exportWidth = 1920, exportHeight = 1080, exportSamples = 512;
  bool exportMetadata = true;  // ajustes dentro del PNG (arrastrarlo a mcrt restaura el render)
  bool exportPasses = true;    // PSD de 32 bits con los pases de luz junto al PNG
  bool exportShotName = false; // nombre de la toma quemado en una esquina del PNG/JPG (preselección)
  ExportDither exportDither = ExportDither::BlueNoise512;  // dithering 8 bits del PNG/JPG final

  // --- Conversión ---
  bool        offlineConversion = false;

  // Hash de los ajustes que afectan al path tracing (si cambia -> reiniciar acumulación)
  uint64_t renderHash() const;
};

// Pone los valores de agua de un estilo (0 realista, 1 cozy); no toca el océano
void applyWaterStyle(RenderSettings& s, int style);

bool saveSettingsJson(const RenderSettings& s, const std::string& path, std::string& error);
bool loadSettingsJson(RenderSettings& s, const std::string& path, std::string& error);
// Mismo formato que los presets, como texto (lo usa el servidor MCP). Aplicar acepta JSON parcial.
std::string settingsToJsonText(const RenderSettings& s, int indent = -1);
bool applySettingsJsonText(RenderSettings& s, const std::string& text, std::string& error);
// Si el océano está activo y su altura queda fuera de la escena [minY, maxY], la ajusta: Y 62.9 (el mar
// de Minecraft) si la escena llega ahí, si no 1.9 bloques sobre su base. Devuelve true si la cambió.
bool fitOceanToScene(RenderSettings& s, float minY, float maxY);
// Altura por debajo de la que la cámara no debe quedar al encuadrar (el océano, si está activo)
inline float cameraFloorY(const RenderSettings& s) { return s.ocean ? s.oceanY : -1e30f; }
// Igual para la altura base de la niebla; true si la cambió
bool fitFogToScene(RenderSettings& s, float minY, float maxY);
// Nubes: si su base corta la escena (< alto + 8) o queda más de 120 bloques por encima, la pone 50 sobre
// lo más alto; true si la cambió (en un mundo con montañas hasta Y ~100 quedan en 192, como en Minecraft)
bool fitCloudsToScene(RenderSettings& s, float minY, float maxY);
void clampSettings(RenderSettings& s);  // límites seguros para valores que no vienen de la UI

// Sol a partir de la hora: dirección (hacia el sol) e irradiancia/colores de cielo resultantes.
struct SunSky {
  glm::vec3 sunDir;
  glm::vec3 sunIrradiance;
  glm::vec3 zenith, horizon, ground;
};
SunSky computeSunSky(const RenderSettings& s);

}  // namespace mcrt
