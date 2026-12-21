// Path tracer progresivo con ray query (VK_KHR_ray_query -> RT cores en GPUs RTX).
// Código común de todos los pases de trazado; cada .comp define su modo antes de incluirlo:
//   pathtrace.comp        render (un hilo por píxel, acumula suma+conteo en 'accumImg')
//   pathtrace_sharc.comp  render + consulta de la caché de radiancia SHaRC (SHARC_QUERY)
//   sharc_update.comp     rellena la caché SHaRC con caminos dispersos (SHARC_UPDATE)
//   sharc_resolve.comp    combina la caché de este frame con la de los anteriores
//   restir_*.comp         ReSTIR DI para luces emisivas (inicial, temporal, espacial)
#extension GL_EXT_ray_query : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
#extension GL_EXT_control_flow_attributes : enable

#ifndef SHARC_UPDATE
#define SHARC_UPDATE 0
#endif
#ifndef SHARC_QUERY
#define SHARC_QUERY 0
#endif
#if SHARC_UPDATE || SHARC_QUERY || defined(SHARC_RESOLVE)
#define USE_SHARC 1
// SHaRC (NVIDIA RTX Global Illumination SDK), GLSL. Cabeceras descargadas en el configure.
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#extension GL_EXT_shader_atomic_int64 : require
#extension GL_EXT_shader_16bit_storage : require
#extension GL_EXT_control_flow_attributes : require
#else
#define USE_SHARC 0
#endif

#include "shared.h"
#include "common.glsl"

#if USE_SHARC
#define SHARC_ENABLE_GLSL 1
#define SHARC_ENABLE_64_BIT_ATOMICS 1
#define SHARC_SEPARATE_EMISSIVE 1   // la emisión se suma aparte, con su peso MIS
#include "SharcGlsl.h"
#include "SharcCommon.h"
#endif

layout(set = 0, binding = 0) uniform accelerationStructureEXT tlas;
layout(set = 0, binding = 1, std430) readonly buffer Vertices  { PackedVertex vertices[]; };
layout(set = 0, binding = 2, std430) readonly buffer Indices   { uint indices[]; };
layout(set = 0, binding = 3, std430) readonly buffer TriMat    { uint triMaterial[]; };
layout(set = 0, binding = 4, std430) readonly buffer Materials { Material materials[]; };
layout(set = 0, binding = 5, std430) readonly buffer Lights    { LightTri lights[]; };
layout(set = 0, binding = 7) uniform sampler2D textures[MAX_TEXTURES];
layout(set = 0, binding = 8, std140) uniform Frame { FrameUniforms fu; };
// El trazado principal se lanza por franjas de filas (la UI no espera al frame entero): fila inicial
layout(push_constant) uniform TraceSlice { uint sliceRow0; };
uvec2 gPix = uvec2(0u);  // píxel de este hilo (cada main lo fija; con franjas no es gl_GlobalInvocationID)
layout(set = 0, binding = 9,  rgba32f) uniform image2D accumImg;     // suma rgb, a = nº muestras
layout(set = 0, binding = 10, rgba16f) uniform image2D colorImg;     // promedio del frame (entrada DLSS)
layout(set = 0, binding = 11, rgba16f) uniform image2D albedoImg;    // guía: albedo difuso
layout(set = 0, binding = 12, rgba16f) uniform image2D normalImg;    // guía: normal mundo + rugosidad
layout(set = 0, binding = 13, r32f)    uniform image2D depthImg;     // guía: profundidad lineal (vista)
layout(set = 0, binding = 14, rg16f)   uniform image2D motionImg;    // guía: vectores de movimiento (px)
layout(set = 0, binding = 15, rgba16f) uniform image2D specAlbedoImg;// guía: albedo especular
layout(set = 0, binding = 16) uniform sampler2D envMap;                 // HDRI equirectangular
layout(set = 0, binding = 17, std430) readonly buffer EnvMarginal    { float envMarginalCdf[]; };
layout(set = 0, binding = 18, std430) readonly buffer EnvConditional { float envConditionalCdf[]; };
layout(set = 0, binding = 19, std430) readonly buffer EnvPdf         { float envPdfUV[]; };

// ReSTIR DI: reservorios y superficie primaria por píxel (direcciones de buffer en FrameUniforms)
struct Reservoir {
  uint  light;   // índice en lights[] (0xFFFFFFFF = vacío)
  float u, v;    // punto del triángulo (mismos números que generaron la muestra)
  float wSum;
  float M;
  float W;       // peso de contribución: wSum / (M * p̂(y))
  float pad0, pad1;
};

struct GSurface {
  vec4 posDepth;     // posición del primer impacto difuso, w = profundidad lineal (0 = no válido)
  vec4 normal;       // normal orientada hacia la cámara
};
layout(buffer_reference, std430, buffer_reference_align = 16) buffer ReservoirBuf { Reservoir r[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) buffer GSurfaceBuf { GSurface g[]; };
#define RES_INVALID 0xFFFFFFFFu
ReservoirBuf resInitBuf()     { return ReservoirBuf(fu.restirAddr0.xy); }
ReservoirBuf resTemporalBuf() { return ReservoirBuf(fu.restirAddr0.zw); }
ReservoirBuf resFinalBuf()    { return ReservoirBuf(fu.restirAddr1.xy); }
ReservoirBuf resPrevBuf()     { return ReservoirBuf(fu.restirAddr1.zw); }
GSurfaceBuf gCurBuf()  { return GSurfaceBuf(fu.restirAddr2.xy); }
GSurfaceBuf gPrevBuf() { return GSurfaceBuf(fu.restirAddr2.zw); }

#if USE_SHARC
SharcParameters sharcParams() {
  SharcParameters sp;
  sp.gridParameters.cameraPosition = fu.camPos.xyz;
  sp.gridParameters.logarithmBase = SHARC_GRID_LOGARITHM_BASE;
  sp.gridParameters.sceneScale = fu.sharcParams.x;
  sp.gridParameters.levelBias = SHARC_GRID_LEVEL_BIAS;
  sp.hashMapData.capacity = fu.sharcAddr1.z;
  sp.hashMapData.hashEntriesBuffer = RWStructuredBuffer_uint64_t(fu.sharcAddr0.xy);
  sp.radianceScale = fu.sharcParams.y;
  sp.enableAntiFireflyFilter = true;
  sp.accumulationBuffer = RWStructuredBuffer_SharcAccumulationData(fu.sharcAddr0.zw);
  sp.resolvedBuffer = RWStructuredBuffer_SharcPackedData(fu.sharcAddr1.xy);
  return sp;
}
#endif

// ---------------------------------------------------------------------------
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer InstanceBaseBuf { uint base[]; };
// Triángulo global a partir de la instancia del TLAS (un BLAS por bloque) y la primitiva
uint globalTri(uint inst, uint prim) { return InstanceBaseBuf(fu.sceneAddr.xy).base[inst] + prim; }
Material triMat(uint tri) { return materials[triMaterial[tri] & TRI_MATERIAL_MASK]; }
// pdf (por unidad de área) de elegir este triángulo como luz en la NEE; 0 si no es luz
float triLightPdfArea(uint tri) { return uintBitsToFloat(triMaterial[tri] & 0xFFFF0000u); }
vec2 vertexUV(Vertex v) { return unpackUnorm2x16(v.uv); }
// Decodifica un PackedVertex (igual que unpackPosition en VertexPacking.h: el BLAS usa las mismas posiciones)
Vertex vtx(uint i) {
  PackedVertex p = vertices[i];
  int x = int(p.p0 << 10) >> 10;
  int z = int(p.p1 << 10) >> 10;
  uint uy = (p.p0 >> 22) | ((p.p1 >> 22) << 10);
  int y = int(uy << 12) >> 12;
  Vertex v;
  v.pos = vec3(float(x), float(y), float(z)) * fu.posScale;
  v.uv = p.uv;
  return v;
}

// Caras fusionadas por el greedy meshing: los vértices guardan coordenadas enteras en "baldosas"
// (+32768) y el triángulo su rectángulo del atlas; la textura se repite una vez por bloque.
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer TileRectBuf { vec4 r[]; };
vec2 tileLocal(Vertex v) { return vec2(float(v.uv & 0xFFFFu), float(v.uv >> 16)) - 32768.0; }
vec2 surfaceUV(uint tri, Vertex a, Vertex b, Vertex c, vec2 bary) {
  float w = 1.0 - bary.x - bary.y;
  uint word = triMaterial[tri];
  uint tile = word >> 16;
  if (tile != 0u && materials[word & TRI_MATERIAL_MASK].emitMode == EMIT_NONE) {
    vec2 local = tileLocal(a) * w + tileLocal(b) * bary.x + tileLocal(c) * bary.y;
    vec4 rect = TileRectBuf(fu.sceneAddr.zw).r[tile - 1u];
    vec2 f = fract(local);
    if (rect.z < 0.0 || rect.w < 0.0) {
      // Bloques con rotación aleatoria en Minecraft (hierba, tierra, piedra...): cada bloque se gira
      // o refleja según un hash de su posición, como las variantes al azar del juego
      ivec2 cell = ivec2(floor(local));
      uint h = uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u;
      h = pcg(h);
      if (rect.w < 0.0 && (h & 4u) != 0u) f.x = 1.0 - f.x;
      if (rect.z < 0.0) {
        uint r = h & 3u;
        if (r == 1u) f = vec2(f.y, 1.0 - f.x);
        else if (r == 2u) f = 1.0 - f;
        else if (r == 3u) f = vec2(1.0 - f.y, f.x);
      }
      rect.zw = abs(rect.zw);
    }
    return rect.xy + f * rect.zw;
  }
  return vertexUV(a) * w + vertexUV(b) * bary.x + vertexUV(c) * bary.y;
}

vec2 triUV(uint tri, vec2 bary) {
  Vertex a = vtx(indices[tri * 3u + 0u]);
  Vertex b = vtx(indices[tri * 3u + 1u]);
  Vertex c = vtx(indices[tri * 3u + 2u]);
  return surfaceUV(tri, a, b, c, bary);
}

vec4 texel(Material m, vec2 uv) {
  return textureLod(textures[nonuniformEXT(m.texture)], uv, 0.0) * m.baseColor;
}

// PARA CLAUDE (ray cones, 2026-12-20, pedido de Bryan): el cono del rayo ya existía como
// footW/footA en tracePath (ancho en el origen + ángulo de dispersión) para filtrar las olas;
// ahora también manda en las texturas. footprint = footW + footA*t en el impacto, con
// corrección por inclinación 1/|N.V| acotada a 16x (el límite de anisotropía del sampler).
// textureGrad con gradientes manuales: el hardware elige mip y anisotropía. De cerca el
// gradiente es diminuto y el magFilter NEAREST conserva el pixel art; de lejos filtra el mip
// correcto en vez de aliasar muestreando el nivel 0. El alpha-test (acceptCandidate) y la
// muestra de luz siguen en mip 0 a propósito: con alfa promediado las hojas se adelgazan o
// desaparecen a distancia. Si Bryan quiere alfa con mip, hay que reescalar el cutoff por mip.
// Densidad UV por unidad de mundo del triángulo: en caras fusionadas el rectángulo del atlas
// se repite una vez por bloque; si no, área UV / área mundo de los vértices.
float coneTexelDensity(uint tri) {
  Vertex a = vtx(indices[tri * 3u + 0u]);
  Vertex b = vtx(indices[tri * 3u + 1u]);
  Vertex c = vtx(indices[tri * 3u + 2u]);
  uint word = triMaterial[tri];
  uint tile = word >> 16;
  if (tile != 0u && materials[word & TRI_MATERIAL_MASK].emitMode == EMIT_NONE) {
    vec4 rect = TileRectBuf(fu.sceneAddr.zw).r[tile - 1u];
    return sqrt(abs(rect.z * rect.w));  // UV por bloque (la baldosa mide 1 bloque)
  }
  vec2 u0 = vertexUV(a), u1 = vertexUV(b), u2 = vertexUV(c);
  float uvArea = abs((u1.x - u0.x) * (u2.y - u0.y) - (u2.x - u0.x) * (u1.y - u0.y));
  float wArea = length(cross(b.pos - a.pos, c.pos - a.pos));
  return sqrt(uvArea / max(wArea, 1e-12));
}
// PARA CLAUDE (bordes grises + grid en lava, 2026-12-20, captura de Bryan): la huella
// anisotrópica es un rectángulo alineado a los ejes UV y en las esquinas de un bloque
// cruzaba el borde de la casilla del atlas, muestreando la casilla vecina (gris de piedra
// junto al tronco, líneas de rejilla entre bloques de lava). Corrección: gradientes
// acotados a media casilla y UV remetida media huella dentro de la casilla, para que
// ningún tap anisotrópico salga de ella. La casilla sale del rectángulo de caras
// fusionadas o, si no, de la caja UV del triángulo (la cara de un bloque la llena).
vec4 coneTileRect(uint tri) {
  uint word = triMaterial[tri];
  uint tile = word >> 16;
  if (tile != 0u && materials[word & TRI_MATERIAL_MASK].emitMode == EMIT_NONE) {
    vec4 rect = TileRectBuf(fu.sceneAddr.zw).r[tile - 1u];
    return vec4(rect.xy, abs(rect.zw));
  }
  vec2 u0 = vertexUV(vtx(indices[tri * 3u + 0u]));
  vec2 u1 = vertexUV(vtx(indices[tri * 3u + 1u]));
  vec2 u2 = vertexUV(vtx(indices[tri * 3u + 2u]));
  vec2 lo = min(u0, min(u1, u2)), hi = max(u0, max(u1, u2));
  return vec4(lo, hi - lo);
}
void coneGradients(uint tri, vec3 ng, vec3 rd, float footprint, out vec2 ddx, out vec2 ddy) {
  float density = coneTexelDensity(tri);
  float slant = 1.0 / clamp(abs(dot(ng, rd)), 1.0 / 16.0, 1.0);
  float minor = max(footprint, 1e-6) * density;
  vec2 cap = coneTileRect(tri).zw * 0.25;  // huella <= cuarto de casilla (mip más profundo: casilla de 4 px)
  ddx = vec2(min(minor * slant, cap.x), 0.0);
  ddy = vec2(0.0, min(minor, cap.y));
}
// PARA CLAUDE (artefacto persistente, 2026-12-21, captura kkk de Bryan): ni el clamp de
// UV ni el cap de mips bastaron. Evidencia: linea gris de 1 px en el borde exacto de la
// cara y costuras brillantes entre bloques de lava, ausentes en fff (pre-PR27, mip 0
// NEAREST). La causa es el kernel bilineal del mip: su radio es 1 texel DEL MIP, y el
// inset era medio texel BASE (rect/32), asi que junto al borde el filtro mezclaba la
// casilla vecina del atlas con peso hasta ~0.5. Agrandar el inset no es arreglo: estira
// el texel del borde en una banda (la costura brillante de la lava). Arreglo real:
// filtrado manual clamp-to-edge POR CASILLA. LOD desde el eje menor del cono, taps
// anisotropicos a lo largo del eje mayor, y cada tap recortado al centro del texel
// extremo del mip dentro de la casilla: el bilineal de ese tap ya no alcanza fuera.
// De cerca (huella < 1 texel) texelFetch: pixel art intacto, como el mag NEAREST.
// PARA CLAUDE (cuarta vuelta, 2026-12-21, capturas de Bryan tras coneSample): con el
// pack vanilla el artefacto seguia (linea en la arista del tronco/esquina, costuras en
// la lava) y con packs PBR no. La diferencia de camino: el atlas HD de los packs lleva
// borde replicado (kPad en ResourcePack.cpp), el atlas vanilla es el original de
// Minecraft, casillas de 16 px pegadas sin gutter. Y el clamp de UV a medio texel del
// mip no era clamp-to-edge: en casilla de 16 px con lod 2 el inset son 2 texels por
// lado, asi que el texel del borde se estiraba en una banda de 2 px (la costura
// brillante) y el bilineal seguia mezclando la casilla vecina fuera de esa banda.
// Arreglo: bilineal/trilineal MANUAL con texelFetch, coordenadas de texel recortadas
// a la casilla en cada mip. Ningun tap lee fuera y ningun texel se estira: el borde
// se replica como en clamp-to-edge de verdad. texelFetch sobre BC7 ya se usaba en el
// camino cercano y en coneTexelNearest, verificado en la 3060 de Bryan.
vec4 coneBilinear(sampler2D tex, vec4 rect, vec2 uv, int lod) {
  vec2 size = vec2(textureSize(tex, lod));
  vec2 p = uv * size - 0.5;
  ivec2 base = ivec2(floor(p));
  vec2 f = p - vec2(base);
  ivec2 lo = ivec2(floor(rect.xy * size));
  ivec2 hi = ivec2(ceil((rect.xy + rect.zw) * size)) - 1;
  ivec2 mn = min(lo, hi), mx = max(lo, hi);
  vec4 c00 = texelFetch(tex, clamp(base, mn, mx), lod);
  vec4 c10 = texelFetch(tex, clamp(base + ivec2(1, 0), mn, mx), lod);
  vec4 c01 = texelFetch(tex, clamp(base + ivec2(0, 1), mn, mx), lod);
  vec4 c11 = texelFetch(tex, clamp(base + ivec2(1, 1), mn, mx), lod);
  return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}
vec4 coneSample(sampler2D tex, uint tri, vec3 ng, vec3 rd, float footprint, vec2 uv) {
  vec2 ddx, ddy;
  coneGradients(tri, ng, rd, footprint, ddx, ddy);
  vec4 rect = coneTileRect(tri);
  vec2 size = vec2(textureSize(tex, 0));
  float rhoMajor = ddx.x * size.x;
  float rhoMinor = max(ddy.y * size.y, 1e-6);
  // PARA CLAUDE (quinta vuelta, 2026-12-21, debug con simulacion
  // tools/debug_atlas_edge.py): la simulacion CPU del muestreo actual sobre
  // atlas vanilla de 16 px demuestra que ningun tap lee la casilla vecina
  // (0 pixeles tipo-gris) y que el BC7 erra ~5 niveles: no era bleeding.
  // La banda en la arista es el promediado bilineal/anisotropico del texel
  // del borde (amplificado por el resaltado de bordes y la guia del
  // denoiser), ausente en fff porque ahi el borde era mip0 NEAREST.
  // Arreglo con garantia: a menos de 1 texel del borde de la casilla se
  // devuelve el texel exacto, identico a pre-PR27 en la arista; el filtrado
  // del cono sigue intacto en el interior de la casilla.
  vec2 margin = min(uv - rect.xy, rect.xy + rect.zw - uv) * size;
  if (min(margin.x, margin.y) < 1.0 || (rhoMajor < 1.0 && rhoMinor < 1.0)) {
    ivec2 lo = ivec2(floor(rect.xy * size));
    ivec2 hi = ivec2(ceil((rect.xy + rect.zw) * size)) - 1;
    ivec2 tc = clamp(ivec2(floor(uv * size)), min(lo, hi), max(lo, hi));
    return texelFetch(tex, tc, 0);
  }
  float maxLod = float(textureQueryLevels(tex) - 1);
  float lod = clamp(log2(max(rhoMinor, 1.0)), 0.0, maxLod);
  int lod0 = int(floor(lod));
  int lod1 = min(lod0 + 1, int(maxLod));
  float lf = lod - float(lod0);
  int taps = int(clamp(ceil(rhoMajor / max(rhoMinor, 1.0)), 1.0, 8.0));
  vec4 acc = vec4(0.0);
  for (int i = 0; i < taps; ++i) {
    float f = (float(i) + 0.5) / float(taps) - 0.5;
    vec2 suv = uv + ddx * f;  // sin clamp de UV: recorta coneBilinear por texel
    vec4 c = coneBilinear(tex, rect, suv, lod0);
    if (lf > 0.0 && lod1 != lod0) c = mix(c, coneBilinear(tex, rect, suv, lod1), lf);
    acc += c;
  }
  return acc / float(taps);
}
// Texel exacto (mip 0, sin filtrar) dentro de la casilla: para datos con centinelas
// (alfa de _s = 255 significa "sin emisión", verde >= 230 es un metal concreto).
// Filtrarlos en mips/taps mezcla el centinela con vecinos/fondo del atlas y lo convierte
// en emisión casi máxima o en metal falso: ese era el brillo amarillo exagerado de los
// packs PBR (Bare Bones, Vanilla Mashup) a valores por defecto.
vec4 coneTexelNearest(sampler2D tex, uint tri, vec2 uv) {
  vec4 rect = coneTileRect(tri);
  vec2 size = vec2(textureSize(tex, 0));
  ivec2 lo = ivec2(floor(rect.xy * size));
  ivec2 hi = ivec2(ceil((rect.xy + rect.zw) * size)) - 1;
  ivec2 tc = clamp(ivec2(floor(uv * size)), min(lo, hi), max(lo, hi));
  return texelFetch(tex, tc, 0);
}
vec4 texelCone(Material m, uint tri, vec3 ng, vec3 rd, float footprint, vec2 uv) {
  return coneSample(textures[nonuniformEXT(m.texture)], tri, ng, rd, footprint, uv) * m.baseColor;
}

vec3 emitted(Material m, vec4 tex) {
  if (m.emitMode == EMIT_FULL) return tex.rgb * m.emission;
  if (m.emitMode == EMIT_MASKED) {
    // Solo los texels claros (llama de antorcha/linterna); el metal oscuro no emite.
    float k = smoothstep(0.45, 0.8, maxComp(tex.rgb));
    return tex.rgb * m.emission * k;
  }
  return vec3(0.0);
}

// ---------------------------------------------------------------------------
// Texture pack LabPBR (ResourcePack.cpp). Los mapas _n y _s comparten las UV del color.
// Ejes de la textura en el mundo (dP/du, dP/dv; v hacia abajo en la imagen, como el verde de un normal
// map DirectX). En caras fusionadas, las UV son coordenadas de baldosa y cada bloque puede ir girado o
// reflejado al azar (surfaceUV): esa transformación J también gira los ejes.
bool textureAxes(uint tri, vec2 bary, out vec3 dpdu, out vec3 dpdv) {
  Vertex a = vtx(indices[tri * 3u + 0u]);
  Vertex b = vtx(indices[tri * 3u + 1u]);
  Vertex c = vtx(indices[tri * 3u + 2u]);
  uint word = triMaterial[tri];
  uint tile = word >> 16;
  vec2 ta, tb, tc;
  mat2 J = mat2(1.0);
  if (tile != 0u && materials[word & TRI_MATERIAL_MASK].emitMode == EMIT_NONE) {
    ta = tileLocal(a); tb = tileLocal(b); tc = tileLocal(c);
    vec4 rect = TileRectBuf(fu.sceneAddr.zw).r[tile - 1u];
    if (rect.z < 0.0 || rect.w < 0.0) {  // mismo hash que surfaceUV
      float w = 1.0 - bary.x - bary.y;
      ivec2 cell = ivec2(floor(ta * w + tb * bary.x + tc * bary.y));
      uint h = uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u;
      h = pcg(h);
      if (rect.w < 0.0 && (h & 4u) != 0u) J = mat2(-1.0, 0.0, 0.0, 1.0);
      if (rect.z < 0.0) {
        uint r = h & 3u;
        if (r == 1u) J = mat2(0.0, -1.0, 1.0, 0.0) * J;       // f = (f.y, 1 - f.x)
        else if (r == 2u) J = -J;                              // f = 1 - f
        else if (r == 3u) J = mat2(0.0, 1.0, -1.0, 0.0) * J;   // f = (1 - f.y, f.x)
      }
    }
  } else {
    ta = vertexUV(a); tb = vertexUV(b); tc = vertexUV(c);
  }
  vec3 e1 = b.pos - a.pos, e2 = c.pos - a.pos;
  vec2 d1 = tb - ta, d2 = tc - ta;
  float det = d1.x * d2.y - d2.x * d1.y;
  if (abs(det) < 1e-14) return false;
  float r = 1.0 / det;
  vec3 T = (e1 * d2.y - e2 * d1.y) * r;
  vec3 B = (e2 * d1.x - e1 * d2.x) * r;
  mat2 Ji = transpose(J);  // J es un giro o una reflexión: su inversa es la traspuesta
  dpdu = T * Ji[0][0] + B * Ji[0][1];
  dpdv = T * Ji[1][0] + B * Ji[1][1];
  return true;
}

// F0 de los metales predefinidos de LabPBR (valores 230-237 del verde de _s), calculado de sus n y k
// complejos de la tabla del estándar: F0 = ((n-1)^2 + k^2) / ((n+1)^2 + k^2)
const vec3 kLabMetalF0[8] = vec3[8](
    vec3(0.531, 0.512, 0.496),   // hierro
    vec3(0.944, 0.776, 0.373),   // oro
    vec3(0.912, 0.914, 0.920),   // aluminio
    vec3(0.560, 0.555, 0.555),   // cromo
    vec3(0.926, 0.721, 0.503),   // cobre
    vec3(0.632, 0.626, 0.642),   // plomo
    vec3(0.680, 0.645, 0.588),   // platino
    vec3(0.962, 0.949, 0.922));  // plata

// Superficie que se sombrea: difuso de Lambert + lóbulo GGX (solo con texture pack LabPBR)
struct Surface {
  vec3  albedo;    // difuso (0 en metales)
  vec3  f0;        // reflectancia a incidencia normal
  float alpha;     // rugosidad GGX
  float rough;     // rugosidad perceptual (guía de DLSS-RR)
  vec3  n;         // normal de sombreado, del lado del rayo
  float pSpec;     // probabilidad de muestrear el lóbulo especular
  bool  spec;
};

// ---- Pases de render (solo en los pipelines de exportación con pases: constant_id 1) ----
layout(constant_id = 1) const bool kRenderPasses = false;
layout(buffer_reference, std430, buffer_reference_align = 16) buffer PassBuf { vec4 v[]; };
// Sin arrays privados (el compilador del driver se atasca con un vec3[10] indexado dinámicamente): la
// muestra en curso se suma en la segunda mitad del buffer, v[(PASS_COUNT + pase) * np + píxel]
uint gPassPix = 0u;
void passAccum(uint p, vec3 c) {
  PassBuf pb = PassBuf(fu.passAddr.xy);
  const uint q = (uint(PASS_COUNT) + p) * fu.passAddr.z + gPassPix;
  pb.v[q].xyz += c;
}
uint gLobe = 0u;          // primer evento del camino: 0 ninguno, 1 difuso, 2 glossy, 3 transmisión, 4 volumen
uint gLobeBounce = 0u;    // rebote en el que ocurrió
bool gSampledSpec = false;  // sampleSurface eligió el lóbulo especular
void passReset() {
  if (!kRenderPasses) return;
  PassBuf pb = PassBuf(fu.passAddr.xy);
  for (uint i = 0u; i < uint(PASS_COUNT); ++i) pb.v[(uint(PASS_COUNT) + i) * fu.passAddr.z + gPassPix] = vec4(0.0);
  gLobe = 0u; gLobeBounce = 0u;
}
void passSetLobe(uint lobe, uint bounce) {
  if (kRenderPasses && gLobe == 0u) { gLobe = lobe; gLobeBounce = bounce; }
}
// mode 0: luz que llega al vértice actual (NEE); 1: impacto visto desde el vértice anterior (emisión,
// cielo, nubes); 2: siempre indirecta (caché SHaRC, niebla tras un rebote). Sin evento aún: pNone.
void passAdd(vec3 c, uint bounce, uint pNone, uint mode) {
  if (!kRenderPasses) return;
  if (gLobe == 0u) { passAccum(pNone, c); return; }
  if (gLobe == 4u) { passAccum(PASS_VOLUME, c); return; }
  bool direct = mode == 0u ? bounce == gLobeBounce : mode == 1u ? bounce <= gLobeBounce + 1u : false;
  passAccum((gLobe - 1u) * 2u + (direct ? 0u : 1u), c);
}

float ggxD(float NoH, float a2) {
  float d = NoH * NoH * (a2 - 1.0) + 1.0;
  return a2 / (PI * d * d);
}
float smithG1(float NoX, float a2) { return 2.0 * NoX / (NoX + sqrt(a2 + (1.0 - a2) * NoX * NoX)); }
// Visibilidad de Smith con correlación de altura (incluye el 1/(4 NoL NoV))
float smithV(float NoL, float NoV, float a2) {
  float gv = NoL * sqrt(NoV * NoV * (1.0 - a2) + a2);
  float gl = NoV * sqrt(NoL * NoL * (1.0 - a2) + a2);
  return 0.5 / max(gv + gl, 1e-7);
}
vec3 fresnelSchlick(vec3 f0, float c) { float k = pow(1.0 - clamp(c, 0.0, 1.0), 5.0); return f0 + (1.0 - f0) * k; }

// Albedo especular medio (aproximación de Karis) para la guía de DLSS-RR
vec3 envBrdfApprox(vec3 f0, float rough, float NoV) {
  const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022), c1 = vec4(1.0, 0.0425, 1.04, -0.04);
  vec4 r = rough * c0 + c1;
  float a004 = min(r.x * r.x, exp2(-9.28 * NoV)) * r.x + r.y;
  vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
  return f0 * AB.x + AB.y;
}

