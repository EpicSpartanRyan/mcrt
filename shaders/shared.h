// Estructuras compartidas entre C++ y GLSL. Todo con layout std430/std140 compatible:
// vec3 siempre seguido de un escalar de 4 bytes, vec4/mat4 alineados a 16.
#ifndef MCRT_SHARED_H
#define MCRT_SHARED_H

#ifdef __cplusplus
#include <cstdint>
#include <glm/glm.hpp>
namespace gpu {
using vec2  = glm::vec2;
using vec3  = glm::vec3;
using vec4  = glm::vec4;
using mat4  = glm::mat4;
using uvec2 = glm::uvec2;
using uvec4 = glm::uvec4;
using ivec2 = glm::ivec2;
using uint  = uint32_t;
#endif

// Tipos de material (Material::type)
#define MAT_OPAQUE 0u  // difuso opaco
#define MAT_CUTOUT 1u  // alpha test (hojas, plantas, cristal claro)
#define MAT_GLASS  2u  // translúcido fino (cristal tintado, hielo, slime)
#define MAT_WATER  3u  // dieléctrico con refracción y absorción

// Emisión (Material::emitMode)
#define EMIT_NONE   0u
#define EMIT_FULL   1u  // todo el bloque emite (glowstone, lava, sea lantern)
#define EMIT_MASKED 2u  // solo los texels brillantes (linternas, antorchas)

// FrameUniforms::flags
#define FLAG_SKY          1u
#define FLAG_EMISSIVES    2u
#define FLAG_WATER_REFL   4u
#define FLAG_FOG          8u
#define FLAG_ACCUMULATE   16u  // false en modo DLSS-RR (señal por frame, sin acumular)
#define FLAG_JITTER       32u
#define FLAG_ENV_HDRI     64u   // iluminación por HDRI en lugar del cielo procedural
#define FLAG_ENV_VISIBLE  128u  // el HDRI se ve de fondo (si no, cielo procedural para la cámara)
#define FLAG_ENV_SUN      256u  // con HDRI, el sol procedural también ilumina
#define FLAG_SHARC        512u  // usar la caché de radiancia SHaRC (solo pathtrace_sharc)
#define FLAG_RESTIR       1024u // ReSTIR DI para luces emisivas en el primer vértice
#define FLAG_RESTIR_HISTORY 2048u // hay reservorios del frame anterior válidos (reuso temporal)
#define FLAG_OCEAN        4096u // plano de agua infinito a la altura waterWaves.z
#define FLAG_PIXEL_LIGHT  8192u // luz y sombras por texel de 1/16 (pixel art)
#define FLAG_CLOUDS       16384u // nubes estilizadas (capa de celdas con aristas redondeadas)
#define FLAG_CURVE        32768u // mundo esférico: los rayos de cámara se curvan (petit planet)

#define MAX_TEXTURES 256   // un atlas por baldosa de mundo (se comparten si son idénticos)

// Vértice en CPU (cargador, greedy meshing) y ya decodificado en el shader.
// Sin normal: el cargador ordena cada triángulo para que su winding dé la normal del GLB.
struct Vertex {
  vec3  pos;
  uint  uv;          // UV del atlas como unorm16x2
};

// Vértice en la GPU: 12 bytes (con decenas de millones de triángulos los vértices son lo que más VRAM
// ocupa). Posición en enteros de FrameUniforms::posScale (1/512 de bloque si la escena cabe):
// p0 = x (22 bits con signo) | bits 0-9 de y << 22; p1 = z (22 bits con signo) | bits 10-19 de y << 22.
// El BLAS se construye con las mismas posiciones decodificadas (VertexPacking.h).
struct PackedVertex {
  uint  p0;
  uint  p1;
  uint  uv;
};

// triMaterial[t] = índice de material (16 bits bajos) | pdf de luz por área en bfloat16 (16 altos)
#define TRI_MATERIAL_MASK 0xFFFFu

struct Material {
  vec4  baseColor;   // factor lineal (incluye tinte de bioma) * alpha
  vec3  emission;    // radiancia multiplicadora (0 si no emite)
  uint  emitMode;
  uint  texture;     // índice en el array de texturas
  uint  type;        // MAT_*
  float alphaCutoff;
  float ior;
  // Texture pack LabPBR (ResourcePack.cpp): mapas del atlas HD con las mismas UV que 'texture'
  uint  normalTex;   // _n: normal DirectX (rg), AO (b), altura (a)
  uint  specTex;     // _s: suavidad (r), F0/metal (g), porosidad/SSS (b), emisión (a)
  uint  pbr;         // 1 = el material tiene esos mapas
  uint  matPad;
};

struct LightTri {    // triángulo emisivo para next-event estimation
  uint  tri;         // índice global del triángulo
  float cdf;         // CDF acumulada por potencia (último = 1)
  float pdfSelect;   // probabilidad de elegir este triángulo
  float area;
};

struct FrameUniforms {
  mat4  viewInverse;
  mat4  projInverse;
  mat4  viewProj;
  mat4  prevViewProj;
  vec4  camPos;       // xyz, w = radio de lente (DOF)
  vec4  sunDir;       // xyz hacia el sol, w = cos(radio angular)
  vec4  sunRadiance;  // rgb = irradiancia del sol (color*intensidad), w = ángulo sólido del disco
  vec4  skyZenith;    // rgb * intensidad del cielo
  vec4  skyHorizon;   // rgb * intensidad del cielo
  vec4  groundColor;  // rgb
  vec4  fog;          // rgb = albedo del medio, w = densidad
  vec4  params;       // x = distancia de enfoque, y = escala emisiva, z = intensidad de cielo, w = clip end (bloques)
  vec2  jitter;       // en píxeles
  uvec2 renderSize;
  uint  frameIndex;
  uint  accumulated;  // muestras ya acumuladas antes de este frame
  uint  samplesPerFrame;
  uint  maxBounces;
  uint  lightCount;
  uint  flags;
  uint  instanceCount; // instancias del TLAS (un BLAS por bloque de triángulos)
  float posScale;     // tamaño de la unidad de PackedVertex en bloques (1/2^k)
  vec4  envParams;    // HDRI: x = rotación (rad), y = intensidad, z = ancho, w = alto de la distribución
  // SHaRC (caché de radiancia): direcciones de buffer como (lo, hi)
  vec4  sharcParams;  // x = escala de escena (1/tamaño de vóxel), y = escala de radiancia, z = frames de acumulación, w = frames sin muestras antes de desalojar
  uvec4 sharcAddr0;   // xy = entradas hash, zw = acumulación
  uvec4 sharcAddr1;   // xy = resueltos, z = capacidad
  vec4  prevCamPos;   // cámara del frame anterior
  // ReSTIR DI
  uvec4 restirAddr0;  // xy = reservorios iniciales, zw = tras reuso temporal
  uvec4 restirAddr1;  // xy = finales (este frame), zw = finales del frame anterior
  uvec4 restirAddr2;  // xy = superficie primaria (este frame), zw = (frame anterior)
  uvec4 restirParams; // x = candidatos iniciales, y = vecinos espaciales, z = límite de M temporal, w = radio espacial (px)
  uvec4 sceneAddr;    // xy = primer triángulo global de cada instancia del TLAS (uint[])
  // Agua: medio con absorción y dispersión (coeficientes por bloque) y olas procedurales
  vec4  waterMedium;  // rgb = coeficiente de absorción, w = coeficiente de dispersión (gris)
  vec4  waterWaves;   // x = pendiente de las olas, y = longitud de la ola dominante, z = Y del océano, w = IOR
  vec4  waterStyle;   // x = estilo (0 realista, 1 cozy), y = espuma, z = destellos, w = cáusticas
  vec4  waterExtra;   // x = crestas de espuma, y = orilla clara, z = cascadas, w = pixel art (1/0)
  vec4  waterExtraColor; // rgb = color del agua elegido (para las capas claras estilizadas)
  vec4  styleParams;  // x = bordes iluminados (brillo extra), y = desplazamiento de los vecinos (px de render), zw = libres
  vec4  fogParams;    // x = anisotropía (HG g), y = caída con la altura (bloques, 0 = homogénea), z = Y base, w = intensidad de los rayos
  vec4  fogParams2;   // x = neblina (0-1: cuánto tapa la niebla y cuánta luz del cielo recibe), y = irregularidad (0-1), zw = libres
  vec4  cloudParams;  // x = Y de la base, y = grosor (bloques), z = tamaño de celda (bloques), w = cobertura (0-1)
  vec4  cloudParams2; // x = redondez (0-1), y = fuerza de su sombra (0-1), zw = libres
  vec4  curveParams;  // mundo esférico: xy = centro (x, z), z = 1/(2R), w = Y por encima de la que solo hay cielo
  vec4  pbrParams;    // LabPBR: x = fuerza del normal map, y = emisión del pack, z = AO, w = especular (1/0)
  vec4  lensParams;   // x = aspas (0 = redondo), y = rotación (rad), z = ratio anamórfico, w = clip start (bloques)
  uvec4 probeAddr;    // sonda de distancias: xy = buffer (dirección), z = nº de puntos (solo la usa probe.comp)
  uvec4 passAddr;     // pases de render (exportación): xy = buffer (dirección), z = nº de píxeles (0 = sin pases)
};

// Pases de luz de la exportación (PSD): orden del buffer y de las capas, de abajo arriba
#define PASS_DIFF_DIR   0
#define PASS_DIFF_IND   1
#define PASS_GLOSS_DIR  2
#define PASS_GLOSS_IND  3
#define PASS_TRANS_DIR  4
#define PASS_TRANS_IND  5
#define PASS_VOLUME     6
#define PASS_CLOUDS     7
#define PASS_EMIT       8
#define PASS_ENV        9
#define PASS_COUNT      10

struct PostParams {   // push constants del pase de post
  float exposure;     // EV
  float contrast;
  float saturation;
  float vibrance;
  float gamma;
  uint  tonemapper;   // 0 lineal, 1 ACES 1.0 fitted, 2 curva HDR (Lottes), 3 Reinhard, 4 AgX Punchy, 5 ACES 2.0 (aprox.)
  float hdrPeak;      // blanco/peak de la curva
  float hdrShoulder;  // hombro de la curva HDR
  float hdrContrast;  // contraste de la curva HDR
  float inputScale;   // 1/N para la imagen acumulada
  uint  outWidth;
  uint  outHeight;
  float bloomIntensity; // 0 = sin bloom (la cadena no se graba)
  float warmth;         // tono cálido de atardecer (0 = neutro, 1 = como la luz de las 17:30)
  float sdrWhiteScale;  // solo preview: nivel de blanco SDR de Windows / 180 nits (neutro a slider 25%) (1 = neutro, exportacion)
  float postPad1;
};

#define BLOOM_LEVELS 7     // niveles de la cadena dual-Kawase: 1/2 ... 1/128 de la salida
#define BLOOM_PREFILTER 0u // entrada HDR -> nivel 0 (umbral suave + promedio de Karis)
#define BLOOM_DOWN 1u      // nivel i -> i+1 (5 muestras)
#define BLOOM_UP 2u        // nivel i+1 -> i (8 muestras, mezclado con el nivel i según el radio)
#define BLOOM_RAW 3u       // entrada HDR -> nivel 0 sin umbral: primera pasada para la media local
#define BLOOM_MEAN_LEVEL 3 // nivel de la pasada sin umbral que da la media local (1/16 de la salida)

struct BloomParams {  // push constants de bloom.comp
  vec2  srcTexel;     // 1/tamaño de la fuente
  vec2  dstTexel;     // 1/tamaño del destino
  uvec2 dstSize;
  uint  mode;         // BLOOM_PREFILTER / DOWN / UP
  float inputScale;   // como PostParams.inputScale (solo prefiltro)
  float exposure;     // EV (solo prefiltro): el umbral se mide en la imagen ya expuesta
  float threshold;    // brillo a partir del que algo brilla
  float knee;         // ancho de la transición suave del umbral
  float radius;       // 0-1: cuánto pesan los niveles grandes (halo más ancho)
  float localContrast;// 0 = umbral absoluto; >0: además hay que superar k veces la media del entorno
};

#ifdef __cplusplus
}  // namespace gpu
#endif
#endif