// Superficie del impacto. Sin pack: Lambert puro con la normal geométrica (igual que siempre).
// emit = emisión de _s (0-1) para materiales que no son luces de la lista NEE.
Surface makeSurface(Material m, uint tri, vec2 bary, vec2 uv, vec3 ng, bool front, vec3 wo, vec3 albedo,
                    float footprint, out float emit, out float ao) {
  Surface s;
  vec3 nf = front ? ng : -ng;
  s.albedo = albedo; s.f0 = vec3(0.04); s.alpha = 1.0; s.rough = 1.0; s.n = nf; s.pSpec = 0.0; s.spec = false;
  emit = 0.0; ao = 1.0;
  if (m.pbr == 0u) return s;
  // Mismo filtrado por casilla que el color (ray cones, sin bleeding del atlas)
  vec4 nm = coneSample(textures[nonuniformEXT(m.normalTex)], tri, ng, -wo, footprint, uv);
  vec4 sp = coneSample(textures[nonuniformEXT(m.specTex)], tri, ng, -wo, footprint, uv);
  ao = mix(1.0, nm.b, fu.pbrParams.z);
  s.albedo *= ao;
  vec3 dpdu, dpdv;
  if (fu.pbrParams.x > 0.0 && textureAxes(tri, bary, dpdu, dpdv)) {
    vec2 xy = (nm.rg * 2.0 - 1.0) * fu.pbrParams.x;
    float l2 = dot(xy, xy);
    if (l2 > 0.9801) xy *= 0.99 * inversesqrt(l2);
    vec3 T = dpdu - ng * dot(ng, dpdu);
    if (dot(T, T) > 1e-20) {
      T = normalize(T);
      vec3 B = cross(ng, T);
      if (dot(B, dpdv) < 0.0) B = -B;
      vec3 n = normalize(T * xy.x + B * xy.y + ng * sqrt(max(1.0 - dot(xy, xy), 0.0)));
      n = front ? n : -n;
      // Que la normal no mire de espaldas al rayo (borde de un relieve fuerte visto de lado)
      float k = dot(n, wo);
      if (k < 0.05) n = normalize(n + wo * (0.05 - k));
      s.n = n;
    }
  }
  // PARA CLAUDE (brillo PBR exagerado, 2026-12-21, capturas de Bryan con Bare Bones PBR
  // y Vanilla Mashup): la decodificación de canales ya era la de LabPBR (R suavidad
  // perceptual, G F0/metales, B porosidad/SSS, A emisión con 255 = ignorar). El fallo
  // era filtrar _s: el alfa centinela 255 mezclado en mips/BC7 con el fondo a 0 del
  // atlas bajaba a ~0.5 y se leía como emisión al 50% x4 en todo bloque. Emisión y
  // clase de metal salen del texel exacto; la suavidad sí se filtra (es continua).
  // Sin suelo de F0: LabPBR 0 es 0, forzar 0.02 añadía brillo a dieléctricos rugosos.
  vec4 spExact = coneTexelNearest(textures[nonuniformEXT(m.specTex)], tri, uv);
  if (spExact.a < 254.5 / 255.0) emit = spExact.a * (255.0 / 254.0);
  if (fu.pbrParams.w > 0.5) {
    float perceptual = 1.0 - sp.r;
    s.rough = perceptual;
    s.alpha = max(perceptual * perceptual, 0.01);  // más liso que esto: el sol (NEE) daría puntos sueltos
    uint g = uint(spExact.g * 255.0 + 0.5);
    if (g < 230u) {
      s.f0 = vec3(float(g) / 255.0);
    } else {
      s.f0 = g <= 237u ? kLabMetalF0[g - 230u] : albedo;  // 238-255: metal con el albedo como F0
      s.albedo = vec3(0.0);
    }
    s.spec = true;
    float NoV = max(dot(s.n, wo), 1e-4);
    float fs = luminance(fresnelSchlick(s.f0, NoV));
    float fd = luminance(s.albedo) * (1.0 - fs);
    s.pSpec = clamp(fs / max(fs + fd, 1e-4), 0.1, 1.0);
    if (maxComp(s.albedo) <= 0.0) s.pSpec = 1.0;
  }
  return s;
}

// f(wo, wi) (sin el coseno) y la pdf combinada de muestrearla (ángulo sólido)
vec3 evalSurface(Surface s, vec3 wo, vec3 wi, out float pdf) {
  float NoL = dot(s.n, wi);
  pdf = 0.0;
  if (NoL <= 0.0) return vec3(0.0);
  vec3 f = s.albedo * INV_PI;
  float pdfD = NoL * INV_PI;
  if (!s.spec) { pdf = pdfD; return f; }
  float NoV = max(dot(s.n, wo), 1e-4);
  vec3 h = normalize(wo + wi);
  float NoH = max(dot(s.n, h), 0.0), VoH = max(dot(wo, h), 0.0);
  float a2 = s.alpha * s.alpha;
  float D = ggxD(NoH, a2);
  vec3 F = fresnelSchlick(s.f0, VoH);
  f = f * (1.0 - F) + D * smithV(NoL, NoV, a2) * F;
  float pdfS = D * smithG1(NoV, a2) / (4.0 * NoV);  // pdf de las normales visibles (VNDF)
  pdf = mix(pdfD, pdfS, s.pSpec);
  return f;
}

// Normales visibles de GGX (Dupuy y Benyoub 2023, casquetes esféricos), en el espacio local (z = n)
vec3 sampleGgxVndf(vec3 wo, float a, vec2 u) {
  vec3 v = normalize(vec3(wo.xy * a, wo.z));
  float phi = 2.0 * PI * u.x;
  float z = (1.0 - u.y) * (1.0 + v.z) - v.z;
  float st = sqrt(clamp(1.0 - z * z, 0.0, 1.0));
  vec3 h = vec3(st * cos(phi), st * sin(phi), z) + v;
  return normalize(vec3(h.xy * a, max(h.z, 0.0)));
}

// Dirección del rebote: elige lóbulo (difuso o especular) y devuelve f*cos/pdf en 'weight'
// Parte difusa de evalSurface (el resto es el lóbulo especular): reparte la NEE entre los pases
vec3 evalDiffusePart(Surface s, vec3 wo, vec3 wi) {
  if (dot(s.n, wi) <= 0.0) return vec3(0.0);
  vec3 f = s.albedo * INV_PI;
  if (!s.spec) return f;
  return f * (1.0 - fresnelSchlick(s.f0, max(dot(wo, normalize(wo + wi)), 0.0)));
}
void passNee(vec3 c, Surface s, vec3 wo, vec3 wi, vec3 f, uint bounce) {
  if (!kRenderPasses) return;
  if (gLobe != 0u) { passAdd(c, bounce, PASS_DIFF_DIR, 0u); return; }
  vec3 fd = evalDiffusePart(s, wo, wi);
  vec3 k = vec3(f.x > 0.0 ? fd.x / f.x : 1.0, f.y > 0.0 ? fd.y / f.y : 1.0, f.z > 0.0 ? fd.z / f.z : 1.0);
  passAccum(PASS_DIFF_DIR, c * k);
  passAccum(PASS_GLOSS_DIR, c * (1.0 - k));
}

vec3 sampleSurface(Surface s, vec3 wo, vec3 nGeo, inout uint seed, out vec3 weight, out float pdf) {
  vec3 wi;
  float uL = s.spec ? rnd(seed) : 1.0;  // sin lóbulo especular, la misma secuencia aleatoria que el Lambert de siempre
  vec2 u = rnd2(seed);
  gSampledSpec = s.spec && uL < s.pSpec;
  if (s.spec && uL < s.pSpec) {
    vec3 t, b;
    orthoBasis(s.n, t, b);
    vec3 wl = vec3(dot(wo, t), dot(wo, b), max(dot(wo, s.n), 1e-4));
    vec3 hl = sampleGgxVndf(wl, s.alpha, u);
    vec3 h = t * hl.x + b * hl.y + s.n * hl.z;
    wi = reflect(-wo, h);
  } else {
    wi = cosineSampleHemisphere(s.n, u);
  }
  weight = vec3(0.0);
  pdf = 0.0;
  if (dot(wi, nGeo) <= 0.0) return wi;  // bajo la superficie real: el camino se corta
  vec3 f = evalSurface(s, wo, wi, pdf);
  if (pdf > 0.0) weight = f * dot(s.n, wi) / pdf;
  return wi;
}

// ---------------------------------------------------------------------------
// Agua: superficie con olas procedurales (normales y cáusticas analíticas) sobre un medio que absorbe
// y dispersa la luz. La misma agua sirve para los bloques y para el plano de océano infinito.
#define OCEAN_TRI 0xFFFFFFFEu   // "triángulo" del plano de océano en traceClosest
const int   WAVE_COUNT = 24;
const float WATER_PHASE_G = 0.4;  // dispersión del agua hacia delante (Henyey-Greenstein)

bool  oceanOn() { return (fu.flags & FLAG_OCEAN) != 0u; }
float oceanY() { return fu.waterWaves.z; }
float waterIor() { return fu.waterWaves.w; }
vec3  waterAbsorption() { return fu.waterMedium.rgb; }
float waterScattering() { return fu.waterMedium.w; }
float waterFoamAmount() { return fu.waterStyle.y; }
float waterSparkleAmount() { return fu.waterStyle.z; }
float waterCaustics() { return fu.waterStyle.w; }
float waterWhitecapAmount() { return fu.waterExtra.x; }
float waterShoreAmount() { return fu.waterExtra.y; }
float waterFallAmount() { return fu.waterExtra.z; }
// Agua pixel art: todo se evalúa en el centro del texel (16 por bloque, como las texturas de bloques)
bool waterPixel() { return fu.waterExtra.w > 0.5; }
vec2 texelSnap(vec2 x) { return (floor(x * 16.0) + 0.5) * (1.0 / 16.0); }
// Ajusta los dos ejes de la cara (el eje de la normal se queda: es la profundidad de la superficie)
vec3 texelSnap3(vec3 p, vec3 n) {
  vec3 q = (floor(p * 16.0) + 0.5) * (1.0 / 16.0);
  vec3 a = abs(n);
  return vec3(a.x > 0.5 ? p.x : q.x, a.y > 0.5 ? p.y : q.y, a.z > 0.5 ? p.z : q.z);
}
// Sombras pixel art: el punto desde el que se calcula la luz es el centro del texel de 1/16 de la
// cara, así todo el texel recibe la misma luz (solo caras alineadas con los ejes, las de los bloques)
// Con un texture pack HD también 1/16: es el píxel de Minecraft, el del estilo (a 1/128 ya no se nota)
vec3 pixelLightPoint(vec3 p, vec3 ng) {
  if ((fu.flags & FLAG_PIXEL_LIGHT) == 0u) return p;
  vec3 a = abs(ng);
  if (max(a.x, max(a.y, a.z)) <= 0.999) return p;
  const float k = 16.0;
  vec3 q = (floor(p * k) + 0.5) / k;
  return vec3(a.x > 0.5 ? p.x : q.x, a.y > 0.5 ? p.y : q.y, a.z > 0.5 ? p.z : q.z);
}
// Colores pintados del agua: siempre el mismo tono que el agua, solo más claro u oscuro
// (k < 0 oscurece hacia k = -1, k > 0 aclara hacia blanco en k = 1)
vec3 waterTone(float k) {
  vec3 c = fu.waterExtraColor.rgb;
  return k < 0.0 ? c * (1.0 + 0.5 * k) : mix(c, vec3(0.95), k);
}

// Suma de ondas senoidales: direcciones pseudoaleatorias ±75° alrededor del viento y longitudes en
// progresión geométrica desde 3x la ola dominante (fu.waterWaves.y) hasta ~1/18 de ella. La pendiente
// es máxima en la dominante; el oleaje largo es suave (rompe la repetición a lo lejos) y las ondas
// pequeñas dan el detalle de cerca. Devuelve el gradiente de la altura y la hessiana (xx, xz, zz).
// footprint: tamaño del píxel en la superficie; las ondas más pequeñas se apagan (sin aliasing ni ruido).
// focusDepth > 0 (cáusticas): cada onda pesa menos pasada su distancia focal, donde su patrón ya se
// ha mezclado con el de las demás.
// Ruido de valor 2D en [0, 1] (no periódico): rompe la repetición de la suma de senos
float valueNoise(vec2 x) {
  ivec2 c = ivec2(floor(x));
  vec2 f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  uint s00 = uint(c.x) * 73856093u ^ uint(c.y) * 19349663u;
  uint s10 = uint(c.x + 1) * 73856093u ^ uint(c.y) * 19349663u;
  uint s01 = uint(c.x) * 73856093u ^ uint(c.y + 1) * 19349663u;
  uint s11 = uint(c.x + 1) * 73856093u ^ uint(c.y + 1) * 19349663u;
  float a = float(pcg(s00) & 0xFFFFu), b = float(pcg(s10) & 0xFFFFu);
  float c0 = float(pcg(s01) & 0xFFFFu), d = float(pcg(s11) & 0xFFFFu);
  return mix(mix(a, b, f.x), mix(c0, d, f.x), f.y) * (1.0 / 65535.0);
}

// Ráfagas de viento: zonas de agua más calma (0) y más picada (1)
// FoamNoise (idea de Tommy Ettinger, SquidLib): tres value noise sobre ejes girados 120°, cada uno
// desplazado por el anterior, promediados y con el contraste afilado. Da formas curvas y orgánicas
// sin la rejilla del value noise ni las aristas rectas del Voronoi.
float foamNoise(vec2 x, float seed) {
  float p0 = x.x;
  float p1 = -0.5 * x.x + 0.8660254 * x.y;
  float p2 = -0.5 * x.x - 0.8660254 * x.y;
  vec2 o = vec2(seed * 17.13, seed * 31.71);
  float a = valueNoise(vec2(p2, p0) + o);
  float b = valueNoise(vec2(p1 + a, p2) + o.yx);
  float c = valueNoise(vec2(p0 + b, p1) - o);
  float r = (a + b + c) * (1.0 / 3.0);
  return r < 0.5 ? 0.5 * pow(2.0 * r, 2.2) : 1.0 - 0.5 * pow(2.0 - 2.0 * r, 2.2);
}
float foamFbm(vec2 x, float seed, int octaves) {
  float v = 0.0, amp = 1.0, tot = 0.0;
  for (int i = 0; i < octaves; ++i) {
    v += amp * foamNoise(x, seed + float(i) * 3.7);
    tot += amp;
    x = mat2(1.6, 1.2, -1.2, 1.6) * x + vec2(1.7, -3.1);
    amp *= 0.5;
  }
  return v / tot;
}
// Campo de FoamNoise con el dominio deformado por sí mismo: pliegues como de tela
float foamWarped(vec2 q, float seed) {
  vec2 w = vec2(foamFbm(q + vec2(5.2, 1.3), seed + 11.0, 2), foamFbm(q + vec2(-2.8, 7.7), seed + 23.0, 2));
  return foamFbm(q + 1.8 * (w - 0.5), seed, 3);
}

vec2 waveWarp(vec2 x) {
  float big = fu.waterWaves.y * 9.0;
  return x + (vec2(valueNoise(x / big), valueNoise(x / big + 17.3)) - 0.5) * (fu.waterWaves.y * 1.6);
}
float windGust(vec2 xw) {
  float big = fu.waterWaves.y * 9.0;
  float gust = valueNoise(xw / (big * 1.7) + 5.1) * 0.6 + valueNoise(xw / (big * 0.6) + 9.7) * 0.4;
  return smoothstep(0.2, 0.8, gust);
}

// Oleaje del océano: crestas largas perpendiculares al viento, curvadas con FoamNoise muy grande.
// Es la misma fase que dibuja la espuma de las crestas, y además desplaza la superficie en Y.
const vec2 SWELL_WIND = vec2(0.8253356, 0.5646425);  // ángulo 0.6 (dirección media de las olas)
// PARA CLAUDE (2026-12-20, pedido de Bryan): el radio era 96 y el relieve se apagaba entre 32 y
// 96 bloques; en vistas aéreas eso dibujaba un corte visible (línea recta en su captura) y a partir
// de ahí el océano se veía plano. Ahora el relieve es completo hasta 192 y se apaga muy gradual
// hasta 384, fuera del encuadre típico. Revisar coste en la 3060: el march de vóxeles recorre más
// bloques (presupuesto subido abajo); si el ms/frame sufre, bajar SWELL_R antes que reintroducir
// un fade corto, que es lo que se veía.
const float SWELL_R = 384.0;  // radio (bloques) alrededor de la cámara con relieve
// Relieve del océano solo en rayos de cámara y especulares; los rebotes difusos ven el plano
// (en la luz indirecta no se distingue y la búsqueda del relieve es lo más caro del océano)
bool gOceanDetail = true;
float swellPhase(vec2 xw) {
  float L = fu.waterWaves.y;
  return dot(xw, SWELL_WIND) / (L * 3.0) + (foamFbm(xw / (L * 8.0), 5.0, 2) - 0.5) * 1.8
       + (foamNoise(xw / (L * 2.5), 8.0) - 0.5) * 0.45;  // curvas medianas: crestas nada rectas
}
float swellAmp() { return fu.waterWaves.x * fu.waterWaves.y * 0.9; }  // altura total cresta-valle
// Altura (respecto a oceanY) y gradiente; cresta estrecha y valle ancho
float oceanSwell(vec2 x, out vec2 grad) {
  float A = swellAmp();
  grad = vec2(0.0);
  if (A <= 0.0) return 0.0;
  float L = fu.waterWaves.y;
  float db = (fract(swellPhase(waveWarp(x))) - 0.5) * L * 3.0;  // bloques hasta la cresta
  float w = L * 0.9;
  float g = exp(-db * db / (w * w));
  // Lejos de la cámara el relieve se apaga (no se distingue y los rayos rasantes darían saltos)
  float fade = 1.0 - smoothstep(192.0, SWELL_R, distance(x, fu.camPos.xz));  // ver nota PARA CLAUDE en SWELL_R
  grad = fade * A * g * (-2.0 * db / (w * w)) * SWELL_WIND;
  return fade * A * (g - 0.5);
}
float oceanSwellH(vec2 x) { vec2 g; return oceanSwell(x, g); }

// Intersección con la superficie desplazada del océano: búsqueda lineal entre los planos de
// cresta y valle y bisección. Devuelve t o -1; front = el rayo llega desde arriba.
// --- Océano de vóxeles (modo pixel art): columnas de 1/16 de bloque con tapa plana a una altura
// en pasos de 1/16. La altura sale del oleaje, interpolada desde las 4 esquinas de cada bloque.
vec3 gOceanNormal = vec3(0.0, 1.0, 0.0);  // normal (hacia fuera del agua) del último impacto del océano
bool oceanVoxels() { return waterPixel(); }
// Altura de las 4 esquinas del bloque b (las columnas interpolan entre ellas)
vec4 voxCorners(ivec2 b) {
  vec2 c0 = vec2(b);
  return vec4(oceanSwellH(c0), oceanSwellH(c0 + vec2(1.0, 0.0)), oceanSwellH(c0 + vec2(0.0, 1.0)),
              oceanSwellH(c0 + vec2(1.0, 1.0)));
}
float voxQuant(float h) { return floor((fu.waterWaves.z + h) * 16.0 + 0.5) * (1.0 / 16.0); }
float voxColumnH(ivec2 cell, vec4 hc) {
  vec2 f = (vec2(cell & 15) + 0.5) * (1.0 / 16.0);
  return voxQuant(mix(mix(hc.x, hc.y, f.x), mix(hc.z, hc.w, f.x), f.y));
}
// Recorre el océano como columnas de 1/16 de bloque (altura redondeada a 1/16). Dos niveles: por
// bloques, y solo entra en las 16x16 columnas de un bloque si el rayo pasa por su rango de alturas.
float oceanVoxelMarch(vec3 o, vec3 d, inout float ma, float mb, out bool front, out vec3 n) {
  const float CS = 1.0 / 16.0;
  n = vec3(0.0, 1.0, 0.0);
  ivec2 stp = ivec2(d.x >= 0.0 ? 1 : -1, d.z >= 0.0 ? 1 : -1);
  vec2 invd = vec2(abs(d.x) > 1e-9 ? 1.0 / d.x : 1e30, abs(d.z) > 1e-9 ? 1.0 / d.z : 1e30);
  vec2 sgn01 = vec2(stp.x > 0 ? 1.0 : 0.0, stp.y > 0 ? 1.0 : 0.0);
  vec3 P = o + d * ma;
  ivec2 blk = ivec2(floor(P.xz));
  vec4 hc = voxCorners(blk);
  bool above = P.y > voxColumnH(ivec2(floor(P.xz * 16.0)), hc);
  front = above;
  float tCur = ma;
  // PARA CLAUDE: presupuesto acorde al nuevo SWELL_R (antes 400/160); si se agota, el fallback a la
  // superficie suave puede reintroducir un borde visible. Medir en la 3060 y ajustar aquí.
  int budget = 1600;
  for (int bi = 0; bi < 512 && budget > 0; ++bi) {
    // Salida del bloque actual
    vec2 tbx = ((vec2(blk) + sgn01) - o.xz) * invd;
    if (abs(d.x) <= 1e-9) tbx.x = 1e30;
    if (abs(d.z) <= 1e-9) tbx.y = 1e30;
    float tOut = min(min(tbx.x, tbx.y), mb);
    float hlo = voxQuant(min(min(hc.x, hc.y), min(hc.z, hc.w)));
    float hhi = voxQuant(max(max(hc.x, hc.y), max(hc.z, hc.w)));
    float y0 = o.y + d.y * tCur, y1 = o.y + d.y * tOut;
    bool skip = above ? min(y0, y1) > hhi : max(y0, y1) < hlo;
    if (!skip) {  // DDA por columnas dentro del bloque
      vec3 Q = o + d * tCur;
      ivec2 cell = clamp(ivec2(floor(Q.xz * 16.0)), blk * 16, blk * 16 + 15);
      vec2 tMax = ((vec2(cell) + sgn01) * CS - o.xz) * invd;
      if (abs(d.x) <= 1e-9) tMax.x = 1e30;
      if (abs(d.z) <= 1e-9) tMax.y = 1e30;
      vec2 tDelta = abs(invd) * CS;
      float h = voxColumnH(cell, hc);
      float tc = tCur;
      for (int i = 0; i < 32 && budget > 0; ++i, --budget) {
        float tNext = min(min(tMax.x, tMax.y), tOut);
        if (abs(d.y) > 1e-9) {  // tapa de la columna dentro de esta celda
          float th = (h - o.y) / d.y;
          if (th >= tc && th <= tNext) return th;
        }
        if (tNext >= tOut) break;
        bool ax = tMax.x < tMax.y;
        if (ax) { cell.x += stp.x; tMax.x += tDelta.x; } else { cell.y += stp.y; tMax.y += tDelta.y; }
        // tMax y tOut se calculan distinto: por redondeo, el paso puede salirse del bloque antes de
        // llegar a tOut. Esa columna no es de este bloque (con estas esquinas daría la altura del
        // lado opuesto y una pared falsa en el borde: líneas rectas por bloques); la mira el bloque
        // siguiente
        if (any(lessThan(cell, blk * 16)) || any(greaterThan(cell, blk * 16 + 15))) break;
        tc = tNext;
        h = voxColumnH(cell, hc);
        if ((o.y + d.y * tc > h) != above) {  // pared lateral de la columna
          vec3 sd = ax ? vec3(float(stp.x), 0.0, 0.0) : vec3(0.0, 0.0, float(stp.y));
          n = above ? -sd : sd;
          return tc;
        }
      }
    }
    --budget;
    if (tOut >= mb) { ma = mb; return -1.0; }
    // Al bloque siguiente; la pared entre bloques se mira con la primera columna del nuevo bloque
    bool bx = tbx.x < tbx.y;
    vec3 Pb = o + d * tOut;
    ivec2 cell0 = clamp(ivec2(floor(Pb.xz * 16.0)), blk * 16, blk * 16 + 15);
    if (bx) { blk.x += stp.x; cell0.x += stp.x; } else { blk.y += stp.y; cell0.y += stp.y; }
    tCur = tOut;
    hc = voxCorners(blk);
    if ((Pb.y > voxColumnH(cell0, hc)) != above) {
      vec3 sd = bx ? vec3(float(stp.x), 0.0, 0.0) : vec3(0.0, 0.0, float(stp.y));
      n = above ? -sd : sd;
      return tOut;
    }
  }
  ma = tCur;
  return -1.0;
}

float oceanIntersect(vec3 o, vec3 d, float tmax, out bool front) {
  gOceanNormal = vec3(0.0, 1.0, 0.0);
  float y0 = fu.waterWaves.z;
  float A = swellAmp();
  front = d.y < 0.0;
  float tp = abs(d.y) > 1e-8 ? (y0 - o.y) / d.y : -1.0;  // plano (sin relieve)
  bool flatHit = tp > 1e-4 && tp < tmax;
  if (A <= 0.0 || !gOceanDetail) return flatHit ? tp : -1.0;
  float marg = oceanVoxels() ? 1.0 / 16.0 : 1e-3;  // los vóxeles redondean la altura a 1/16
  float yTop = y0 + 0.5 * A + marg, yBot = y0 - 0.5 * A - marg;
  float ta, tb;
  if (abs(d.y) < 1e-6) {
    if (o.y > yTop || o.y < yBot) return -1.0;
    ta = 0.0; tb = tmax;
  } else {
    float t1 = (yTop - o.y) / d.y, t2 = (yBot - o.y) / d.y;
    ta = max(min(t1, t2), 0.0); tb = min(max(t1, t2), tmax);
  }
  if (tb <= ta) return -1.0;
  // El relieve solo existe dentro del disco SWELL_R alrededor de la cámara; fuera es el plano
  vec2 oc = o.xz - fu.camPos.xz;
  float a2 = dot(d.xz, d.xz);
  float t0 = 1e30, t1 = -1e30;
  if (a2 > 1e-12) {
    float bq = dot(oc, d.xz) / a2;
    float disc = bq * bq - (dot(oc, oc) - SWELL_R * SWELL_R) / a2;
    if (disc > 0.0) { float sq = sqrt(disc); t0 = -bq - sq; t1 = -bq + sq; }
  } else if (dot(oc, oc) < SWELL_R * SWELL_R) {
    t0 = -1e30; t1 = 1e30;
  }
  float ma = max(ta, t0), mb = min(tb, t1);
  if (mb <= ma) return flatHit ? tp : -1.0;
  if (flatHit && tp < ma) return tp;
  if (oceanVoxels()) {
    float tv = oceanVoxelMarch(o, d, ma, mb, front, gOceanNormal);
    if (tv > 1e-4) return tv;
    gOceanNormal = vec3(0.0, 1.0, 0.0);
    if (ma >= mb) { front = d.y < 0.0; return (flatHit && tp > mb) ? tp : -1.0; }
  }
  float fa = o.y + d.y * ma - (y0 + oceanSwellH(o.xz + d.xz * ma));
  front = fa > 0.0;
  // Pasos según lo que el rayo recorre en horizontal dentro de la franja (la cresta mide ~L)
  float run = (mb - ma) * sqrt(a2);
  int steps = clamp(int(ceil(run / (fu.waterWaves.y * 0.6))), 1, 40);
  float tPrev = ma, fPrev = fa;
  for (int i = 1; i <= steps; ++i) {
    float tc = mix(ma, mb, float(i) / float(steps));
    float fc = o.y + d.y * tc - (y0 + oceanSwellH(o.xz + d.xz * tc));
    if ((fc > 0.0) != (fPrev > 0.0)) {
      float lo = tPrev, hi = tc, flo = fPrev, fhi = fc;
      for (int k = 0; k < 3; ++k) {
        float tm = 0.5 * (lo + hi);
        float fm = o.y + d.y * tm - (y0 + oceanSwellH(o.xz + d.xz * tm));
        if ((fm > 0.0) == (flo > 0.0)) { lo = tm; flo = fm; } else { hi = tm; fhi = fm; }
      }
      float th = lo + (hi - lo) * flo / (flo - fhi);  // secante
      return th > 1e-4 ? th : -1.0;
    }
    tPrev = tc; fPrev = fc;
  }
  front = d.y < 0.0;
  return (flatHit && tp > mb) ? tp : -1.0;
}

void waveField(vec2 x, float footprint, float focusDepth, out vec2 grad, out vec3 hess, out float height) {
  grad = vec2(0.0);
  hess = vec3(0.0);
  height = 0.0;
  float strength = fu.waterWaves.x;
  if (strength <= 0.0) return;
  float dominant = fu.waterWaves.y;
  // Sin repetición: el dominio se deforma con ruido de baja frecuencia y la fuerza de las olas varía
  // por zonas (manchas de agua más calma y más picada, como las ráfagas de viento sobre el mar)
  x = waveWarp(x);
  strength *= mix(0.35, 1.45, windGust(x));
  float lambda = dominant * 3.0;
  float bend = 1.0 - 1.0 / waterIor();
  for (int i = 0; i < WAVE_COUNT; ++i, lambda *= 0.84) {
    float fade = smoothstep(1.5, 3.0, lambda / max(footprint, 1e-5));
    if (fade <= 0.0) break;
    float k = 2.0 * PI / lambda;
    float h1 = fract(sin(float(i) * 12.9898 + 1.3) * 43758.5453);
    float h2 = fract(sin(float(i) * 78.233 + 4.1) * 24634.6345);
    float ang = 0.6 + (h1 - 0.5) * 2.6;
    vec2 dir = vec2(cos(ang), sin(ang));
    float r = log2(lambda / dominant);
    // Cozy: superficie lisa (las ondas cortas se apagan rápido; sin aspecto arrugado)
    float sg = r > 0.0 ? 0.6 : (fu.waterStyle.x > 0.5 ? 0.8 : 3.5);
    float slope = strength * 0.15 * exp(-0.5 * r * r / (sg * sg)) * fade;  // a*k: pendiente máxima
    float ph = k * dot(dir, x) + h2 * 2.0 * PI;
    float w = 1.0;
    if (focusDepth > 0.0) {
      float f = focusDepth * bend * slope * k * 0.5;  // 1 = mitad de la distancia focal de la onda
      w = 1.0 / (1.0 + f * f * f * f);
      if (w < 0.02) continue;  // ya mezclada con las demás: no aporta a las cáusticas
    }
    float c = cos(ph), s = sin(ph);
    grad += slope * c * dir;
    height += slope / k * s;
    hess += (-slope * k * s * w) * vec3(dir.x * dir.x, dir.x * dir.y, dir.y * dir.y);
  }
}

// Normal de la superficie del agua (hacia arriba) en el punto x
vec3 waveNormal(vec2 x, float footprint) {
  vec2 g; vec3 h;
  float ht;
  waveField(x, footprint, 0.0, g, h, ht);
  return normalize(vec3(-g.x, 1.0, -g.y));
}

// Cáusticas: el sol que entra por x con pendiente ∇h llega 'depth' bloques más abajo desplazado
// depth·(1-1/η)·∇h. La intensidad es la inversa del jacobiano de esa proyección (las olas convexas
// concentran la luz). Media ~1 sobre una zona grande; acotada para no crear fireflies.
float physicalCaustic(vec2 x, float depth) {
  if (fu.waterWaves.x <= 0.0 || depth <= 0.0) return 1.0;
  vec2 g; vec3 h;
  float ht;
  waveField(x, 0.0, depth, g, h, ht);
  float s = depth * (1.0 - 1.0 / waterIor());
  float j = (1.0 + s * h.x) * (1.0 + s * h.z) - s * s * h.y * h.y;
  return min(1.0 / max(abs(j), 0.2), 4.0);
}

// --- Estilo cozy / anime -------------------------------------------------------
bool waterCozy() { return fu.waterStyle.x > 0.5; }

vec2 cellHash(ivec2 c) {
  uint st = uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^ 0x5bd1e995u;
  uint a = pcg(st), b = pcg(st);
  return vec2(float(a & 0xFFFFu), float(b & 0xFFFFu)) * (1.0 / 65535.0);
}

// Distancia al borde de la celda de Voronoi más cercana (F2 - F1): 0 en las aristas
// Voronoi: x = distancia al centro más cercano (F1), y = al segundo (F2)
vec2 voronoi2(vec2 x) {
  ivec2 c = ivec2(floor(x));
  vec2 f = fract(x);
  float d1 = 8.0, d2 = 8.0;
  for (int j = -1; j <= 1; ++j)
    for (int i = -1; i <= 1; ++i) {
      vec2 o = vec2(i, j) + 0.1 + 0.8 * cellHash(c + ivec2(i, j));
      float d = length(o - f);
      if (d < d1) { d2 = d1; d1 = d; } else if (d < d2) d2 = d;
    }
  return vec2(d1, d2);
}
float voronoiEdge(vec2 x) { vec2 v = voronoi2(x); return v.y - v.x; }

// Voronoi con distancia real a la arista (dos pasadas, grosor de línea uniforme):
// x = distancia al borde, y = distancia al centro (F1), z = valor al azar de la celda
vec3 voronoiBorder(vec2 x) {
  ivec2 c = ivec2(floor(x));
  vec2 f = fract(x);
  vec2 mr = vec2(0.0);
  ivec2 mc = c;
  float md = 8.0;
  for (int j = -1; j <= 1; ++j)
    for (int i = -1; i <= 1; ++i) {
      ivec2 cc = c + ivec2(i, j);
      vec2 r = vec2(i, j) + 0.1 + 0.8 * cellHash(cc) - f;
      float d = dot(r, r);
      if (d < md) { md = d; mr = r; mc = cc; }
    }
  float be = 8.0;
  for (int j = -2; j <= 2; ++j)
    for (int i = -2; i <= 2; ++i) {
      ivec2 cc = mc + ivec2(i, j);
      vec2 r = vec2(cc - c) + 0.1 + 0.8 * cellHash(cc) - f;
      vec2 dr = r - mr;
      if (dot(dr, dr) > 1e-6) be = min(be, dot(0.5 * (mr + r), normalize(dr)));
    }
  return vec3(be, sqrt(md), cellHash(mc + ivec2(31, 17)).x);
}

// Deformación suave y barata del dominio (las celdas no son polígonos rectos)
vec2 cozyWarp(vec2 q) {
  q += 0.22 * vec2(sin(q.y * 1.9 + sin(q.x * 0.7) * 1.3), sin(q.x * 1.7 + sin(q.y * 0.9) * 1.1));
  // FoamNoise curva las aristas de las celdas (sin tramos rectos)
  return q + (vec2(foamNoise(q * 0.45, 1.0), foamNoise(q * 0.45 + 7.3, 2.0)) - 0.5) * 0.75;
}

// Cáusticas estilizadas: red de líneas blancas (aristas de Voronoi), como en el agua de los
// juegos cozy. Media cercana a 1.
// PARA CLAUDE (2026-12-20, Bryan, segunda pasada): quitar del todo la dependencia de depth
// (primera pasada) hizo que la red se leyera como calcomanía blanca pegada encima: Bryan quiere
// el patrón constante en todo el océano PERO sutil y con profundidad, como en su captura
// original. Compromiso: la línea se ensancha y pierde contraste con la profundidad (eso es lo
// que da la sensación de estar bajo el agua, junto con la absorción del medio que ya tiñe la
// luz transmitida), pero con suelo (depthFade >= 0.4) para que nunca desaparezca ni reaparezca
// el corte. Contraste total bajado de 0.8+2.2 a 0.88+1.4. Si Bryan lo quiere aún más sutil,
// bajar el 1.4; si lo quiere más presente en lo profundo, subir el suelo 0.4. La espuma de
// crestas/orilla va aparte y no se tocó.
float cozyCaustic(vec2 x, float depth) {
  float cell = max(fu.waterWaves.y * 0.45, 0.4);
  vec2 q = cozyWarp(x / cell);
  float e = voronoiEdge(q);
  float width = 0.07 + min(depth, 24.0) * 0.008;
  float line = 1.0 - smoothstep(width * 0.5, width, e);
  float depthFade = 0.4 + 0.6 * exp(-depth * 0.05);
  float fade = clamp(fu.waterWaves.x * 3.0, 0.0, 1.0);
  return 0.88 + 1.4 * line * fade * depthFade;
}

bool gShadowCaustics = true;  // las sombras proyectan cáusticas (se apaga en dispersiones múltiples)
bool gVolumeCaustics = false; // la sombra sale de un punto del volumen (no del fondo)

float causticFactor(vec2 x, float depth) {
  float c = waterCaustics();
  if (c <= 0.0 || !gShadowCaustics) return 1.0;
  if (waterPixel()) x = texelSnap(x);
  // La red cozy se dibuja en el fondo; dentro del volumen (agua abierta) serían celdas flotando, así
  // que ahí se usan las cáusticas físicas suaves (rayos de luz)
  float f = (waterCozy() && !gVolumeCaustics) ? cozyCaustic(x, depth) : physicalCaustic(x, depth);
  return max(1.0 + c * (f - 1.0), 0.0);
}

// Henyey-Greenstein: cosT entre la dirección de propagación de entrada y la de salida
float hgPhase(float cosT, float g) {
  float d = 1.0 + g * g - 2.0 * g * cosT;
  return 0.25 * INV_PI * (1.0 - g * g) / (d * sqrt(max(d, 1e-8)));
}
vec3 sampleHG(vec3 dir, float g, vec2 u) {
  float cosT;
  if (abs(g) < 1e-3) cosT = 1.0 - 2.0 * u.x;
  else {
    float sq = (1.0 - g * g) / (1.0 - g + 2.0 * g * u.x);
    cosT = clamp((1.0 + g * g - sq * sq) / (2.0 * g), -1.0, 1.0);
  }
  float sinT = sqrt(max(0.0, 1.0 - cosT * cosT)), phi = 2.0 * PI * u.y;
  vec3 t, b; orthoBasis(dir, t, b);
  return normalize(t * (cos(phi) * sinT) + b * (sin(phi) * sinT) + dir * cosT);
}

// Niebla (luz volumétrica): densidad fog.w * exp(-(y - base) / H), con H = fogParams.y (0 = homogénea)
float fogSigmaAt(float y) {
  float H = fu.fogParams.y;
  return H <= 0.0 ? fu.fog.w : fu.fog.w * exp(clamp(-(y - fu.fogParams.z) / H, -60.0, 20.0));
}
// Profundidad óptica de la niebla en el tramo [0, t] desde o en la dirección d (forma cerrada con
// densidad exponencial en altura)
float fogOpticalDepth(vec3 o, vec3 d, float t) {
  float sig0 = fogSigmaAt(o.y);
  if (fu.fogParams.y <= 0.0) return sig0 * t;
  float k = d.y / fu.fogParams.y;
  return abs(k * t) < 1e-4 ? sig0 * t : sig0 * (1.0 - exp(-k * t)) / k;
}

// Albedo aproximado del agua profunda (guía de los denoisers)
vec3 waterGuideAlbedo() {
  float s = waterScattering();
  return clamp(s / (s + waterAbsorption() + 1e-4), 0.0, 1.0) * 0.3 + 0.02;
}

// Un rayo de sombra que sale del agua en x (tras 'depth' bloques dentro) hacia d: Fresnel + cáusticas
float waterExitTransmittance(vec3 d, vec3 x, float depth) {
  float cosI = clamp(abs(d.y), 0.0, 1.0);
  return (1.0 - fresnelDielectric(cosI, 1.0 / waterIor())) * causticFactor(x.xz, depth);
}

vec3 triNormalRaw(uint tri) {
  Vertex a = vtx(indices[tri * 3u + 0u]);
  Vertex b = vtx(indices[tri * 3u + 1u]);
  Vertex c = vtx(indices[tri * 3u + 2u]);
  return cross(b.pos - a.pos, c.pos - a.pos);
}

// Con océano, el agua de bloques que queda por debajo de su superficie es el mismo medio: se ignora
bool waterUnderOcean(float y) { return oceanOn() && y < oceanY() + 0.05; }

// Transmitancia de una superficie translúcida atravesada por un rayo de sombra.
vec3 surfaceTransmittance(Material m, vec4 tex) {
  if (m.type == MAT_WATER) {
    vec3 tint = m.baseColor.rgb / max(maxComp(m.baseColor.rgb), 1e-4);
    return 0.96 * mix(vec3(1.0), tint, 0.35);
  }
  // cristal tintado: a mayor alpha, más color del vidrio
  return 0.96 * mix(vec3(1.0), tex.rgb, clamp(tex.a, 0.0, 1.0));
}

// ¿El candidato (geometría no opaca) cuenta como impacto para el rayo de cámara/rebote?
bool acceptCandidate(uint tri, vec2 bary, float hitY) {
  Material m = triMat(tri);
  if (m.type == MAT_WATER) return !waterUnderOcean(hitY);
  vec4 t = texel(m, triUV(tri, bary));
  if (m.type == MAT_CUTOUT) return t.a >= m.alphaCutoff;
  return t.a > 0.02;  // cristal
}

// Impacto más cercano. Con océano activo, tri = OCEAN_TRI si lo primero que toca es su superficie.
bool traceClosest(vec3 o, vec3 d, float tmax, out uint tri, out vec2 bary, out float t, out bool front) {
  rayQueryEXT rq;
  rayQueryInitializeEXT(rq, tlas, gl_RayFlagsNoneEXT, 0xFF, o, 0.0, d, tmax);
  while (rayQueryProceedEXT(rq)) {
    if (rayQueryGetIntersectionTypeEXT(rq, false) == gl_RayQueryCandidateIntersectionTriangleEXT) {
      uint ct = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, false)),
                          uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, false)));
      float ty = o.y + d.y * rayQueryGetIntersectionTEXT(rq, false);
      if (acceptCandidate(ct, rayQueryGetIntersectionBarycentricsEXT(rq, false), ty))
        rayQueryConfirmIntersectionEXT(rq);
    }
  }
  bool hit = rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT;
  float tHit = hit ? rayQueryGetIntersectionTEXT(rq, true) : tmax;
  if (oceanOn()) {
    bool fo;
    float tp = oceanIntersect(o, d, tHit, fo);
    if (tp > 0.0) {
      tri = OCEAN_TRI; bary = vec2(0.0); t = tp; front = fo;
      return true;
    }
  }
  if (!hit) return false;
  tri   = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)),
                    uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, true)));
  bary  = rayQueryGetIntersectionBarycentricsEXT(rq, true);
  t     = tHit;
  front = rayQueryGetIntersectionFrontFaceEXT(rq, true);
  return true;
}

// ---------------------------------------------------------------------------
// Nubes estilizadas (como las de Rethinking Voxels): una capa de celdas cuadradas como las nubes de
// Minecraft, generadas con ruido por celda (no la textura del juego), extruidas con aristas redondeadas.
// Forma = unión de las celdas ocupadas; la distancia a su borde solo depende de las 8 vecinas, así que
// se recorre la capa con un DDA 2D y solo se hace sphere tracing dentro de las celdas ocupadas.
bool cloudsOn() { return (fu.flags & FLAG_CLOUDS) != 0u; }

float cloudHash(ivec2 c) {
  uint h = uint(c.x) * 1664525u ^ (uint(c.y) * 1013904223u + 0x9e3779b9u);
  h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
  return float(h) * (1.0 / 4294967295.0);
}
float cloudNoise(vec2 x) {
  vec2 i = floor(x), f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  ivec2 c = ivec2(i);
  return mix(mix(cloudHash(c), cloudHash(c + ivec2(1, 0)), f.x),
             mix(cloudHash(c + ivec2(0, 1)), cloudHash(c + ivec2(1, 1)), f.x), f.y);
}
// Densidad de la celda: ruido de baja frecuencia (grupos de celdas) + detalle
float cloudDensity(ivec2 c) {
  vec2 x = vec2(c);
  return 0.62 * cloudNoise(x * 0.21 + vec2(17.3, 3.1)) + 0.38 * cloudNoise(x * 0.57 + vec2(5.7, 41.9));
}
// Pisos de la celda (0 = vacía, hasta 3): la cobertura fija el umbral del primero y el centro de cada
// grupo, más denso, sube en escalones como una nube de algodón hecha de bloques
const int kCloudTiers = 3;
const float kCloudTierRise = 0.75;  // cada piso suma 0.75 del grosor
int cloudTiers(ivec2 c) {
  float cov = fu.cloudParams.w, th = 1.0 - cov, n = cloudDensity(c);
  if (n <= th) return 0;
  return 1 + int(min(floor((n - th) / max(0.22 * cov, 0.01)), float(kCloudTiers - 1)));
}
float cloudTop(int k) { return fu.cloudParams.x + fu.cloudParams.y * (1.0 + kCloudTierRise * float(k)); }
float cloudMaxTop() { return cloudTop(kCloudTiers - 1); }
// Bits 2k..2k+1: pisos de la vecina k (dx, dz) en el orden de kCloudNb; bits 16-17: los de la celda
const ivec2 kCloudNb[8] = ivec2[8](ivec2(-1, -1), ivec2(0, -1), ivec2(1, -1), ivec2(-1, 0),
                                   ivec2(1, 0), ivec2(-1, 1), ivec2(0, 1), ivec2(1, 1));
uint cloudPack(ivec2 c, int own) {
  uint m = uint(own) << 16u;
  for (int k = 0; k < 8; ++k) m |= uint(cloudTiers(c + kCloudNb[k])) << uint(2 * k);
  return m;
}
int cloudNbTiers(uint pack, int k) { return int((pack >> uint(2 * k)) & 3u); }
// Distancia 2D, desde dentro de la celda (q relativo a su centro), al borde de la región de celdas con
// más de t pisos: paredes de las vecinas laterales sin el piso (esquinas convexas redondeadas con radio
// rho) y esquinas cóncavas (diagonal sin el piso con sus dos laterales con él). Solo paredes, nunca
// cajas sueltas, para que una pared recta que cruza varias celdas no tenga muescas en las fronteras.
float cloudInDist(vec2 q, uint pack, int t, float hs, float rho) {
  const float big = 1e9;
  float aL = cloudNbTiers(pack, 3) > t ? big : q.x + hs;
  float aR = cloudNbTiers(pack, 4) > t ? big : hs - q.x;
  float aB = cloudNbTiers(pack, 1) > t ? big : q.y + hs;
  float aT = cloudNbTiers(pack, 6) > t ? big : hs - q.y;
  vec2 a = vec2(min(aL, aR), min(aB, aT));
  float d = (a.x < rho && a.y < rho) ? rho - length(rho - a) : min(a.x, a.y);
  // Esquinas cóncavas: diagonales 0,2,5,7 con sus laterales (3,1), (4,1), (3,6), (4,6)
  if (cloudNbTiers(pack, 0) <= t && aL >= big && aB >= big) d = min(d, length(q + vec2(hs, hs)));
  if (cloudNbTiers(pack, 2) <= t && aR >= big && aB >= big) d = min(d, length(q - vec2(hs, -hs)));
  if (cloudNbTiers(pack, 5) <= t && aL >= big && aT >= big) d = min(d, length(q - vec2(-hs, hs)));
  if (cloudNbTiers(pack, 7) <= t && aR >= big && aT >= big) d = min(d, length(q - vec2(hs, hs)));
  return d;
}
// Distancia con signo a la nube dentro de la celda ocupada 'c': unión (min) de sus pisos. El piso t es
// la región de celdas con más de t pisos, extruida desde la base, con cantos redondeados de radio hasta
// medio grosor, el mismo en todos los pisos. Sin smooth-min: con paredes coplanares de dos pisos las
// abombaría solo en las celdas del piso alto y dejaría un escalón en la frontera.
float cloudSdf(vec3 p, ivec2 c, uint pack) {
  float s = fu.cloudParams.z, base = fu.cloudParams.x;
  float r = clamp(fu.cloudParams2.x, 0.0, 1.0) * 0.49 * min(s, fu.cloudParams.y);
  vec2 q = p.xz - (vec2(c) + 0.5) * s;
  int own = int((pack >> 16u) & 3u);
  float d = 1e30;
  for (int t = 0; t < own; ++t) {
    float halfH = 0.5 * (cloudTop(t) - base);
    vec2 w = vec2(r - min(cloudInDist(q, pack, t, 0.5 * s, r), s), abs(p.y - (base + halfH)) - (halfH - r));
    d = min(d, min(max(w.x, w.y), 0.0) + length(max(w, 0.0)) - r);
  }
  return d;
}
// Primer impacto con la capa de nubes en [0, tMax]; devuelve t, la celda y su máscara (para la normal)
bool traceClouds(vec3 ro, vec3 rd, float tMax, out float tc, out ivec2 cellHit, out uint maskHit) {
  tc = 0.0; cellHit = ivec2(0); maskHit = 0u;
  float y0 = fu.cloudParams.x, y1 = cloudMaxTop(), s = fu.cloudParams.z;
  float t0, t1;
  if (abs(rd.y) < 1e-6) {
    if (ro.y < y0 || ro.y > y1) return false;
    t0 = 0.0; t1 = tMax;
  } else {
    float ta = (y0 - ro.y) / rd.y, tb = (y1 - ro.y) / rd.y;
    t0 = max(min(ta, tb), 0.0); t1 = min(max(ta, tb), tMax);
  }
  t1 = min(t1, 8000.0);  // más lejos ya se funden con el cielo
  if (t0 >= t1) return false;
  vec3 p0 = ro + rd * t0;
  ivec2 cell = ivec2(floor(p0.xz / s));
  vec2 dxz = rd.xz;
  ivec2 stp = ivec2(sign(dxz));
  vec2 inv = vec2(abs(dxz.x) > 1e-8 ? 1.0 / dxz.x : 1e30, abs(dxz.y) > 1e-8 ? 1.0 / dxz.y : 1e30);
  vec2 bound = (vec2(cell) + vec2(greaterThan(dxz, vec2(0.0)))) * s;
  vec2 tNext = vec2(stp.x != 0 ? t0 + (bound.x - p0.x) * inv.x : 1e30, stp.y != 0 ? t0 + (bound.y - p0.z) * inv.y : 1e30);
  vec2 tDelta = vec2(stp.x != 0 ? s * abs(inv.x) : 1e30, stp.y != 0 ? s * abs(inv.y) : 1e30);
  float tStart = t0;
  for (int i = 0; i < 128; ++i) {
    float tEnd = min(min(tNext.x, tNext.y), t1);
    int own = cloudTiers(cell);
    if (own > 0) {
      uint mask = cloudPack(cell, own);
      float t = tStart;
      for (int j = 0; j < 32 && t <= tEnd; ++j) {
        float d = cloudSdf(ro + rd * t, cell, mask);
        if (d < 0.004 + 0.0015 * t) { tc = t; cellHit = cell; maskHit = mask; return true; }
        t += max(d, 0.02);
      }
    }
    if (tEnd >= t1) break;
    if (tNext.x < tNext.y) { cell.x += stp.x; tStart = tNext.x; tNext.x += tDelta.x; }
    else                   { cell.y += stp.y; tStart = tNext.y; tNext.y += tDelta.y; }
  }
  return false;
}
vec3 cloudNormal(vec3 p, ivec2 c, uint mask) {
  const float e = 0.05;
  return normalize(vec3(cloudSdf(p + vec3(e, 0, 0), c, mask) - cloudSdf(p - vec3(e, 0, 0), c, mask),
                        cloudSdf(p + vec3(0, e, 0), c, mask) - cloudSdf(p - vec3(0, e, 0), c, mask),
                        cloudSdf(p + vec3(0, 0, e), c, mask) - cloudSdf(p - vec3(0, 0, e), c, mask)));
}
// Sombra de las nubes en un rayo hacia arriba: se mira la nube en el plano medio de la capa, con un
// borde suave de un bloque (sombras de nubes redondeadas sobre el terreno)
float cloudTransmittance(vec3 o, vec3 d, float tmax) {
  if (d.y <= 1e-4) return 1.0;
  float tm = (fu.cloudParams.x + 0.5 * fu.cloudParams.y - o.y) / d.y;
  if (tm <= 0.0 || tm > tmax) return 1.0;
  vec3 p = o + d * tm;
  ivec2 c = ivec2(floor(p.xz / fu.cloudParams.z));
  int own = cloudTiers(c);
  if (own == 0) return 1.0;
  float sd = cloudSdf(p, c, cloudPack(c, own));
  return 1.0 - fu.cloudParams2.y * smoothstep(0.5, -0.5, sd);
}

// ---------------------------------------------------------------------------
// Mundo esférico (petit planet), como los shaders de "mundo curvo": el mundo visto baja
// |xz - centro|^2 / (2R), así que todo (estructura, océano, nubes) cae hacia el borde del planeta.
// No se deforma la geometría: el rayo de cámara es una recta en el mundo curvado, que en el mundo
// plano es una parábola, y se traza por tramos rectos. La luz (sombras, rebotes difusos) se calcula
// en el mundo plano. Las coordenadas xz son las mismas en los dos; solo cambia la Y.
// Constante de especialización: solo los pipelines del mundo esférico la ponen a true; en los demás el
// driver elimina todo este código (si no, el bucle de tramos le cuesta ~20 % al path tracer aunque no se use)
layout(constant_id = 0) const bool kCurvedWorld = false;
bool curveOn() { return kCurvedWorld && (fu.flags & FLAG_CURVE) != 0u; }
float curveDrop(vec2 xz) { vec2 q = xz - fu.curveParams.xy; return dot(q, q) * fu.curveParams.z; }
vec3 curveToFlat(vec3 pb) { return vec3(pb.x, pb.y + curveDrop(pb.xz), pb.z); }
vec3 curveToBent(vec3 pf) { return vec3(pf.x, pf.y - curveDrop(pf.xz), pf.z); }
// Direcciones en un punto (derivada de y' = y - drop(xz))
vec3 curveDirToBent(vec3 pf, vec3 df) {
  return normalize(vec3(df.x, df.y - 2.0 * fu.curveParams.z * dot(pf.xz - fu.curveParams.xy, df.xz), df.z));
}
vec3 curveDirToFlat(vec3 pb, vec3 db) {
  return normalize(vec3(db.x, db.y + 2.0 * fu.curveParams.z * dot(pb.xz - fu.curveParams.xy, db.xz), db.z));
}
// Largo del tramo para que la cuerda no se separe de la parábola (y = ... + e s^2) más que la
// tolerancia: 0.03 bloques + 0.15 % de la distancia (parecido en píxeles cerca y lejos)
float curveStep(vec3 db, float s) {
  float e = dot(db.xz, db.xz) * fu.curveParams.z;
  return max(sqrt(4.0 * (0.03 + 0.0015 * s) / max(e, 1e-12)), 0.5);
}
// Ya no queda nada delante: la parábola sube y está por encima de la escena, el océano y las nubes
bool curveDone(vec3 ob, vec3 db, float s) {
  float slope = db.y + 2.0 * fu.curveParams.z * dot(ob.xz + db.xz * s - fu.curveParams.xy, db.xz);
  return slope >= 0.0 && curveToFlat(ob + db * s).y > fu.curveParams.w;
}
// Lo que ve un rayo de cámara (o su reflejo especular). Recto: un solo tramo infinito desde (ob, db).
// Curvado: (ob, db) es una recta del mundo curvado y se traza por tramos en el plano. Un único punto
// de trazado (traceClosest y nubes) para no duplicar código en el bucle del path tracer.
// Devuelve 0 = nada (cielo), 1 = geometría u océano, 2 = nube. En 1, ro/rd son un origen y la
// tangente en el impacto con ro + rd * t = punto de impacto (recto: ob/db); en 2, ro/rd son el
// tramo. sPre = distancia recorrida antes de ese tramo (recto: 0). Las nubes en recto solo si no
// hay geometría (están detrás de todo).
// Mundo esférico: si la cámara queda dentro de la capa de nubes curvada (pasa al alejarse del centro),
// se abre un hueco a su alrededor para que vea hacia fuera; fuera de la capa, 0 (sin hueco)
float curveCloudHole() {
  vec3 cam = fu.viewInverse[3].xyz;
  float drop = curveDrop(cam.xz), cs = fu.cloudParams.z;
  bool inside = cam.y > fu.cloudParams.x - drop - cs && cam.y < cloudMaxTop() - drop + cs;
  return inside ? 2.5 * cs : 0.0;
}
// cloudSkip: las nubes a menos de esa distancia del origen no cuentan (hueco alrededor de la cámara)
int traceView(bool curved, vec3 ob, vec3 db, bool clouds, float cloudSkip, out vec3 ro, out vec3 rd, out uint tri,
              out vec2 bary, out float t, out bool front, out float sPre, out ivec2 cc, out uint cm) {
  tri = 0u; bary = vec2(0.0); t = 0.0; front = true; sPre = 0.0; cc = ivec2(0); cm = 0u;
  ro = ob; rd = db;
  vec3 a = curved ? curveToFlat(ob) : ob;
  float s = 0.0;
  [[dont_unroll]] for (int i = 0; i < 160; ++i) {
    vec3 dir = db, b = a;
    float len = 1e30, s1 = s;
    bool last = true;
    if (curved) {
      float L = curveStep(db, s);
      last = L > 2e4 || s > 1e5;  // casi vertical o ya muy lejos: el resto es una recta
      s1 = s + L;
      if (last) dir = curveDirToFlat(ob + db * s, db);
      else { b = curveToFlat(ob + db * s1); vec3 ab = b - a; len = length(ab); dir = ab / len; }
    }
    bool hit = traceClosest(a, dir, len, tri, bary, t, front);
    float tc, off = max(cloudSkip - s, 0.0), tEnd = hit ? t : min(len, 1e5);
    if (clouds && (curved || !hit) && off < tEnd && traceClouds(a + dir * off, dir, tEnd - off, tc, cc, cm)) {
      ro = a; rd = dir; t = tc + off; sPre = s;
      return 2;
    }
    if (hit) {
      if (curved) {
        vec3 ph = a + dir * t;
        rd = curveDirToFlat(curveToBent(ph), db);
        ro = ph - rd * t;
        sPre = s;
      }
      return 1;
    }
    if (last || curveDone(ob, db, s1)) break;
    s = s1; a = b;
  }
  return 0;
}
// Primer impacto opaco (sin alpha test ni océano) de un rayo de cámara, recto o curvado (bordes)
bool traceViewOpaque(bool curved, vec3 ob, vec3 db, out vec3 ph) {
  ph = vec3(0.0);
  vec3 a = curved ? curveToFlat(ob) : ob;
  float s = 0.0;
  [[dont_unroll]] for (int i = 0; i < 160; ++i) {
    vec3 dir = db, b = a;
    float len = 1e30, s1 = s;
    bool last = true;
    if (curved) {
      float L = curveStep(db, s);
      last = L > 2e4 || s > 1e5;
      s1 = s + L;
      if (last) dir = curveDirToFlat(ob + db * s, db);
      else { b = curveToFlat(ob + db * s1); vec3 ab = b - a; len = length(ab); dir = ab / len; }
    }
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, tlas, gl_RayFlagsOpaqueEXT, 0xFF, a, 0.0, dir, len);
    while (rayQueryProceedEXT(rq)) {}
    if (rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT) {
      ph = a + dir * rayQueryGetIntersectionTEXT(rq, true);
      return true;
    }
    if (last || curveDone(ob, db, s1)) break;
    s = s1; a = b;
  }
  return false;
}

// Visibilidad con transmitancia: el cristal tintado y el agua colorean las sombras. El agua absorbe
// según la distancia recorrida dentro (espesor óptico: cada cara de agua que entra resta su t y cada
// una que sale la suma, en cualquier orden) y al salir proyecta cáusticas.
vec3 traceShadow(vec3 o, vec3 d, float tmax) {
  const bool fullWater = (fu.flags & FLAG_WATER_REFL) != 0u;
  vec3 T = vec3(1.0);
  float waterLen = 0.0;
  rayQueryEXT rq;
  rayQueryInitializeEXT(rq, tlas, gl_RayFlagsTerminateOnFirstHitEXT, 0xFF, o, 0.0, d, tmax);
  while (rayQueryProceedEXT(rq)) {
    if (rayQueryGetIntersectionTypeEXT(rq, false) == gl_RayQueryCandidateIntersectionTriangleEXT) {
      uint ct = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, false)),
                          uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, false)));
      Material m = triMat(ct);
      if (m.type == MAT_WATER) {
        float tc = rayQueryGetIntersectionTEXT(rq, false);
        vec3 x = o + d * tc;
        if (waterUnderOcean(x.y)) continue;
        if (fullWater) {
          vec3 n = triNormalRaw(ct);
          bool entering = dot(n, d) < 0.0;
          waterLen += entering ? -tc : tc;
          if (!entering) {
            // Sale por la cara de arriba: cáusticas de las olas; por un lateral solo Fresnel
            bool top = n.y > 0.9 * length(n);
            T *= top ? waterExitTransmittance(d, x, tc) : 1.0 - fresnelDielectric(abs(dot(d, normalize(n))), 1.0 / waterIor());
          }
        } else {
          T *= surfaceTransmittance(m, texel(m, triUV(ct, rayQueryGetIntersectionBarycentricsEXT(rq, false))));
        }
        continue;
      }
      vec4 tx = texel(m, triUV(ct, rayQueryGetIntersectionBarycentricsEXT(rq, false)));
      if (m.type == MAT_CUTOUT) {
        if (tx.a >= m.alphaCutoff) rayQueryConfirmIntersectionEXT(rq);
      } else if (tx.a > 0.02) {
        T *= surfaceTransmittance(m, tx);
        if (maxComp(T) < 1e-3) { T = vec3(0.0); rayQueryTerminateEXT(rq); }
      }
    }
  }
  if (rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT) return vec3(0.0);
  // Océano: tramo del rayo por debajo de su superficie
  if (oceanOn()) {
    float h = oceanY() - o.y;
    if (h > 0.0) {             // el origen está bajo el agua
      if (d.y <= 1e-6) return vec3(0.0);  // hacia abajo u horizontal: agua sin fondo
      float tp = h / d.y;
      if (tp < tmax) T *= waterExitTransmittance(d, o + d * tp, tp);
      waterLen += min(tp, tmax);
    } else if (d.y < -1e-6) {  // desde fuera hacia abajo (una luz bajo el agua)
      float tp = h / d.y;
      if (tp < tmax) {
        T *= 1.0 - fresnelDielectric(-d.y, 1.0 / waterIor());
        waterLen += tmax - tp;
      }
    }
  }
  if (cloudsOn()) T *= cloudTransmittance(o, d, tmax);
  return T * exp(-waterAbsorption() * max(waterLen, 0.0));
}

// Bordes iluminados (como el modo "Dungeons" de Super Duper Vanilla), en espacio de pantalla:
// rayos de cámara a ±styleParams.y píxeles del punto visible p (normal n). Si alguno cae por
// detrás del plano de la cara (o al cielo), p está junto a un canto convexo o una silueta. Las
// esquinas interiores dan vecinos por delante del plano y no se marcan. El grosor es en píxeles,
// igual cerca que lejos.
bool screenEdge(vec3 p, vec3 n) {
  vec3 cam = fu.viewInverse[3].xyz;
  mat3 V = mat3(fu.viewInverse);
  vec3 pv = curveOn() ? curveToBent(p) : p;   // donde lo ve la cámara (mundo esférico)
  vec3 v = transpose(V) * normalize(pv - cam);  // dirección en espacio de vista
  if (v.z > -1e-4) return false;
  vec4 tc = fu.projInverse * vec4(1.0, 1.0, 1.0, 1.0);
  vec3 tv = tc.xyz / tc.w;
  vec2 tanH = tv.xy / -tv.z;                     // semiancho del frustum (con su signo)
  vec2 ndc = (v.xy / -v.z) / tanH;
  vec2 step = 2.0 * fu.styleParams.y / vec2(fu.renderSize);
  float dist = distance(pv, cam);
  float tol = 0.01 + 0.002 * dist;
  for (int k = 0; k < 4; ++k) {
    vec2 o = k < 2 ? vec2(step.x * (k == 0 ? 1.0 : -1.0), 0.0) : vec2(0.0, step.y * (k == 2 ? 1.0 : -1.0));
    vec2 q = ndc + o;
    vec3 d = normalize(V * vec3(q * tanH, -1.0));
    // Rayo opaco (sin alpha test ni océano): barato, y los huecos de las hojas no cuentan como cantos
    if (curveOn()) {
      vec3 ph;
      if (!traceViewOpaque(true, cam, d, ph) || dot(ph - p, n) < -tol) return true;
      continue;
    }
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, tlas, gl_RayFlagsOpaqueEXT, 0xFF, cam, 0.0, d, 1e30);
    while (rayQueryProceedEXT(rq)) {}
    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionNoneEXT) return true;  // silueta contra el cielo
    float t = rayQueryGetIntersectionTEXT(rq, true);
    if (dot(cam + d * t - p, n) < -tol) return true;
  }
  return false;
}

// Distancia a lo sólido (opaco, recortado con alpha o cristal) a lo largo de d; ignora el agua
float probeSolid(vec3 o, vec3 d, float tmax) {
  rayQueryEXT rq;
  rayQueryInitializeEXT(rq, tlas, gl_RayFlagsNoneEXT, 0xFF, o, 0.0, d, tmax);
  while (rayQueryProceedEXT(rq)) {
    if (rayQueryGetIntersectionTypeEXT(rq, false) == gl_RayQueryCandidateIntersectionTriangleEXT) {
      uint ct = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, false)),
                          uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, false)));
      Material m = triMat(ct);
      if (m.type == MAT_WATER) continue;
      if (m.type == MAT_CUTOUT) {
        vec4 tx = texel(m, triUV(ct, rayQueryGetIntersectionBarycentricsEXT(rq, false)));
        if (tx.a < m.alphaCutoff) continue;
      }
      rayQueryConfirmIntersectionEXT(rq);
    }
  }
  return rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT
             ? rayQueryGetIntersectionTEXT(rq, true) : tmax;
}

// Red de espuma: celdas de agua redondeadas separadas por espuma blanca. t = 0 junto a la orilla
// (red gruesa) .. 1 lejos (los huecos crecen hasta que la red desaparece).
float foamCells(vec2 x, float t) {
  vec3 vb = voronoiBorder(cozyWarp(x));
  float rad = mix(0.3, 0.72, t) * (0.9 + 0.2 * vb.z);
  float hole = (1.0 - smoothstep(rad - 0.03, rad + 0.03, vb.y)) * smoothstep(0.02, 0.05, vb.x);
  return (1.0 - hole) * (1.0 - step(0.999, t));
}

// Espuma de orilla en el punto p de la superficie (hacia arriba): distancia a lo sólido justo bajo
// la superficie en 8 direcciones. Borde blanco grueso pegado a la arena (la punta de la ola que
// llega a la playa) y detrás un encaje fino de venas que se adelgaza mar adentro.
float shoreFoam(vec3 p) {
  float amount = waterFoamAmount();
  if (amount <= 0.0) return 0.0;
  const float R = 3.0;
  vec3 o = vec3(p.x, p.y - 0.1, p.z);
  float dist = R;
  for (int k = 0; k < 8; ++k) {
    float a = float(k) * (PI * 0.25);
    dist = min(dist, probeSolid(o, vec3(cos(a), 0.0, sin(a)), dist));
  }
  if (dist >= R) return 0.0;
  // Borde: ancho que ondula despacio a lo largo de la costa
  float wob = foamNoise(p.xz * 0.3, 21.0) - 0.5;
  float edge = 0.2 + 0.25 * amount + 0.2 * wob;
  float rim = 1.0 - smoothstep(edge - 0.02, edge + 0.02, dist);
  // Encaje detrás del borde
  float len = (0.35 + 0.75 * amount) * (0.75 + 0.5 * foamNoise(p.xz * 0.12, 23.0));
  float tt = clamp((dist - edge) / len, 0.0, 1.0);
  float lace = foamCells(p.xz * 2.2, tt) * step(edge, dist);
  return max(rim, lace);
}

// Distancia a la primera cara de agua a lo largo de d (cualquier orientación)
float probeWater(vec3 o, vec3 d, float tmax) {
  rayQueryEXT rq;
  rayQueryInitializeEXT(rq, tlas, gl_RayFlagsNoneEXT, 0xFF, o, 0.0, d, tmax);
  while (rayQueryProceedEXT(rq)) {
    if (rayQueryGetIntersectionTypeEXT(rq, false) == gl_RayQueryCandidateIntersectionTriangleEXT) {
      uint ct = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, false)),
                          uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, false)));
      if (triMat(ct).type == MAT_WATER) rayQueryConfirmIntersectionEXT(rq);
    }
  }
  return rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT
             ? rayQueryGetIntersectionTEXT(rq, true) : tmax;
}

// Encaje de espuma: venas por las aristas de Voronoi y agujeros redondos (burbujas) en las celdas
float foamLace(vec2 x, float coverage) {
  vec2 v = voronoi2(cozyWarp(x));
  float veins = 1.0 - smoothstep(0.0, 0.09, v.y - v.x);
  float holes = smoothstep(0.10, 0.17, v.x);
  return clamp(coverage + veins * 0.55, 0.0, 1.0) * mix(1.0, holes, smoothstep(0.6, 1.0, coverage));
}

// Crestas de espuma (océano): manchas irregulares (ruido fractal sesgado por la altura de las olas
// grandes y por el viento) con núcleo blanco, agujeros redondos de burbuja y venas finas alrededor.
// Tramado por texel de un nivel continuo lv (0..2) a 0, 1 o 2. Umbral de la secuencia R2 (casi
// ruido azul: irregular, parecido a Floyd-Steinberg, que aquí no se puede porque cada texel se
// calcula por separado). En el espacio del mundo: el patrón se queda pegado al agua
int waterDitherLevel(float lv, ivec2 t) {
  float thr = fract(0.5 + float(t.x) * 0.7548776662 + float(t.y) * 0.5698402910);
  return int(clamp(floor(lv + thr), 0.0, 2.0));
}

vec2 whitecapFoam(vec2 x) {
  float amount = waterWhitecapAmount();
  if (amount <= 0.0 || fu.waterWaves.x <= 0.0) return vec2(0.0);
  float L = fu.waterWaves.y;
  // Todo sigue al viento (la misma dirección media que las olas): crestas largas perpendiculares
  const vec2 side = vec2(-0.5646425, 0.8253356);
  vec2 xw = waveWarp(x);
  float spacing = L * 3.0;
  // Las crestas del oleaje (las mismas que desplazan la superficie)
  float ph = swellPhase(xw);
  float band = floor(ph);
  float fb = cellHash(ivec2(int(band), 911)).x;
  // Cada cresta lleva su espuma a lo largo: el grosor varía suave con un ruido en la dirección de
  // la cresta (distinto en cada una) y donde se acaba se afina en punta, sin tramos sueltos
  float along = dot(xw, side) / (L * 3.2);
  float gust = windGust(xw);
  // Todas las crestas llevan espuma de grosor parecido; solo hay huecos ocasionales (en punta)
  float wn = foamFbm(vec2(along, fb * 37.0), 51.0, 2) + (gust - 0.5) * 0.12;
  float gapT = 0.38 - 0.3 * amount;
  float size = smoothstep(0.45, 0.75, wn);
  float prof = smoothstep(gapT, gapT + 0.12, wn) * mix(0.55, 1.0, size);
  float present = step(1e-3, prof);
  vec2 hs = vec2(0.0, size);
  // Distancia (en bloques) a la cresta, + hacia donde va la ola; el centro va adelantado (media luna)
  float d = (fract(ph) - 0.5) * spacing + 0.6 * prof * prof;
  // Borde frontal que ondula suave con un festoneado fino (igual en todas las crestas)
  float wob = (foamNoise(x / (L * 0.25), 3.0) - 0.5) * 0.3;
  float scallop = (foamNoise(x / (L * 0.07), 13.0) - 0.5) * 0.08;
  float width = (0.25 + (0.45 + 0.5 * hs.y) * amount) * prof;
  float core = (1.0 - smoothstep(-0.025, 0.025, d + wob * 0.5 + scallop)) * smoothstep(-width - 0.025, -width + 0.025, d + wob - scallop);
  // Burbujas en el frente
  vec3 bb = voronoiBorder(x / (L * 0.16));
  float rad = 0.12 + 0.22 * fract(bb.z * 7.3);
  core *= 1.0 - (1.0 - smoothstep(rad - 0.02, rad + 0.02, bb.y)) * step(0.6, bb.z) * step(0.25, width);
  // Estela de encaje detrás de la cresta, cada vez más fina hasta desaparecer
  // Nunca más allá de la mitad del espacio entre crestas: ahí empieza la franja de la siguiente
  // (la fase da la vuelta) y las líneas se cortarían en seco
  float trail = min((2.6 + 3.2 * hs.y) * prof, 0.5 * spacing - width - 0.6 * prof * prof - 0.6);
  float tt = clamp((-d - width) / max(trail, 1e-3), 0.0, 1.0);
  float inTrail = step(width, -d) * step(-d, width + trail) * present;
  // Estela: líneas finas paralelas a la cresta, cada vez más finas y entrecortadas hacia atrás
  float lace = 0.0, laceGlow = 0.0;
  if (inTrail > 0.0) {
    float q = -d - width;                                     // bloques por detrás del frente
    float gap = 0.4 + 0.15 * amount;
    float lc = q / gap + (foamNoise(vec2(along * 3.0, 7.7), 59.0) - 0.5) * 0.9 + (foamNoise(vec2(along * 9.0, q * 0.8), 63.0) - 0.5) * 0.35;
    float li = floor(lc);
    float lf = abs(fract(lc) - 0.5) * gap;                    // distancia a la línea más cercana
    float brk = smoothstep(0.28, 0.5, foamNoise(vec2(along * 5.0, li * 3.1 + fb * 11.0), 61.0));
    float lw = mix(0.08, 0.012, tt) * prof * brk * (1.0 - smoothstep(0.55, 1.0, tt));  // se afinan hasta 0
    lace = (1.0 - smoothstep(lw - 0.008, lw + 0.008, lf)) * step(0.5, lc) * inTrail * step(0.004, lw);
    laceGlow = (1.0 - tt) * inTrail;
  }
  float foam = max(core, lace);
  // Cian claro en la cara de la ola delante de la cresta (y un poco en toda la línea de cresta)
  float ahead = smoothstep(1.6, 0.0, d) * step(-0.05, d);
  float glow = max(ahead * mix(0.18, 0.8, prof), laceGlow * 0.45 * prof);
  return vec2(foam, glow * smoothstep(0.0, 0.3, amount));
}

// Orilla clara: donde el agua es poco profunda, una franja de turquesa claro con borde nítido y
// ondulado (rayo hacia abajo hasta el fondo) con manchas celulares dentro.
float shallowBand(vec3 p) {
  float amount = waterShoreAmount();
  if (amount <= 0.0) return 0.0;
  float d = probeSolid(p - vec3(0.0, 0.02, 0.0), vec3(0.0, -1.0, 0.0), 3.0);
  float edge = 0.6 + 1.2 * amount + 0.9 * (valueNoise(p.xz * 0.35) - 0.5);
  float shelf = 1.0 - smoothstep(edge - 0.05, edge + 0.05, d);
  if (shelf <= 0.0) return 0.0;
  vec2 v = voronoi2(cozyWarp(p.xz * 0.8));
  float blobs = smoothstep(0.10, 0.16, v.y - v.x);
  return shelf * mix(0.25, 0.7, blobs);
}

// Cascadas: en caras de agua inclinadas o verticales, vetas blancas largas en la dirección de caída
// y bandas de agua clara (x = espuma blanca, y = capa clara).
// Cascada (caras de agua verticales): cortina pintada (azul con manchas claras y líneas de caída),
// banda blanca arriba con goteras, bordes blancos y nube de espuma abajo.
// x = probabilidad de espuma, y = probabilidad de pintar la cortina.
vec2 waterfallPattern(vec3 p, vec3 n, out vec3 paint) {
  float amount = waterFallAmount();
  paint = vec3(0.0);
  if (amount <= 0.0) return vec2(0.0);
  vec3 fall = normalize(vec3(0.0, -1.0, 0.0) + n * n.y);
  vec3 across = normalize(cross(n, fall));
  float u = dot(p, across);
  vec3 inside = p - n * 0.05;
  float top = probeWater(inside, vec3(0.0, 1.0, 0.0), 6.0);       // distancia al borde de arriba
  float toPool = probeWater(p + n * 0.05, vec3(0.0, -1.0, 0.0), 6.0);  // y a la poza (por fuera)
  float side = min(probeWater(inside, across, 0.5), probeWater(inside, -across, 0.5));
  vec3 deep = waterTone(-0.3);
  vec3 lite = waterTone(0.45);
  float fallH = top + toPool;                                       // altura de la cortina
  float down = clamp(top / max(fallH, 1e-3), 0.0, 1.0);             // 0 arriba, 1 abajo
  // Vetas de agua que cae: ruido muy estirado en la caída, tres capas de grosor distinto
  float s1 = valueNoise(vec2(u * 2.3, top * 0.22 + 3.1));
  float s2 = valueNoise(vec2(u * 5.1 + 7.0, top * 0.35));
  float s3 = valueNoise(vec2(u * 11.0 + 2.0, top * 0.6));
  float flow = s1 * 0.5 + s2 * 0.3 + s3 * 0.2;
  float streak = smoothstep(0.56, 0.6, flow);                        // vetas claras
  float thin = smoothstep(0.7, 0.74, s3) * (1.0 - streak);           // hilos finos
  // Arriba el agua se dobla sobre el borde: franja clara justo bajo el labio
  float bend = exp(-max(top - 0.25, 0.0) * 2.2);
  paint = mix(deep, lite, clamp(0.25 * bend + 0.55 * streak + 0.3 * thin, 0.0, 1.0));
  // Labio blanco arriba: borde curvo y continuo
  float lip = 1.0 - smoothstep(0.17, 0.2, top + 0.07 * (foamNoise(vec2(u * 1.7, 0.0), 4.0) - 0.5));
  // Abajo las vetas se rompen en espuma blanca
  // Bordes blancos de la cortina
  float rimW = 0.04 + 0.05 * amount;
  float rim = 1.0 - smoothstep(rimW - 0.015, rimW + 0.015, side);
  // Abajo las vetas se vuelven blancas (el agua rompe al llegar)
  float breakUp = smoothstep(0.45, 0.95, down);
  float whiteStreak = smoothstep(0.62 - 0.22 * breakUp, 0.65 - 0.22 * breakUp, flow) * breakUp;
  paint = mix(paint, lite, breakUp * 0.35);
  // Salpicadura baja al pie, de borde roto (sin formas redondas)
  float splashH = 0.2 + 0.35 * amount + 0.22 * (foamNoise(vec2(u * 1.8, 0.0), 9.0) - 0.5)
                + 0.1 * (valueNoise(vec2(u * 9.0, 1.3)) - 0.5);
  float cloud = max(1.0 - smoothstep(splashH - 0.02, splashH + 0.02, toPool), whiteStreak);
  float cloudTop = splashH + 0.15;
  // Gotitas sueltas sobre la salpicadura
  vec3 dv = voronoiBorder(vec2(u, toPool) * 5.0);
  float drop = (1.0 - smoothstep(0.06, 0.09, dv.y)) * step(0.7, dv.z) * (1.0 - smoothstep(cloudTop, cloudTop + 0.6, toPool)) * step(splashH, toPool);
  float foam = max(lip, max(rim, max(cloud, drop)));
  return vec2(foam, 0.5 + 0.25 * amount);  // cortina semitransparente (la espuma es opaca)
}

// Espuma al pie de las cascadas: agua que cae junto a este punto de la superficie (caras de agua
// por encima del nivel de la superficie en 8 direcciones)
float fallBaseFoam(vec3 p) {
  float amount = waterFallAmount();
  if (amount <= 0.0) return 0.0;
  float R = 1.4 + 2.6 * amount;
  vec3 o = p + vec3(0.0, 0.35, 0.0);
  float dist = R;
  vec2 toFall = vec2(1.0, 0.0);
  for (int k = 0; k < 8; ++k) {
    float a = float(k) * (PI * 0.25);
    vec2 dir = vec2(cos(a), sin(a));
    float h = probeWater(o, vec3(dir.x, 0.0, dir.y), dist);
    if (h < dist) { dist = h; toFall = dir; }
  }
  if (dist >= R) return 0.0;
  // Junto al impacto, espuma maciza de borde ondulado
  float ring = 0.15 + 0.25 * amount + (foamNoise(p.xz * 1.6, 5.0) - 0.5) * 0.25;
  float core = 1.0 - smoothstep(ring - 0.025, ring + 0.025, dist);
  // Alrededor: anillos de onda concéntricos, finos y entrecortados, que se apagan al alejarse
  float tt = clamp((dist - ring) / max(R - ring, 0.1), 0.0, 1.0);
  float rs = 0.42 + 0.18 * amount;                                   // separación entre anillos
  // Puntos de impacto repartidos a lo largo de la cascada, un poco dentro de ella: los anillos
  // son arcos concéntricos alrededor de cada uno (como gotas cayendo), no paralelos a la cara
  float along = dot(p.xz, vec2(-toFall.y, toFall.x));
  const float S = 1.3, r0 = 0.7;
  float rr = 1e9;
  for (int k = -1; k <= 1; ++k) {
    float c = floor(along / S) + float(k);
    vec2 hc = cellHash(ivec2(int(c), 57));
    float cx = (c + 0.5 + (hc.x - 0.5) * 0.6) * S;
    float back = r0 * (0.6 + 0.8 * hc.y);
    rr = min(rr, length(vec2(dist + back, along - cx)) - back);
  }
  float rd = rr - ring + (foamNoise(p.xz * 0.8, 7.0) - 0.5) * 0.2;
  float k = rd / rs;
  float rf = abs(fract(k) - 0.5) * rs;                               // distancia al anillo más cercano
  float rw = 0.055 * (1.0 - tt);
  float brk = smoothstep(0.3, 0.5, foamNoise(p.xz * 1.3 + floor(k) * 3.1, 9.0));
  float rings = (1.0 - smoothstep(rw - 0.012, rw + 0.012, rf)) * brk * step(0.5, k) * step(0.012, rw);
  return max(core, rings);
}

// Destellos en estrella (estilo cozy): puntos repartidos por la superficie que brillan donde la ola
// refleja el sol hacia la cámara. La estrella de 4 puntas se dibuja en los ejes de la pantalla.
vec3 waterSparkles(vec3 p, bool ocean) {
  float amount = waterSparkleAmount();
  if (amount <= 0.0 || fu.sunDir.y <= -0.02) return vec3(0.0);
  const float cell = 1.1;
  vec3 camP = fu.camPos.xyz;
  float pixelAngle = 2.0 * abs(fu.projInverse[1][1]) / float(fu.renderSize.y);
  // Lejos, muchas celdas caben en un píxel: se apagan antes de convertirse en ruido
  float cellPx = cell / max(distance(p, camP) * pixelAngle, 1e-6);
  float far = smoothstep(6.0, 16.0, cellPx);
  if (far <= 0.0) return vec3(0.0);
  vec4 pc = fu.viewProj * vec4(p, 1.0);
  vec2 pPx = pc.xy / pc.w * 0.5 * vec2(fu.renderSize);
  ivec2 c0 = ivec2(floor(p.xz / cell));
  // Océano con relieve: altura de cada centro por la pendiente en p (la ola es suave a esta escala)
  vec2 sg = vec2(0.0);
  float baseY = p.y;
  if (ocean) baseY = oceanY() + oceanSwell(p.xz, sg);
  float star = 0.0;
  for (int j = -2; j <= 2; ++j)
    for (int i = -2; i <= 2; ++i) {
      ivec2 c = c0 + ivec2(i, j);
      vec2 h2 = cellHash(c + ivec2(9127, 3319));
      vec2 cp = (vec2(c) + 0.15 + 0.7 * cellHash(c)) * cell;
      // En el océano la superficie tiene relieve: el centro va a la altura de la ola en ese punto
      vec3 center = vec3(cp.x, baseY + dot(sg, cp - p.xz), cp.y);
      float dist = distance(center, camP);
      // Cerca: estrellas por toda el agua. Lejos (océano): menos, y solo en el reflejo del sol
      float nearW = 1.0 - smoothstep(40.0, 100.0, dist);
      if (h2.x > amount * mix(0.25, 0.45, nearW)) continue;  // densidad
      if (fract(h2.y * 7.31) < 0.35) continue;
      float size = cell * (0.35 + 0.5 * h2.y) * clamp(dist * 0.02, 0.6, 3.0);
      // Estrella en los ejes de la pantalla: distancia en píxeles entre el punto y el centro proyectado
      vec4 cc = fu.viewProj * vec4(center, 1.0);
      if (cc.w <= 0.0) continue;
      vec2 cPx = cc.xy / cc.w * 0.5 * vec2(fu.renderSize);
      float sizePx = min(size / (dist * pixelAngle), 0.03 * float(fu.renderSize.y));  // cerca no crecen sin fin
      vec2 uv = (pPx - cPx) / sizePx;
      vec2 a = abs(uv);
      // Fuera de la cruz la estrella no aporta nada: se descarta antes de evaluar la ola (lo caro)
      if (max(a.x, a.y) >= 1.0 || min(a.x, a.y) > 0.12) continue;
      vec3 v = normalize(center - camP);
      vec3 r = reflect(v, waveNormal(cp, cell));
      // Más brillo donde la ola refleja el sol, pero también algunos destellos en el resto (estilizado)
      float toSun = smoothstep(0.4, 0.97, dot(r, fu.sunDir.xyz));
      float glint = mix(0.25 * nearW, 1.0, toSun);
      float arms = pow(max(1.0 - a.x, 0.0), 3.0) * exp(-a.y * 60.0) + pow(max(1.0 - a.y, 0.0), 3.0) * exp(-a.x * 60.0);
      float core = exp(-dot(uv, uv) * 120.0);
      star += glint * (arms + 2.0 * core);
    }
  return fu.sunRadiance.rgb * (star * 6.0 * far);
}

// ---------------------------------------------------------------------------
// Rayo de cámara de la muestra 'sampleIdx' del píxel. Usa su propio RNG para que el pase inicial
// de ReSTIR y el path tracer generen exactamente el mismo rayo (y el mismo primer impacto).
// Diafragma: disco, o polígono regular de fu.lensParams.x aspas (uniforme por área, inscrito en el
// disco), girado fu.lensParams.y y con el ratio anamórfico de Blender (x / ratio: > 1 = más alto)
vec2 sampleAperture(vec2 u) {
  float n = fu.lensParams.x;
  vec2 p;
  if (n < 3.0) {
    p = sampleDisk(u);
  } else {
    float k = min(floor(u.x * n), n - 1.0);
    float ux = u.x * n - k;  // el resto vuelve a ser uniforme en [0, 1)
    float a0 = 2.0 * PI * k / n, a1 = 2.0 * PI * (k + 1.0) / n;
    p = sqrt(ux) * mix(vec2(cos(a0), sin(a0)), vec2(cos(a1), sin(a1)), u.y);  // triángulo (centro, v0, v1)
  }
  float c = cos(fu.lensParams.y), s = sin(fu.lensParams.y);
  p = vec2(c * p.x - s * p.y, s * p.x + c * p.y);
  p.x /= max(fu.lensParams.z, 0.1);
  return p;
}

// Profundidad de un punto (mundo plano) en el eje de la cámara, como la mide la lente fina
float viewDepth(vec3 pFlat) {
  vec3 pv = curveOn() ? curveToBent(pFlat) : pFlat;
  return dot(pv - fu.viewInverse[3].xyz, -vec3(fu.viewInverse[2]));
}
// Clip end: lo que la cámara vería más allá no existe para ella (sale el cielo)
bool beyondClipEnd(vec3 pFlat) { return fu.params.w < 99999.0 && viewDepth(pFlat) > fu.params.w; }

void cameraRay(uvec2 pix, uint sampleIdx, out vec3 ro, out vec3 rd) {
  uint cs = initRNG(pix, fu.frameIndex * 64u + sampleIdx + 977u);
  vec2 sub = (fu.flags & FLAG_JITTER) != 0u ? (vec2(0.5) + fu.jitter) : rnd2(cs);
  vec2 ndc = (vec2(pix) + sub) / vec2(fu.renderSize) * 2.0 - 1.0;
  vec4 target = fu.projInverse * vec4(ndc, 1.0, 1.0);
  vec3 dirView = normalize(target.xyz / target.w);
  ro = fu.viewInverse[3].xyz;
  rd = normalize((fu.viewInverse * vec4(dirView, 0.0)).xyz);
  float lensR = fu.camPos.w;  // profundidad de campo (lente fina)
  if (lensR > 0.0) {
    float ft = fu.params.x / max(-dirView.z, 1e-4);
    vec3 focusP = ro + rd * ft;
    vec2 lens = sampleAperture(rnd2(cs)) * lensR;
    ro += vec3(fu.viewInverse[0]) * lens.x + vec3(fu.viewInverse[1]) * lens.y;
    rd = normalize(focusP - ro);
  }
  // Clip start: el rayo empieza en el plano a esa distancia (lo que hay delante no tapa)
  float clipS = fu.lensParams.w;
  if (clipS > 0.0) ro += rd * (clipS / max(dot(rd, -vec3(fu.viewInverse[2])), 1e-4));
}

// ---------------------------------------------------------------------------
// Muestra de luz emisiva: triángulo lights[li] en el punto (u, v) (muestreo uniforme por área)
struct LightSample { vec3 pos; vec3 n; vec3 Le; float pdfArea; };

LightSample lightSample(uint li, vec2 r2) {
  LightTri lt = lights[li];
  Vertex la = vtx(indices[lt.tri * 3u + 0u]);
  Vertex lb = vtx(indices[lt.tri * 3u + 1u]);
  Vertex lc = vtx(indices[lt.tri * 3u + 2u]);
  float su = sqrt(r2.x);
  vec2 b = vec2(su * (1.0 - r2.y), su * r2.y);
  float b0 = 1.0 - b.x - b.y;
  LightSample ls;
  ls.pos = la.pos * b0 + lb.pos * b.x + lc.pos * b.y;
  ls.n = normalize(cross(lb.pos - la.pos, lc.pos - la.pos));  // winding = normal del GLB
  Material lm = triMat(lt.tri);
  vec2 luv = vertexUV(la) * b0 + vertexUV(lb) * b.x + vertexUV(lc) * b.y;
  ls.Le = emitted(lm, texel(lm, luv)) * fu.params.y;
  ls.pdfArea = triLightPdfArea(lt.tri);  // mismo valor (cuantizado) que usa el MIS al impactar la luz
  return ls;
}

uint pickLight(float u) {
  uint lo = 0u, hi = fu.lightCount - 1u;
  while (lo < hi) { uint mid = (lo + hi) >> 1; if (lights[mid].cdf < u) lo = mid + 1u; else hi = mid; }
  return lo;
}

// ---------------------------------------------------------------------------
bool skyOn() { return (fu.flags & FLAG_SKY) != 0u; }
bool sunInSky() { return fu.sunDir.y > -0.02 && maxComp(fu.sunRadiance.rgb) > 0.0; }
// El sol procedural como luz (NEE). Con HDRI solo si se pidió sumarlo.
bool sunUp() {
  bool hdri = (fu.flags & FLAG_ENV_HDRI) != 0u && (fu.flags & FLAG_SKY) != 0u;
  return sunInSky() && (!hdri || (fu.flags & FLAG_ENV_SUN) != 0u);
}

// ---------------------------------------------------------------------------
// HDRI: mapeo equirectangular con rotación alrededor de Y y muestreo por importancia
bool envOn() { return (fu.flags & FLAG_ENV_HDRI) != 0u && skyOn(); }

vec2 envUV(vec3 d) {
  float phi = atan(d.z, d.x) + fu.envParams.x;
  return vec2(fract(phi * (0.5 * INV_PI)), acos(clamp(d.y, -1.0, 1.0)) * INV_PI);
}

vec3 envDir(vec2 uv) {
  float phi = uv.x * 2.0 * PI - fu.envParams.x, theta = uv.y * PI;
  float st = sin(theta);
  return vec3(st * cos(phi), cos(theta), st * sin(phi));
}

vec3 envRadiance(vec3 d) { return textureLod(envMap, envUV(d), 0.0).rgb * fu.envParams.y; }

// pdf en ángulo sólido de muestrear la dirección d
float envPdf(vec3 d) {
  vec2 uv = envUV(d);
  uint w = uint(fu.envParams.z), h = uint(fu.envParams.w);
  uint x = min(uint(uv.x * float(w)), w - 1u), y = min(uint(uv.y * float(h)), h - 1u);
  float st = sin(uv.y * PI);
  return st > 1e-6 ? envPdfUV[y * w + x] / (2.0 * PI * PI * st) : 0.0;
}

// Elige una dirección según la luminancia del HDRI; devuelve su pdf en ángulo sólido
vec3 sampleEnv(vec2 r, out float pdf) {
  uint w = uint(fu.envParams.z), h = uint(fu.envParams.w);
  uint lo = 0u, hi = h - 1u;  // fila: CDF marginal (h + 1 entradas)
  while (lo < hi) { uint mid = (lo + hi) >> 1; if (envMarginalCdf[mid + 1u] < r.y) lo = mid + 1u; else hi = mid; }
  uint y = lo;
  float c0 = envMarginalCdf[y], c1 = envMarginalCdf[y + 1u];
  float dv = (r.y - c0) / max(c1 - c0, 1e-12);
  uint base = y * (w + 1u);
  lo = 0u; hi = w - 1u;       // columna: CDF condicional de esa fila
  while (lo < hi) { uint mid = (lo + hi) >> 1; if (envConditionalCdf[base + mid + 1u] < r.x) lo = mid + 1u; else hi = mid; }
  uint x = lo;
  float d0 = envConditionalCdf[base + x], d1 = envConditionalCdf[base + x + 1u];
  float du = (r.x - d0) / max(d1 - d0, 1e-12);
  vec2 uv = vec2((float(x) + clamp(du, 0.0, 1.0)) / float(w), (float(y) + clamp(dv, 0.0, 1.0)) / float(h));
  float st = sin(uv.y * PI);
  pdf = st > 1e-6 ? envPdfUV[y * w + x] / (2.0 * PI * PI * st) : 0.0;
  return envDir(uv);
}

// Cielo procedural tal cual (también es el fondo que ve la cámara cuando el HDRI solo ilumina)
// y = altura del gradiente (d.y, o la del mundo curvado: ver curveSkyDir); el sol va por d
vec3 proceduralSkyY(vec3 d, float y, bool withSunDisk) {
  vec3 col = vec3(0.0);
  float c = dot(d, fu.sunDir.xyz);
  if (skyOn()) {
    if (y >= 0.0) {
      col = mix(fu.skyHorizon.rgb, fu.skyZenith.rgb, pow(clamp(y, 0.0, 1.0), 0.45));
    } else {
      col = mix(fu.skyHorizon.rgb, fu.groundColor.rgb, smoothstep(0.0, 0.15, -y));
    }
    // halo alrededor del sol (aureola)
    col += fu.sunRadiance.rgb * (0.015 * pow(max(c, 0.0), 48.0) + 0.002 * pow(max(c, 0.0), 6.0));
  }
  if (withSunDisk && c >= fu.sunDir.w && sunInSky()) col += fu.sunRadiance.rgb / max(fu.sunRadiance.w, 1e-7);
  return col;
}
vec3 proceduralSky(vec3 d, bool withSunDisk) { return proceduralSkyY(d, d.y, withSunDisk); }

// Mundo esférico: dirección con la que se mira el fondo (gradiente o HDRI visible) para que su
// horizonte siga el borde del planeta. o, d: recta en el espacio curvado. La superficie es el
// paraboloide del océano y = oceanY - k|xz-c|^2. Su "altura" angular θ cuenta desde el centro del
// planeta: si la recta se acerca a la superficie, por la holgura en su punto más cercano (θ = α en el
// borde, como una esfera de radio R); si se aleja, 90° + su ángulo sobre el plano tangente. Después
// [α, 180°] pasa a [0°, 90°] de altura. Con radio enorme o la cámara pegada a la superficie da d.y.
vec3 curveSkyDir(vec3 o, vec3 d) {
  if (!oceanOn()) return d;
  float k = fu.curveParams.z, R = 0.5 / k;
  vec2 q = o.xz - fu.curveParams.xy;
  float c = max(o.y - oceanY() + k * dot(q, q), 0.0);  // altura sobre la superficie
  vec3 U = normalize(vec3(2.0 * k * q.x, 1.0, 2.0 * k * q.y));
  float du = dot(d, U);
  float theta;
  if (du >= 0.0) {
    theta = 0.5 * PI + asin(min(du, 1.0));
  } else {
    float a = k * dot(d.xz, d.xz);
    float b = d.y + 2.0 * k * dot(q, d.xz);
    float fmin = a > 1e-12 ? c - b * b / (4.0 * a) : -1.0;  // holgura en el punto más cercano
    theta = asin(clamp((R + max(fmin, 0.0)) / (R + c), 0.0, 1.0));
  }
  float alpha = asin(R / (R + c));
  float e = clamp((theta - alpha) / (PI - alpha), 0.0, 1.0) * (0.5 * PI);
  vec2 hz = dot(d.xz, d.xz) > 1e-12 ? normalize(d.xz) : vec2(1.0, 0.0);
  return vec3(hz.x * cos(e), sin(e), hz.y * cos(e));
}

// Color de una nube: blanca y algo translúcida. Luz del sol "envolvente" (media lambert) más una parte
// que la atraviesa (así la cara de abajo queda gris-azulada clara y no oscura), más clara arriba que
// abajo, cielo como luz ambiente y un borde brillante a contraluz del sol. Lejos se funde con el cielo
// para que el horizonte no parpadee.
vec3 cloudColor(vec3 p, vec3 n, vec3 rd, float t) {
  // Algodón estilizado: cima al sol casi blanca, base en sombra azulada bastante más oscura (oclusión
  // por altura) y un borde brillante en la silueta, más fuerte a contraluz ("silver lining")
  vec3 sunC = sunInSky() ? fu.sunRadiance.rgb : vec3(0.0);
  float h = clamp((p.y - fu.cloudParams.x) / max(cloudMaxTop() - fu.cloudParams.x, 1e-3), 0.0, 1.0);
  float up = 0.5 + 0.5 * n.y;
  float wrap = 0.5 + 0.5 * dot(n, fu.sunDir.xyz);
  float occ = 0.3 + 0.7 * smoothstep(0.0, 0.85, h);  // abajo y entre pisos llega menos luz
  float sunT = (0.03 + 1.1 * wrap * wrap + 0.9 * up * up) * occ;  // cima > laterales > base
  vec3 amb = mix(fu.skyHorizon.rgb, fu.skyZenith.rgb, up) * mix(0.2, 1.0, up * up) * occ;
  vec3 col = 0.95 * (sunC * INV_PI * sunT + amb);
  float rim = pow(1.0 - clamp(dot(n, -rd), 0.0, 1.0), 3.0);
  float fwd = pow(max(dot(rd, fu.sunDir.xyz), 0.0), 6.0);
  col += (sunC * INV_PI * (1.2 + 4.0 * fwd) + amb) * rim * up;
  return mix(col, proceduralSky(rd, false), 1.0 - exp(-t / 3000.0));
}

vec3 sunDisk(vec3 d) {
  return (dot(d, fu.sunDir.xyz) >= fu.sunDir.w && sunUp()) ? fu.sunRadiance.rgb / max(fu.sunRadiance.w, 1e-7) : vec3(0.0);
}

// Radiancia del entorno que ilumina: HDRI (+ disco solar si se suma el sol) o cielo procedural
vec3 skyRadiance(vec3 d, bool withSunDisk) {
  if (envOn()) return envRadiance(d) + (withSunDisk ? sunDisk(d) : vec3(0.0));
  return proceduralSky(d, withSunDisk);
}

// Posición, UV y normal geométrica. El cargador ordena los vértices de cada triángulo para que su
// winding dé la normal del GLB (no depende de la convención de caras del hardware RT). front = el rayo llega por fuera.
void hitGeometry(uint tri, vec2 bary, vec3 rd, out vec3 p, out vec2 uv, out vec3 ng, out float area2, out bool front) {
  Vertex va = vtx(indices[tri * 3u + 0u]);
  Vertex vb = vtx(indices[tri * 3u + 1u]);
  Vertex vc = vtx(indices[tri * 3u + 2u]);
  float w0 = 1.0 - bary.x - bary.y;
  p  = va.pos * w0 + vb.pos * bary.x + vc.pos * bary.y;
  uv = surfaceUV(tri, va, vb, vc, bary);
  vec3 ngRaw = cross(vb.pos - va.pos, vc.pos - va.pos);
  area2 = length(ngRaw);
  ng = ngRaw / max(area2, 1e-12);
  front = dot(ng, rd) < 0.0;
}

// Ruido de gradiente entrelazado (Jimenez 2014): el desfase de los pasos cambia de píxel a píxel con
// un patrón ordenado que se promedia mucho antes que el ruido blanco
// Ruido de valor 3D (hash sin seno) para la densidad irregular de la niebla
float hash31(vec3 p) {
  p = fract(p * 0.1031);
  p += dot(p, p.zyx + 31.32);
  return fract((p.x + p.y) * p.z);
}
float valueNoise3(vec3 x) {
  vec3 i = floor(x), f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(hash31(i), hash31(i + vec3(1, 0, 0)), f.x),
                 mix(hash31(i + vec3(0, 1, 0)), hash31(i + vec3(1, 1, 0)), f.x), f.y),
             mix(mix(hash31(i + vec3(0, 0, 1)), hash31(i + vec3(1, 0, 1)), f.x),
                 mix(hash31(i + vec3(0, 1, 1)), hash31(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}
// Bancos y jirones de niebla (como una niebla real, no un velo uniforme): factor de densidad 0..~2,
// estirado en horizontal (bancos de ~30 bloques de ancho y ~10 de alto)
float fogPatch(vec3 x) {
  vec3 q = x * vec3(1.0 / 30.0, 1.0 / 10.0, 1.0 / 30.0);
  float n = 0.55 * valueNoise3(q) + 0.3 * valueNoise3(q * 2.03 + 7.1) + 0.15 * valueNoise3(q * 4.07 + 3.7);
  return smoothstep(0.38, 0.72, n) * 2.0;
}
float ign(vec2 px) { return fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715)))); }
uint gSampleIndex = 0u;
// Cuánto cielo ve la cámara (5 rayos fijos hacia arriba): en una cueva la niebla no recibe luz del cielo
float fogSkyVisibility() {
  vec3 c = fu.viewInverse[3].xyz;
  float v = 0.0;
  const vec3 dirs[5] = vec3[5](vec3(0.0, 1.0, 0.0), vec3(0.6, 0.8, 0.0), vec3(-0.6, 0.8, 0.0),
                               vec3(0.0, 0.8, 0.6), vec3(0.0, 0.8, -0.6));
  for (int k = 0; k < 5; ++k) v += maxComp(traceShadow(c, dirs[k], 1e30)) > 0.0 ? 0.2 : 0.0;
  return v;
}
// Luz volumétrica en el tramo de cámara [0, tEnd] (como los shaders tipo Sildurs): solo la luz del sol
// dispersada una vez, en pasos fijos con desfase ordenado (ign) y un rayo de sombra al centro del sol
// en cada paso. La neblina del cielo es analítica. Sin rebotes aleatorios: casi sin ruido.
// Devuelve la luz añadida; T = transmitancia del tramo (para atenuar lo que hay detrás).
vec3 volumetricLight(vec3 o, vec3 d, float tEnd, out float T) {
  const int N = 16;
  // "Neblina" (fogParams2.x): cuánto tapa la niebla lo que hay detrás y cuánta luz del cielo
  // recibe. Separada de los rayos (como los shaders artísticos): rayos fuertes con el paisaje limpio.
  float haze = fu.fogParams2.x;
  T = exp(-fogOpticalDepth(o, d, tEnd) * haze);
  vec3 Ls = vec3(0.0);
  // Tramo con niebla apreciable: con caída en altura, por debajo de base + 5H (densidad > 0.7 %).
  // Así los pasos no se gastan en el aire vacío cuando la cámara está por encima de la capa.
  float t0 = 0.0, t1 = tEnd;
  if (fu.fogParams.y > 0.0) {
    float yTop = fu.fogParams.z + 5.0 * fu.fogParams.y;
    if (o.y > yTop) t0 = d.y < 0.0 ? (yTop - o.y) / d.y : 1e30;
    else if (d.y > 0.0) t1 = min(t1, (yTop - o.y) / d.y);
  }
  if (sunUp() && t0 < t1) {
    float j = fract(ign(vec2(gPix)) + 0.618034 * float(fu.frameIndex * 7u + gSampleIndex));
    float ph = hgPhase(dot(d, fu.sunDir.xyz), fu.fogParams.x);
    bool inside = t0 <= 0.0;  // cámara dentro de la niebla: pasos más densos cerca (rayos grandes)
    for (int i = 0; i < N; ++i) {
      float u = (float(i) + j) / float(N);
      float ti = inside ? t1 * u * u : mix(t0, t1, u);
      float dt = inside ? t1 * 2.0 * u / float(N) : (t1 - t0) / float(N);
      vec3 x = o + d * ti;
      float sig = fogSigmaAt(x.y);
      if (sig < 1e-6) continue;
      if (fu.fogParams2.y > 0.0) sig *= mix(1.0, fogPatch(x), fu.fogParams2.y);
      if (sig < 1e-6) continue;
      vec3 vis = traceShadow(x, fu.sunDir.xyz, 1e30);
      Ls += vis * sig * exp(-fogOpticalDepth(o, d, ti) * haze) * dt;
    }
    Ls *= fu.sunRadiance.rgb * ph * fu.fogParams.w;
  }
  vec3 amb = mix(fu.skyHorizon.rgb, fu.skyZenith.rgb, 0.3) * fogSkyVisibility();
  return fu.fog.rgb * (Ls + amb * (1.0 - T));
}

struct Guides { vec3 albedo; vec3 normal; float rough; float depth; vec3 pos; vec3 specAlbedo; bool written; };

bool gGuidePosBent = false;  // mundo esférico: 'pos' ya está en el mundo curvado (cielo)
void writeGuides(inout Guides g, vec3 albedo, vec3 n, float rough, vec3 pos, vec3 spec) {
  if (g.written) return;
  // Con el mundo esférico la cámara ve el mundo curvado: profundidad y movimiento salen de ahí
  if (curveOn() && !gGuidePosBent) pos = curveToBent(pos);
  g.albedo = albedo; g.normal = n; g.rough = rough; g.pos = pos; g.specAlbedo = spec; g.written = true;
  vec3 fwd = -vec3(fu.viewInverse[2]);
  g.depth = dot(pos - fu.camPos.xyz, fwd);
}

// restirPix: índice del píxel cuyo reservorio ReSTIR se usa en el primer vértice difuso
// (RES_INVALID = NEE emisiva normal).
vec3 tracePath(vec3 ro, vec3 rd, inout uint seed, inout Guides g, uint restirPix) {
  vec3 L = vec3(0.0), beta = vec3(1.0);
  gGuidePosBent = false;
  passReset();
  bool afterRestir = false; // el vértice anterior resolvió la luz emisiva con ReSTIR (sin MIS)
#if SHARC_UPDATE
  SharcParameters sp = sharcParams();
  SharcState sstate;
  SharcInit(sstate);
#elif SHARC_QUERY
  SharcParameters sp = sharcParams();
  const bool sharcOn = (fu.flags & FLAG_SHARC) != 0u;
#endif
  bool specular = true;     // rayo de cámara o rebote especular: ve el disco solar y emisión sin MIS
  float lastPdf = 0.0;      // pdf (ángulo sólido) del último rebote difuso, para MIS
  bool neeDone = false;     // el vértice anterior hizo NEE de luces/HDRI: aplicar MIS al impactarlas
  bool primary = true;      // aún es el rayo de cámara (para el fondo del HDRI)
  // Dentro del agua (medio que absorbe y dispersa). Con océano, la cámara bajo su superficie ya está dentro.
  bool inWater = oceanOn() && ro.y < oceanY();
  bool sparkleDone = false;
  bool scatteredInWater = false;
  uint bounce = 0u, passes = 0u;
  bool curveFirst = true;   // mundo esférico: ro/rd aún son el rayo de cámara (ya en el mundo curvado)
  // Ray cones: ancho del píxel en el origen + ángulo de dispersión (filtra olas y texturas)
  float footW = 0.0, footA = 2.0 * abs(fu.projInverse[1][1]) / float(fu.renderSize.y);
  const bool emissivesOn = (fu.flags & FLAG_EMISSIVES) != 0u;
  const bool waterRefl = (fu.flags & FLAG_WATER_REFL) != 0u;
  // La caché SHaRC guarda radiancia de superficies: su pase de actualización ignora la niebla
  const bool fogOn = SHARC_UPDATE == 0 && (fu.flags & FLAG_FOG) != 0u && fu.fog.w > 0.0;
  const float emissiveScale = fu.params.y;

  for (int iter = 0; iter < 64; ++iter) {
#if SHARC_UPDATE
    // Cada segmento se trata por separado: el throughput se pasa a SHaRC y se reinicia
    if (beta != vec3(1.0)) { SharcSetThroughput(sstate, beta); beta = vec3(1.0); }
#endif
    uint tri; vec2 bary; float t; bool front;
    gOceanDetail = specular;
    // Mundo esférico: el camino de la cámara (y sus reflejos y refracciones en el agua) va curvado; los
    // rebotes difusos y bajo el agua, rectos en el mundo plano
    const bool curved = curveOn() && primary && !inWater;
    vec3 legO = ro, legD = rd;    // recta del mundo curvado (o el rayo recto)
    if (curved && !curveFirst) { legO = curveToBent(ro); legD = curveDirToBent(ro, rd); }
    curveFirst = false;
    float sPre;
    ivec2 cHitCell; uint cHitMask;
    // Rama curvada aparte (en los pipelines sin mundo esférico la constante la elimina y el rayo recto
    // queda igual que siempre). Curvado, las nubes se buscan en cada tramo; recto, al fallar (abajo).
    int vis;
    if (curved) {
      vis = traceView(true, legO, legD, cloudsOn() && specular && SHARC_UPDATE == 0,
                      bounce == 0u && passes == 0u ? curveCloudHole() : 0.0,  // hueco solo desde la cámara
                      ro, rd, tri, bary, t, front, sPre, cHitCell, cHitMask);
    } else {
      sPre = 0.0;
      vis = traceClosest(ro, rd, 1e30, tri, bary, t, front) ? 1 : 0;
    }
    if (vis != 0 && bounce == 0u && passes == 0u && primary && beyondClipEnd(ro + rd * t)) vis = 0;
    const bool hit = vis == 1;
    const int curveHit = curved ? vis : -1;  // -1 = rayo recto, 0 = cielo, 1 = impacto, 2 = nube
    footW += footA * sPre;
    float tHit = hit ? t : 1e30;

    // Medio del agua: absorción (Beer-Lambert) y dispersión con fase Henyey-Greenstein. La distancia
    // se muestrea con el coeficiente de dispersión (gris); la absorción por canal queda como peso.
    if (inWater) {
      float sigS = waterScattering();
      float ts = (SHARC_UPDATE == 0 && sigS > 0.0) ? -log(max(1.0 - rnd(seed), 1e-7)) / sigS : 1e30;
      if (ts < tHit) {
        vec3 p = ro + rd * ts;
        beta *= exp(-waterAbsorption() * ts);
        if (sunUp()) {
          vec3 ld = sampleCone(fu.sunDir.xyz, fu.sunDir.w, rnd2(seed));
          // Cáusticas (rayos de luz) solo en la primera dispersión: después la luz ya está mezclada
          gShadowCaustics = !scatteredInWater;
          gVolumeCaustics = true;
          vec3 tr = traceShadow(p, ld, 1e30);
          gShadowCaustics = true;
          gVolumeCaustics = false;
          L += beta * tr * fu.sunRadiance.rgb * hgPhase(dot(rd, ld), WATER_PHASE_G);
          passAdd(beta * tr * fu.sunRadiance.rgb * hgPhase(dot(rd, ld), WATER_PHASE_G), bounce, PASS_VOLUME, 0u);
        }
        passSetLobe(4u, bounce);
        scatteredInWater = true;
        writeGuides(g, waterGuideAlbedo(), -rd, 1.0, p, vec3(0.0));
        if (++bounce > fu.maxBounces) break;
        vec3 nd = sampleHG(rd, WATER_PHASE_G, rnd2(seed));
        lastPdf = hgPhase(dot(rd, nd), WATER_PHASE_G);
        footW += footA * ts; footA = 0.1;
        ro = p; rd = nd;
        specular = false; neeDone = false; primary = false; afterRestir = false;
        continue;
      }
      if (!hit) {
        // Agua sin fondo en esa dirección: no llega luz
#if SHARC_UPDATE
        SharcUpdateMiss(sp, sstate, vec3(0.0));
#endif
        break;
      }
      beta *= exp(-waterAbsorption() * t);
    }

    // Niebla (luz volumétrica) solo en el tramo de la cámara a lo primero que ve, de forma
    // determinista (ver volumetricLight). Los rayos de luz salen de las sombras de los bloques.
    if (fogOn && !inWater && bounce == 0u && passes == 0u && primary) {
      float T;
      if (curveHit >= 0) {  // curvado: la cuerda desde la cámara hasta lo que ve (o 256 bloques)
        vec3 fo = curveToFlat(legO);
        vec3 fe = curveHit == 0 || sPre + t > 256.0 ? curveToFlat(legO + legD * 256.0) : ro + rd * t;
        float fl = max(distance(fe, fo), 1e-4);
        { vec3 c = beta * volumetricLight(fo, (fe - fo) / fl, fl, T); L += c; passAdd(c, bounce, PASS_VOLUME, 2u); }
      } else {
        { vec3 c = beta * volumetricLight(ro, rd, min(tHit, 256.0), T); L += c; passAdd(c, bounce, PASS_VOLUME, 2u); }
      }
      beta *= T;
    }

    if (vis == 2) {  // nube en el camino curvado
      vec3 pc = ro + rd * t;
      { vec3 c = beta * cloudColor(pc, cloudNormal(pc, cHitCell, cHitMask), rd, sPre + t); L += c; passAdd(c, bounce, PASS_CLOUDS, 1u); }
      writeGuides(g, vec3(1.0), -rd, 1.0, pc, vec3(0.0));
      break;
    }

    if (!hit) {
      vec3 skyD = rd;  // dirección del fondo (gradiente / HDRI visible); el sol va siempre por rd
      if (curveHit == 0) {  // cielo: se mira con la dirección de la recta del mundo curvado
        ro = legO; rd = legD;
        gGuidePosBent = true;
        skyD = curveSkyDir(legO, legD);  // y su horizonte sigue el borde del planeta
      }
      if (cloudsOn() && specular && curveHit < 0) {
        // Cámara y reflejos especulares (el agua) ven las nubes delante del cielo
        float tc; ivec2 cc; uint cm;
        if (traceClouds(ro, rd, 1e30, tc, cc, cm)) {
          vec3 pc = ro + rd * tc;
          { vec3 c = beta * cloudColor(pc, cloudNormal(pc, cc, cm), rd, tc); L += c; passAdd(c, bounce, PASS_CLOUDS, 1u); }
          writeGuides(g, vec3(1.0), -rd, 1.0, ro + rd * 1e4, vec3(0.0));
          break;
        }
      }
#if SHARC_UPDATE
      vec3 Lm;
      if (envOn()) {
        float wEnv = (neeDone && !specular) ? powerHeuristic(lastPdf, envPdf(rd)) : 1.0;
        Lm = envRadiance(rd) * wEnv + (specular ? sunDisk(rd) : vec3(0.0));
      } else {
        Lm = skyRadiance(rd, specular);
      }
      SharcUpdateMiss(sp, sstate, Lm);
      break;
#endif
      if (envOn() && primary && (fu.flags & FLAG_ENV_VISIBLE) == 0u) {
        // El HDRI solo ilumina: la cámara (y sus reflejos especulares) ven el cielo procedural
        { vec3 c = beta * proceduralSkyY(rd, skyD.y, true); L += c; passAdd(c, bounce, PASS_ENV, 1u); }
      } else if (envOn()) {
        float wEnv = (neeDone && !specular) ? powerHeuristic(lastPdf, envPdf(rd)) : 1.0;
        { vec3 c = beta * envRadiance(skyD) * wEnv; L += c; passAdd(c, bounce, PASS_ENV, 1u); }
        if (specular) { vec3 c = beta * sunDisk(rd); L += c; passAdd(c, bounce, PASS_ENV, 1u); }
      } else {
        { vec3 c = beta * proceduralSkyY(rd, skyD.y, specular); L += c; passAdd(c, bounce, PASS_ENV, 1u); }
      }
      writeGuides(g, vec3(1.0), -rd, 1.0, ro + rd * 1e4, vec3(0.0));
      break;
    }

    // --- Datos del impacto ---------------------------------------------------
    const bool ocean = tri == OCEAN_TRI;
    vec3 p, ng; vec2 uv; float area2;
    Material m;
    vec4 tx;
    if (ocean) {
      p = ro + rd * t; uv = vec2(0.0); ng = gOceanNormal; area2 = 1.0;
      if (gOceanDetail && !oceanVoxels()) p.y = oceanY() + oceanSwellH(p.xz);  // justo sobre la superficie (la búsqueda deja un error)
      m.baseColor = vec4(1.0); m.emission = vec3(0.0); m.emitMode = EMIT_NONE; m.texture = 0u;
      m.type = MAT_WATER; m.alphaCutoff = 0.0; m.ior = waterIor();
      m.normalTex = 0u; m.specTex = 0u; m.pbr = 0u; m.matPad = 0u;
      tx = vec4(1.0);
    } else {
      hitGeometry(tri, bary, rd, p, uv, ng, area2, front);
      m = triMat(tri);
      tx = texelCone(m, tri, ng, rd, footW + footA * t, uv);  // ray cones: mip + anisotropía
    }
    vec3 nf = front ? ng : -ng;   // normal orientada hacia el rayo
    float footprint = footW + footA * t;

    // --- Emisión ---------------------------------------------------------------
    vec3 emissiveHere = vec3(0.0);
    if (emissivesOn && m.emitMode != EMIT_NONE && front) {
      vec3 Le = emitted(m, tx) * emissiveScale;
      float wMis = 1.0;
      if (!specular && afterRestir) {
        wMis = 0.0;  // ReSTIR ya muestreó todas las luces emisivas desde el vértice anterior
      } else if (!specular && neeDone && fu.lightCount > 0u) {
        float cosL = max(dot(-rd, ng), 1e-6);
        float pdfL = triLightPdfArea(tri) * (t * t) / cosL;
        wMis = powerHeuristic(lastPdf, pdfL);
      }
      emissiveHere = Le * wMis;
#if !SHARC_UPDATE
      L += beta * emissiveHere;
      passAdd(beta * emissiveHere, bounce, PASS_EMIT, 1u);
#endif
    }

    // --- Superficie del agua: olas, Fresnel, reflexión y refracción (no cuenta como rebote) ----
    // No cambia 'specular': tras un rebote difuso el sol ya llegó por NEE (las sombras atraviesan el
    // agua), así que verlo además a través de ella lo contaría dos veces.
    if (m.type == MAT_WATER && (waterRefl || ocean) && primary && front) {
      // Capas estilizadas sobre el agua (solo en el camino de cámara: cuestan rayos cortos):
      // espuma blanca (orilla, crestas, pie de cascada) y agua clara (orilla poco profunda, cascada)
      float foam = 0.0, light = 0.0;
      vec3 paint = waterTone(0.3);  // agua clara de la orilla
      vec3 pw = waterPixel() ? texelSnap3(p, ng) : p;  // pixel art: un valor por texel
      if (ocean && ng.y < 0.5) {  // pared de un vóxel del océano: sin espuma, un tono más oscuro (como las caras laterales de Minecraft)
        light = 0.6;
        paint = waterTone(-0.3);
      } else if (ng.y > 0.9) {
        foam = max(shoreFoam(pw), fallBaseFoam(pw));
        if (ocean) {
          // PARA CLAUDE (2026-12-20, Bryan): antes wc se atenuaba 85% entre 40 y 160 bloques de la
          // cámara; combinado con los umbrales pixel-art (step/bandas) el patrón de crestas se
          // cortaba en una banda abrupta a media altura del océano en pantalla. Bryan quiere el
          // patrón constante en todo el océano: sin fade por distancia. Si a lo lejos aliasa,
          // atenuar por footprint del píxel, nunca por distancia a la cámara.
          vec2 wc = whitecapFoam(pw.xz);
          if (waterPixel()) {  // pixel art: la cresta tenue es un color plano más claro, no blanco a medias
            // El brillo junto a la cresta va en 3 tonos (agua, banda media, banda clara) tramados
            // por texel: continuo salía como un degradado borroso al acumular muestras
            ivec2 tq = ivec2(floor(pw.xz * 16.0));
            float lvf = clamp(wc.y / 0.55, 0.0, 1.0) * 2.0;
            int lvl = waterDitherLevel(lvf, tq);
            float band = lvl == 2 ? 0.75 : (lvl == 1 ? 0.35 : 0.0);
            light = max(band, wc.x * 0.7);
            paint = waterTone(wc.x > 0.5 ? 0.6 : (band > 0.5 ? 0.4 : 0.3));
          } else {
            foam = max(foam, wc.x * 0.4);   // mar abierto: crestas tenues, el blanco fuerte es de la orilla
            light = wc.y * 0.5;
            paint = waterTone(0.35);
          }
        }
        if (ocean) {
          // PARA CLAUDE (2026-12-20, Bryan, segunda pasada): patrón voronoi constante sobre toda
          // la superficie del océano, además de la espuma existente (la espuma no se toca: sigue
          // ganando en el sorteo u < foam de abajo), sin fade por distancia/altura. Primera
          // pasada: línea dura pintada opaca con waterTone(0.45) al 35% de probabilidad; Bryan
          // lo vio como calcomanía blanca encima del agua. Ahora es un detalle implícito: línea
          // ancha y suave (caída cuadrática), probabilidad máxima 0.12 (al acumular muestras se
          // mezcla con el sombreado real del agua en vez de taparlo) y tinte waterTone(0.20),
          // que conserva el tono del agua en vez de ir hacia blanco. La profundidad la aporta
          // cozyCaustic en el fondo, teñida por la absorción del medio. Misma escala de celda
          // que cozyCaustic para que ambas redes se lean como un solo patrón. Si aún se nota
          // pegado, bajar el 0.12 antes que el tinte; si desaparece, subir el 0.12 a 0.18.
          float vcell = max(fu.waterWaves.y * 0.45, 0.4);
          float ve = voronoiEdge(cozyWarp(pw.xz / vcell));
          float vsoft = 1.0 - smoothstep(0.0, 0.11, ve);
          float vline = vsoft * vsoft * 0.12;
          if (vline > light) { light = vline; paint = waterTone(0.20); }
        }
        if (foam < 1.0) {
          float sb = shallowBand(pw);
          if (sb * 0.35 > light) { light = sb * 0.35; paint = waterTone(0.3); }
        }
      } else if (ng.y > -0.9) {
        vec2 wf = waterfallPattern(pw, ng, paint);
        foam = wf.x; light = wf.y;
      }
      if (waterPixel()) foam = step(0.5, foam);  // pixel art: el texel es espuma o no
      float u = rnd(seed);
      if (u < foam) {
        m.type = MAT_OPAQUE;
        tx = vec4(vec3(0.92), 1.0);
      } else if (u < foam + (1.0 - foam) * light) {
        m.type = MAT_OPAQUE;
        tx = vec4(paint, 1.0);
      } else if (ng.y > 0.9 && specular && !sparkleDone && waterCozy()) {
        { vec3 c = beta * waterSparkles(pw, ocean); L += c; passAdd(c, bounce, PASS_GLOSS_DIR, 1u); }
        sparkleDone = true;
      }
    }
    if (m.type == MAT_WATER && (waterRefl || ocean)) {
      vec3 nw = ng;
      if (abs(ng.y) > 0.9) {  // cara horizontal: olas
        bool px = waterPixel();
        vec2 xw = px ? texelSnap(p.xz) : p.xz;   // pixel art: una normal por texel (sin ondas menores)
        vec3 wn = waveNormal(xw, px ? max(footprint, 2.0 / 16.0) : footprint);
        if (ocean) {  // pendiente del oleaje desplazado
          vec2 sg;
          oceanSwell(xw, sg);  // se apaga con la distancia junto con el relieve
          if (oceanVoxels()) sg = vec2(0.0);  // vóxeles: la forma la dan las columnas (tapas planas)
          // Cozy: en mar abierto manda el oleaje grande; las ondas quedan suaves (sin aspecto arrugado)
          // PARA CLAUDE: mismo motivo que wc arriba; el fade 20-90 de rk era el tercer fade por
          // distancia apilado y ayudaba a la banda visible. Constante para patrón uniforme.
          float rk = waterCozy() ? 0.35 : 1.0;
          wn = normalize(vec3(wn.x / wn.y * rk - sg.x, 1.0, wn.z / wn.y * rk - sg.y));
        }
        // Pixel art: la pendiente va por saltos (el reflejo se desplaza en escalones, sin deformarse suave)
        if (px) wn = normalize(vec3(round(wn.x / wn.y * 24.0) / 24.0, 1.0, round(wn.z / wn.y * 24.0) / 24.0));
        nw = ng.y > 0.0 ? wn : vec3(wn.x, -wn.y, wn.z);
      }
      // Pixel art: reflejo y refracción salen del centro del texel con la dirección hacia ese centro,
      // así todo el texel ve lo mismo (el reflejo queda en píxeles de 1/16 de bloque)
      vec3 pr = p;
      if (waterPixel()) {
        pr = texelSnap3(p, ng);
        // En el océano con relieve el centro del texel está a otra altura: se pone sobre la ola (si
        // no, el rayo reflejado nacería bajo el agua y el texel saldría oscuro)
        if (ocean && gOceanDetail && !oceanVoxels()) pr.y = oceanY() + oceanSwellH(pr.xz);
        rd = normalize(pr - ro);
      }
      vec3 nfw = front ? nw : -nw;
      float cosI = -dot(rd, nfw);
      if (cosI <= 0.0) { nfw = nf; cosI = abs(dot(rd, nf)); }  // ola vista de espaldas: normal plana
      float eta = front ? 1.0 / m.ior : m.ior;
      float F = fresnelDielectric(cosI, eta);
      writeGuides(g, waterGuideAlbedo(), nfw, 0.0, p, vec3(0.04));
      if (++passes > 24u) break;
      footW = footprint;  // ray cones: el ancho en la superficie es el del nuevo origen
      if (rnd(seed) < F) {
        passSetLobe(2u, bounce);
        rd = reflect(rd, nfw);  // espejo: el ángulo de dispersión no cambia
        if (dot(rd, nf) <= 0.0) rd -= 2.0 * dot(rd, nf) * nf;  // la ola la mandó bajo la superficie
        ro = offsetRay(pr, nf);
      } else {
        passSetLobe(3u, bounce);
        rd = refract(rd, nfw, eta);
        footA *= eta;  // refracción: el cono se estrecha al entrar (eta<1) y se abre al salir
        if (dot(rd, nf) >= 0.0) rd -= 2.0 * dot(rd, nf) * nf;
        rd = normalize(rd);
        ro = offsetRay(pr, -nf);
        inWater = front;
      }
      continue;
    }
    if (m.type == MAT_WATER || m.type == MAT_GLASS) {
      writeGuides(g, tx.rgb * 0.2, nf, 0.0, p, vec3(0.04));
      if (++passes > 24u) break;
      footW = footprint;  // lámina fina: ni reflexión ni paso recto abren el cono
      float cosI = abs(dot(rd, ng));
      // Lámina fina: reflexión de Fresnel o paso recto teñido
      float F = fresnelDielectric(cosI, 1.0 / 1.5);
      if (rnd(seed) < F) {
        passSetLobe(2u, bounce);
        rd = reflect(rd, nf); ro = offsetRay(p, nf); specular = true;
      } else {
        passSetLobe(3u, bounce);
        beta *= surfaceTransmittance(m, tx) / 0.96;
        ro = offsetRay(p, -nf);
      }
      continue;
    }

    // --- Difuso (opaco / alpha test), con especular y relieve si el texture pack trae LabPBR ----
    vec3 albedo = clamp(tx.rgb, 0.0, 0.98);
    // Bordes iluminados. No en el océano (espuma o tono claro pintados como opaco): los rayos de
    // screenEdge no lo ven (no está en el TLAS), así que casi todo texel pintado salía como "canto"
    // y las paredes de sus vóxeles se aclaraban en una cuadrícula por bloques
    if (bounce == 0u && passes == 0u && !ocean && fu.styleParams.x > 0.0 && screenEdge(p, nf)) {
      albedo *= 1.0 + fu.styleParams.x;
    }
    const vec3 wo = -rd;
    float packEmit, ao;
    Surface surf = ocean ? makeSurface(m, 0u, bary, uv, ng, front, wo, albedo, footprint, packEmit, ao)
                         : makeSurface(m, tri, bary, uv, ng, front, wo, albedo, footprint, packEmit, ao);
    // Emisión del pack (alfa de _s) en materiales que no son luces de la NEE: solo se ve al impactarla
    if (packEmit > 0.0 && emissivesOn && front && m.emitMode == EMIT_NONE) {
      vec3 Le = clamp(tx.rgb, 0.0, 1.0) * (packEmit * 4.0 * fu.pbrParams.y * emissiveScale);
      emissiveHere += Le;
#if !SHARC_UPDATE
      L += beta * Le;
      passAdd(beta * Le, bounce, PASS_EMIT, 1u);
#endif
    }
    {
      float NoV = max(dot(surf.n, wo), 1e-4);
      vec3 specGuide = surf.spec ? envBrdfApprox(surf.f0, surf.rough, NoV) : vec3(0.0);
      writeGuides(g, min(surf.albedo, vec3(1.0)), surf.n, surf.rough, p, specGuide);
    }
#if SHARC_QUERY
    // Caché de radiancia: en impactos indirectos (no vistos por la cámara) con un segmento más
    // largo que el vóxel, la radiancia guardada sustituye al resto del camino.
    if (sharcOn && !primary) {
      if (t > HashGridGetVoxelSize(HashGridGetLevel(p, sp.gridParameters), sp.gridParameters)) {
        SharcHitData hd;
        hd.positionWorld = p;
        hd.normalWorld = nf;
        hd.emissive = vec3(0.0);  // la emisión ya se sumó arriba (con MIS)
        vec3 cached;
        if (SharcGetCachedRadiance(sp, hd, cached, false)) {
          L += beta * cached;
          passAdd(beta * cached, bounce, PASS_DIFF_IND, 2u);
          break;
        }
      }
    }
#endif
#if SHARC_UPDATE
    if (bounce >= fu.maxBounces) { SharcUpdateMiss(sp, sstate, emissiveHere); break; }
    L = vec3(0.0);  // luz directa de este vértice (beta = 1)
#else
    if (bounce >= fu.maxBounces) break;
#endif
    vec3 pl = pixelLightPoint(p, ng);  // = p salvo con sombras pixel art
    vec3 po = offsetRay(pl, nf);

    // NEE: sol (cono de su radio angular -> penumbras suaves)
    if (sunUp()) {
      vec3 ld = sampleCone(fu.sunDir.xyz, fu.sunDir.w, rnd2(seed));
      float pdfB;
      vec3 f = evalSurface(surf, wo, ld, pdfB);
      float cosS = dot(surf.n, ld);
      if (cosS > 0.0 && dot(nf, ld) > 0.0) {
        vec3 tr = traceShadow(po, ld, 1e30);
        L += beta * f * fu.sunRadiance.rgb * cosS * tr;
        passNee(beta * f * fu.sunRadiance.rgb * cosS * tr, surf, wo, ld, f, bounce);
      }
    }

    // NEE: HDRI muestreado por importancia (MIS con el muestreo de la superficie)
    if (envOn()) {
      float pdfE;
      vec3 ld = sampleEnv(rnd2(seed), pdfE);
      float pdfB;
      vec3 f = evalSurface(surf, wo, ld, pdfB);
      float cosS = dot(surf.n, ld);
      if (cosS > 0.0 && dot(nf, ld) > 0.0 && pdfE > 0.0) {
        vec3 tr = traceShadow(po, ld, 1e30);
        float wMis = powerHeuristic(pdfE, pdfB);
        L += beta * f * envRadiance(ld) * cosS * tr * wMis / pdfE;
        passNee(beta * f * envRadiance(ld) * cosS * tr * wMis / pdfE, surf, wo, ld, f, bounce);
      }
    }

    // NEE de luces emisivas. En el primer vértice visible: reservorio ReSTIR del píxel (reusado
    // de vecinos y frames anteriores). Si no: un triángulo elegido por potencia, con MIS.
    bool usedRestir = false;
    if (emissivesOn && fu.lightCount > 0u && restirPix != RES_INVALID && primary && bounce == 0u) {
      GSurface gs = gCurBuf().g[restirPix];
      if (gs.posDepth.w > 0.0 && distance(gs.posDepth.xyz, p) < 1e-3 * max(1.0, gs.posDepth.w)) {
        usedRestir = true;
        Reservoir r = resFinalBuf().r[restirPix];
        if (r.light != RES_INVALID && r.light < fu.lightCount && r.W > 0.0) {
          LightSample ls = lightSample(r.light, vec2(r.u, r.v));
          vec3 wi = ls.pos - pl;
          float d2 = dot(wi, wi), dist = sqrt(d2);
          wi /= dist;
          float cosS = dot(surf.n, wi), cosL = dot(-wi, ls.n);
          if (cosS > 0.0 && dot(nf, wi) > 0.0 && cosL > 0.0 && maxComp(ls.Le) > 0.0) {
            float pdfB;
            vec3 f = evalSurface(surf, wo, wi, pdfB);
            vec3 tr = traceShadow(po, wi, dist * 0.999);
            L += beta * f * ls.Le * (cosS * cosL / d2) * r.W * tr;
            passNee(beta * f * ls.Le * (cosS * cosL / d2) * r.W * tr, surf, wo, wi, f, bounce);
          }
        }
      }
    }
    if (!usedRestir && emissivesOn && fu.lightCount > 0u) {
      uint li = pickLight(rnd(seed));
      LightSample ls = lightSample(li, rnd2(seed));
      vec3 wi = ls.pos - pl;
      float d2 = dot(wi, wi), dist = sqrt(d2);
      wi /= dist;
      float cosS = dot(surf.n, wi), cosL = dot(-wi, ls.n);
      if (cosS > 0.0 && dot(nf, wi) > 0.0 && cosL > 0.0 && maxComp(ls.Le) > 0.0) {
        float pdfL = ls.pdfArea * d2 / cosL;
        float pdfB;
        vec3 f = evalSurface(surf, wo, wi, pdfB);
        vec3 tr = traceShadow(po, wi, dist * 0.999);
        float wMis = powerHeuristic(pdfL, pdfB);
        L += beta * f * ls.Le * cosS * tr * wMis / pdfL;
        passNee(beta * f * ls.Le * cosS * tr * wMis / pdfL, surf, wo, wi, f, bounce);
      }
    }

#if SHARC_UPDATE
    {
      SharcHitData hd;
      hd.positionWorld = p;
      hd.normalWorld = nf;
      hd.emissive = emissiveHere;
      if (!SharcUpdateHit(sp, sstate, hd, L, rnd(seed))) break;
    }
#endif

    // Rebote: coseno (difuso) o normales visibles de GGX (especular)
    vec3 bw;
    float bpdf;
    rd = sampleSurface(surf, wo, nf, seed, bw, bpdf);
    if (bpdf <= 0.0 || maxComp(bw) <= 0.0) break;
    passSetLobe(gSampledSpec ? 2u : 1u, bounce);
    lastPdf = max(bpdf, 1e-6);
    // Ray cones: el rebote abre el cono según la rugosidad (difuso ~0.1 rad, GGX según alpha;
    // reflejo nítido no lo abre). footW ya es el ancho en esta superficie.
    footW = footprint;
    footA = gSampledSpec ? (surf.alpha < 0.2 ? 0.0 : surf.alpha * 0.5) : 0.1;
    beta *= bw;
    ro = po;
    specular = false;
    neeDone = true;
    primary = false;
    afterRestir = usedRestir;
    ++bounce;

    // Ruleta rusa a partir del tercer rebote
    if (SHARC_UPDATE == 0 && bounce >= 3u) {
      float q = clamp(maxComp(beta), 0.05, 0.95);
      if (rnd(seed) > q) break;
      beta /= q;
    }
  }
  return L;
}


// ---------------------------------------------------------------------------
// ReSTIR DI (Bitterli et al. 2020, "Spatiotemporal reservoir resampling for real-time ray tracing
// with dynamic direct lighting"), variante sesgada con reuso de visibilidad. Implementación propia.
// p̂(y) = luminancia(Le) * cosθx * cosθy / d²  (sin visibilidad ni albedo: el albedo de Lambert es
// constante por píxel y se aplica al sombrear).
float lum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

Reservoir emptyReservoir() {
  Reservoir r;
  r.light = RES_INVALID; r.u = 0.0; r.v = 0.0; r.wSum = 0.0; r.M = 0.0; r.W = 0.0; r.pad0 = 0.0; r.pad1 = 0.0;
  return r;
}

float targetPdf(LightSample ls, vec3 p, vec3 n) {
  vec3 d = ls.pos - p;
  float d2 = dot(d, d);
  if (d2 < 1e-8) return 0.0;
  vec3 wi = d * inversesqrt(d2);
  float cosS = dot(n, wi), cosL = dot(-wi, ls.n);
  if (cosS <= 0.0 || cosL <= 0.0) return 0.0;
  return lum(ls.Le) * cosS * cosL / d2;
}

void streamSample(inout Reservoir r, uint light, vec2 uv, float w, float M, inout uint seed) {
  r.wSum += w;
  r.M += M;
  if (w > 0.0 && rnd(seed) * r.wSum < w) { r.light = light; r.u = uv.x; r.v = uv.y; }
}

// Añade el reservorio 'q' (de otro píxel/frame) re-evaluando su muestra en este punto
void combineReservoir(inout Reservoir r, Reservoir q, vec3 p, vec3 n, inout uint seed) {
  if (q.M <= 0.0) return;
  float w = 0.0;
  if (q.light != RES_INVALID && q.light < fu.lightCount && q.W > 0.0)
    w = targetPdf(lightSample(q.light, vec2(q.u, q.v)), p, n) * q.W * q.M;
  streamSample(r, q.light, vec2(q.u, q.v), w, q.M, seed);
}

void finalizeReservoir(inout Reservoir r, vec3 p, vec3 n) {
  float ph = (r.light != RES_INVALID && r.light < fu.lightCount) ? targetPdf(lightSample(r.light, vec2(r.u, r.v)), p, n) : 0.0;
  r.W = (ph > 0.0 && r.M > 0.0) ? r.wSum / (r.M * ph) : 0.0;
}

bool similarSurface(GSurface a, GSurface b) {
  return b.posDepth.w > 0.0 && dot(a.normal.xyz, b.normal.xyz) > 0.9 &&
         abs(a.posDepth.w - b.posDepth.w) < 0.1 * a.posDepth.w;
}

// Pase 1: primer impacto difuso del rayo de cámara + candidatos iniciales por RIS
void restirInitialMain() {
  uvec2 pix = gl_GlobalInvocationID.xy;
  gPix = pix;
  if (pix.x >= fu.renderSize.x || pix.y >= fu.renderSize.y) return;
  uint idx = pix.y * fu.renderSize.x + pix.x;
  GSurface gs;
  gs.posDepth = vec4(0.0);
  gs.normal = vec4(0.0, 1.0, 0.0, 0.0);
  Reservoir r = emptyReservoir();

  vec3 ro, rd;
  cameraRay(pix, 0u, ro, rd);
  uint tri; vec2 bary; float t; bool front;
  // El mismo primer impacto que el path tracer (curvado: las nubes también tapan)
  bool hitR;
  if (curveOn()) {
    vec3 o2, d2; float sp; ivec2 c2; uint m2;
    hitR = traceView(true, ro, rd, cloudsOn(), curveCloudHole(), o2, d2, tri, bary, t, front, sp, c2, m2) == 1;
    rd = d2;
    if (hitR && beyondClipEnd(o2 + d2 * t)) hitR = false;
  } else {
    hitR = traceClosest(ro, rd, 1e30, tri, bary, t, front);
    if (hitR && beyondClipEnd(ro + rd * t)) hitR = false;
  }
  if (hitR && tri != OCEAN_TRI) {
    vec3 p, ng; vec2 uv; float area2;
    hitGeometry(tri, bary, rd, p, uv, ng, area2, front);
    Material m = triMat(tri);
    if (m.type != MAT_WATER && m.type != MAT_GLASS) {
      vec3 nf = front ? ng : -ng;
      vec3 fwd = -vec3(fu.viewInverse[2]);
      vec3 pv = curveOn() ? curveToBent(p) : p;  // profundidad como la ve la cámara
      gs.posDepth = vec4(p, max(dot(pv - fu.camPos.xyz, fwd), 1e-3));
      gs.normal = vec4(nf, 1.0);
      if ((fu.flags & FLAG_EMISSIVES) != 0u && fu.lightCount > 0u) {
        uint seed = initRNG(pix, fu.frameIndex * 7u + 31337u);
        uint candidates = max(fu.restirParams.x, 1u);
        for (uint i = 0u; i < candidates; ++i) {
          uint li = pickLight(rnd(seed));
          vec2 luv = rnd2(seed);
          LightSample ls = lightSample(li, luv);
          float w = ls.pdfArea > 0.0 ? targetPdf(ls, p, nf) / ls.pdfArea : 0.0;
          streamSample(r, li, luv, w, 1.0, seed);
        }
        finalizeReservoir(r, p, nf);
        // Reuso de visibilidad: una muestra ocluida no se propaga a vecinos ni a frames futuros
        if (r.W > 0.0) {
          LightSample ls = lightSample(r.light, vec2(r.u, r.v));
          vec3 pl = pixelLightPoint(p, ng);
          vec3 d = ls.pos - pl;
          float dist = length(d);
          if (maxComp(traceShadow(offsetRay(pl, nf), d / dist, dist * 0.999)) <= 0.0) r.W = 0.0;
        }
      }
    }
  }
  gCurBuf().g[idx] = gs;
  resInitBuf().r[idx] = r;
}

// Pase 2: reuso temporal (reproyección con la cámara anterior)
void restirTemporalMain() {
  uvec2 pix = gl_GlobalInvocationID.xy;
  gPix = pix;
  if (pix.x >= fu.renderSize.x || pix.y >= fu.renderSize.y) return;
  uint idx = pix.y * fu.renderSize.x + pix.x;
  GSurface gs = gCurBuf().g[idx];
  Reservoir cur = resInitBuf().r[idx];
  if (gs.posDepth.w <= 0.0 || (fu.flags & FLAG_RESTIR_HISTORY) == 0u || fu.restirParams.z == 0u) {
    resTemporalBuf().r[idx] = cur;
    return;
  }
  uint seed = initRNG(pix, fu.frameIndex * 11u + 7919u);
  vec3 p = gs.posDepth.xyz, n = gs.normal.xyz;
  Reservoir r = emptyReservoir();
  combineReservoir(r, cur, p, n, seed);
  vec4 pc = fu.prevViewProj * vec4(curveOn() ? curveToBent(p) : p, 1.0);  // reproyección en el mundo visto
  if (pc.w > 0.0) {
    vec2 prv = (pc.xy / pc.w * 0.5 + 0.5) * vec2(fu.renderSize);
    ivec2 q = ivec2(floor(prv));
    if (q.x >= 0 && q.y >= 0 && q.x < int(fu.renderSize.x) && q.y < int(fu.renderSize.y)) {
      uint qi = uint(q.y) * fu.renderSize.x + uint(q.x);
      GSurface gp = gPrevBuf().g[qi];
      if (gp.posDepth.w > 0.0 && dot(gp.normal.xyz, n) > 0.9 && distance(gp.posDepth.xyz, p) < 0.05 + 0.02 * gs.posDepth.w) {
        Reservoir prev = resPrevBuf().r[qi];
        prev.M = min(prev.M, float(fu.restirParams.z) * max(cur.M, 1.0));  // limita el peso de la historia
        combineReservoir(r, prev, p, n, seed);
      }
    }
  }
  finalizeReservoir(r, p, n);
  resTemporalBuf().r[idx] = r;
}

// Pase 3: reuso espacial (vecinos aleatorios con superficie parecida)
void restirSpatialMain() {
  uvec2 pix = gl_GlobalInvocationID.xy;
  gPix = pix;
  if (pix.x >= fu.renderSize.x || pix.y >= fu.renderSize.y) return;
  uint idx = pix.y * fu.renderSize.x + pix.x;
  GSurface gs = gCurBuf().g[idx];
  Reservoir self = resTemporalBuf().r[idx];
  if (gs.posDepth.w <= 0.0 || fu.restirParams.y == 0u) {
    resFinalBuf().r[idx] = self;
    return;
  }
  uint seed = initRNG(pix, fu.frameIndex * 13u + 104729u);
  vec3 p = gs.posDepth.xyz, n = gs.normal.xyz;
  Reservoir r = emptyReservoir();
  combineReservoir(r, self, p, n, seed);
  float radius = float(max(fu.restirParams.w, 1u));
  for (uint k = 0u; k < fu.restirParams.y; ++k) {
    ivec2 q = ivec2(vec2(pix) + 0.5 + sampleDisk(rnd2(seed)) * radius);
    if (q == ivec2(pix) || q.x < 0 || q.y < 0 || q.x >= int(fu.renderSize.x) || q.y >= int(fu.renderSize.y)) continue;
    uint qi = uint(q.y) * fu.renderSize.x + uint(q.x);
    if (!similarSurface(gs, gCurBuf().g[qi])) continue;
    combineReservoir(r, resTemporalBuf().r[qi], p, n, seed);
  }
  finalizeReservoir(r, p, n);
  resFinalBuf().r[idx] = r;
}
// ---------------------------------------------------------------------------
// Pase de render: N muestras por píxel, acumulación y guías para los denoisers
void renderMain() {
  uvec2 pix = gl_GlobalInvocationID.xy + uvec2(0u, sliceRow0);
  if (pix.x >= fu.renderSize.x || pix.y >= fu.renderSize.y) return;
  gPix = pix;
  const bool accumulate = (fu.flags & FLAG_ACCUMULATE) != 0u;
  uint seed = initRNG(pix, fu.frameIndex);
  const uint pixIdx = pix.y * fu.renderSize.x + pix.x;
  const bool restirOn = (fu.flags & FLAG_RESTIR) != 0u;

  vec3 origin = fu.viewInverse[3].xyz;
  vec3 sum = vec3(0.0);
  Guides g; g.written = false;
  Guides gTmp;

  uint spp = max(fu.samplesPerFrame, 1u);
  gPassPix = pixIdx;
  for (uint s = 0u; s < spp; ++s) {
    // Jitter aleatorio al acumular; secuencia Halton fija (desde CPU) para DLSS-RR
    vec3 ro, rd;
    cameraRay(pix, s, ro, rd);
    vec3 radiance;
    gSampleIndex = s;
    if (s == 0u) radiance = tracePath(ro, rd, seed, g, restirOn ? pixIdx : RES_INVALID);
    else { gTmp.written = true; radiance = tracePath(ro, rd, seed, gTmp, RES_INVALID); }
    if (kRenderPasses) {  // el mismo descarte y recorte que la imagen, por canal, en cada pase
      const bool bad = any(isnan(radiance)) || any(isinf(radiance));
      const vec3 cl = min(radiance, vec3(256.0));
      const vec3 k = bad ? vec3(0.0) : vec3(radiance.x > 0.0 ? cl.x / radiance.x : 1.0,
                                           radiance.y > 0.0 ? cl.y / radiance.y : 1.0,
                                           radiance.z > 0.0 ? cl.z / radiance.z : 1.0);
      PassBuf pb = PassBuf(fu.passAddr.xy);
      const uint np = fu.passAddr.z;
      const bool first = s == 0u && !(accumulate && fu.accumulated != 0u);
      for (uint i = 0u; i < uint(PASS_COUNT); ++i) {
        const vec4 prev = first ? vec4(0.0) : pb.v[i * np + pixIdx];
        pb.v[i * np + pixIdx] = prev + vec4(pb.v[(uint(PASS_COUNT) + i) * np + pixIdx].xyz * k, 1.0);
      }
    }
    if (any(isnan(radiance)) || any(isinf(radiance))) radiance = vec3(0.0);
    radiance = min(radiance, vec3(256.0));  // anti-fireflies conservador
    sum += radiance;
  }

  ivec2 ip = ivec2(pix);
  if (accumulate) {
    vec4 prev = fu.accumulated == 0u ? vec4(0.0) : imageLoad(accumImg, ip);
    imageStore(accumImg, ip, prev + vec4(sum, float(spp)));
  } else {
    imageStore(accumImg, ip, vec4(sum, float(spp)));
  }
  imageStore(colorImg, ip, vec4(sum / float(spp), 1.0));

  // Guías para denoisers (albedo, normal, profundidad, movimiento)
  if (!g.written) { g.albedo = vec3(0.0); g.normal = vec3(0, 1, 0); g.rough = 1.0; g.depth = 1e4; g.pos = origin; g.specAlbedo = vec3(0.0); }
  imageStore(albedoImg, ip, vec4(g.albedo, 1.0));
  imageStore(normalImg, ip, vec4(g.normal, g.rough));
  imageStore(depthImg, ip, vec4(g.depth));
  imageStore(specAlbedoImg, ip, vec4(g.specAlbedo, 1.0));
  vec4 cc = fu.viewProj * vec4(g.pos, 1.0);
  vec4 pc = fu.prevViewProj * vec4(g.pos, 1.0);
  vec2 cur = (cc.xy / cc.w * 0.5 + 0.5) * vec2(fu.renderSize);
  vec2 prv = (pc.xy / pc.w * 0.5 + 0.5) * vec2(fu.renderSize);
  imageStore(motionImg, ip, vec4(prv - cur, 0.0, 0.0));
}
