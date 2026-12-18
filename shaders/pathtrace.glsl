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

vec3 emitted(Material m, vec4 tex) {
  if (m.emitMode == EMIT_FULL) return tex.rgb * m.emission;
  if (m.emitMode == EMIT_MASKED) {
    // Solo los texels claros (llama de antorcha/linterna); el metal oscuro no emite.
    float k = smoothstep(0.45, 0.8, maxComp(tex.rgb));
    return tex.rgb * m.emission * k;
  }
  return vec3(0.0);
}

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
bool acceptCandidate(uint tri, vec2 bary) {
  Material m = triMat(tri);
  vec4 t = texel(m, triUV(tri, bary));
  if (m.type == MAT_CUTOUT) return t.a >= m.alphaCutoff;
  if (m.type == MAT_GLASS) return t.a > 0.02;
  return true;  // agua
}

bool traceClosest(vec3 o, vec3 d, float tmax, out uint tri, out vec2 bary, out float t, out bool front) {
  rayQueryEXT rq;
  rayQueryInitializeEXT(rq, tlas, gl_RayFlagsNoneEXT, 0xFF, o, 0.0, d, tmax);
  while (rayQueryProceedEXT(rq)) {
    if (rayQueryGetIntersectionTypeEXT(rq, false) == gl_RayQueryCandidateIntersectionTriangleEXT) {
      uint ct = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, false)),
                          uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, false)));
      if (acceptCandidate(ct, rayQueryGetIntersectionBarycentricsEXT(rq, false)))
        rayQueryConfirmIntersectionEXT(rq);
    }
  }
  if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionNoneEXT) return false;
  tri   = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)),
                    uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, true)));
  bary  = rayQueryGetIntersectionBarycentricsEXT(rq, true);
  t     = rayQueryGetIntersectionTEXT(rq, true);
  front = rayQueryGetIntersectionFrontFaceEXT(rq, true);
  return true;
}

// Visibilidad con transmitancia: el cristal tintado y el agua colorean las sombras.
vec3 traceShadow(vec3 o, vec3 d, float tmax) {
  vec3 T = vec3(1.0);
  rayQueryEXT rq;
  rayQueryInitializeEXT(rq, tlas, gl_RayFlagsTerminateOnFirstHitEXT, 0xFF, o, 0.0, d, tmax);
  while (rayQueryProceedEXT(rq)) {
    if (rayQueryGetIntersectionTypeEXT(rq, false) == gl_RayQueryCandidateIntersectionTriangleEXT) {
      uint ct = globalTri(uint(rayQueryGetIntersectionInstanceIdEXT(rq, false)),
                          uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, false)));
      Material m = triMat(ct);
      vec4 tx = texel(m, triUV(ct, rayQueryGetIntersectionBarycentricsEXT(rq, false)));
      if (m.type == MAT_CUTOUT) {
        if (tx.a >= m.alphaCutoff) rayQueryConfirmIntersectionEXT(rq);
      } else if (m.type == MAT_WATER || tx.a > 0.02) {
        T *= surfaceTransmittance(m, tx);
        if (maxComp(T) < 1e-3) { T = vec3(0.0); rayQueryTerminateEXT(rq); }
      }
    }
  }
  if (rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT) return vec3(0.0);
  return T;
}

// ---------------------------------------------------------------------------
// Rayo de cámara de la muestra 'sampleIdx' del píxel. Usa su propio RNG para que el pase inicial
// de ReSTIR y el path tracer generen exactamente el mismo rayo (y el mismo primer impacto).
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
    vec2 lens = sampleDisk(rnd2(cs)) * lensR;
    ro += vec3(fu.viewInverse[0]) * lens.x + vec3(fu.viewInverse[1]) * lens.y;
    rd = normalize(focusP - ro);
  }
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
vec3 proceduralSky(vec3 d, bool withSunDisk) {
  vec3 col = vec3(0.0);
  float c = dot(d, fu.sunDir.xyz);
  if (skyOn()) {
    float y = d.y;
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

struct Guides { vec3 albedo; vec3 normal; float rough; float depth; vec3 pos; vec3 specAlbedo; bool written; };

void writeGuides(inout Guides g, vec3 albedo, vec3 n, float rough, vec3 pos, vec3 spec) {
  if (g.written) return;
  g.albedo = albedo; g.normal = n; g.rough = rough; g.pos = pos; g.specAlbedo = spec; g.written = true;
  vec3 fwd = -vec3(fu.viewInverse[2]);
  g.depth = dot(pos - fu.camPos.xyz, fwd);
}

// restirPix: índice del píxel cuyo reservorio ReSTIR se usa en el primer vértice difuso
// (RES_INVALID = NEE emisiva normal).
vec3 tracePath(vec3 ro, vec3 rd, inout uint seed, inout Guides g, uint restirPix) {
  vec3 L = vec3(0.0), beta = vec3(1.0);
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
  bool inWater = false;
  uint bounce = 0u, passes = 0u;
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
    bool hit = traceClosest(ro, rd, 1e30, tri, bary, t, front);
    float tHit = hit ? t : 1e30;

    // Niebla: medio homogéneo con dispersión isotrópica (rayos de luz volumétricos).
    if (fogOn && !inWater) {
      float ts = -log(max(1.0 - rnd(seed), 1e-7)) / fu.fog.w;
      if (ts < tHit) {
        vec3 p = ro + rd * ts;
        beta *= fu.fog.rgb;
        if (sunUp()) {
          vec3 ld = sampleCone(fu.sunDir.xyz, fu.sunDir.w, rnd2(seed));
          vec3 tr = traceShadow(p, ld, 1e30);
          L += beta * tr * fu.sunRadiance.rgb * (0.25 * INV_PI);
        }
        writeGuides(g, fu.fog.rgb, -rd, 1.0, p, vec3(0.0));
        if (++bounce > fu.maxBounces) break;
        ro = p; rd = sampleSphere(rnd2(seed));
        specular = false; lastPdf = 0.25 * INV_PI; neeDone = false; primary = false; afterRestir = false;
        continue;
      }
    }

    if (!hit) {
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
        L += beta * proceduralSky(rd, true);
      } else if (envOn()) {
        float wEnv = (neeDone && !specular) ? powerHeuristic(lastPdf, envPdf(rd)) : 1.0;
        L += beta * envRadiance(rd) * wEnv;
        if (specular) L += beta * sunDisk(rd);
      } else {
        L += beta * skyRadiance(rd, specular);
      }
      writeGuides(g, vec3(1.0), -rd, 1.0, ro + rd * 1e4, vec3(0.0));
      break;
    }

    // --- Datos del impacto ---------------------------------------------------
    vec3 p, ng; vec2 uv; float area2;
    hitGeometry(tri, bary, rd, p, uv, ng, area2, front);
    vec3 nf = front ? ng : -ng;   // normal orientada hacia el rayo
    Material m = triMat(tri);
    vec4 tx = texel(m, uv);

    // Absorción dentro del agua (Beer-Lambert con el color del agua)
    if (inWater) {
      vec3 wc = clamp(m.type == MAT_WATER ? m.baseColor.rgb : vec3(0.35, 0.55, 0.9), 0.02, 1.0);
      beta *= exp(log(wc) * (min(t, 48.0) / 1.5));  // ~1.5 bloques -> color del agua
    }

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
#endif
    }

    // --- Superficies especulares (agua / cristal): no cuentan como rebote ------
    // Turbidez del agua: parte de la luz se dispersa en la superficie con el color del agua
    // (aprox. barata de la dispersión volumétrica; da el azul característico de Minecraft).
    bool waterAsDiffuse = false;
    if (m.type == MAT_WATER && front && waterRefl) {
      float cosI = abs(dot(rd, ng));
      float F = fresnelDielectric(cosI, 1.0 / m.ior);
      float u = rnd(seed);
      if (u >= F && u < F + (1.0 - F) * 0.45) waterAsDiffuse = true;
      else if (u < F) { rd = reflect(rd, nf); ro = offsetRay(p, nf); specular = true;
                        writeGuides(g, tx.rgb * 0.2, nf, 0.0, p, vec3(0.04)); if (++passes > 24u) break; continue; }
      else { rd = normalize(refract(rd, nf, 1.0 / m.ior)); ro = offsetRay(p, -nf); inWater = true; specular = true;
             writeGuides(g, tx.rgb * 0.2, nf, 0.0, p, vec3(0.04)); if (++passes > 24u) break; continue; }
    }
    if (!waterAsDiffuse && (m.type == MAT_WATER || m.type == MAT_GLASS)) {
      writeGuides(g, tx.rgb * 0.2, nf, 0.0, p, vec3(0.04));
      if (++passes > 24u) break;
      float cosI = abs(dot(rd, ng));
      if (m.type == MAT_WATER && waterRefl) {
        float eta = front ? (1.0 / m.ior) : m.ior;
        float F = fresnelDielectric(cosI, eta);
        if (rnd(seed) < F) {
          rd = reflect(rd, nf); ro = offsetRay(p, nf);
        } else {
          rd = normalize(refract(rd, nf, eta)); ro = offsetRay(p, -nf);
          inWater = front;
        }
        specular = true;
        continue;
      }
      // Lámina fina: reflexión de Fresnel o paso recto teñido
      float F = fresnelDielectric(cosI, 1.0 / 1.5);
      if (rnd(seed) < F) {
        rd = reflect(rd, nf); ro = offsetRay(p, nf); specular = true;
      } else {
        beta *= surfaceTransmittance(m, tx) / 0.96;
        ro = offsetRay(p, -nf);
      }
      continue;
    }

    // --- Difuso (opaco / alpha test) -------------------------------------------
    vec3 albedo = waterAsDiffuse ? clamp(m.baseColor.rgb * 1.6 + 0.04, 0.0, 0.9) : clamp(tx.rgb, 0.0, 0.98);
    writeGuides(g, albedo, nf, 1.0, p, vec3(0.0));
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
    vec3 po = offsetRay(p, nf);

    // NEE: sol (cono de su radio angular -> penumbras suaves)
    if (sunUp()) {
      vec3 ld = sampleCone(fu.sunDir.xyz, fu.sunDir.w, rnd2(seed));
      float cosS = dot(nf, ld);
      if (cosS > 0.0) {
        vec3 tr = traceShadow(po, ld, 1e30);
        L += beta * albedo * INV_PI * fu.sunRadiance.rgb * cosS * tr;
      }
    }

    // NEE: HDRI muestreado por importancia (MIS con el muestreo coseno)
    if (envOn()) {
      float pdfE;
      vec3 ld = sampleEnv(rnd2(seed), pdfE);
      float cosS = dot(nf, ld);
      if (cosS > 0.0 && pdfE > 0.0) {
        vec3 tr = traceShadow(po, ld, 1e30);
        float wMis = powerHeuristic(pdfE, cosS * INV_PI);
        L += beta * albedo * INV_PI * envRadiance(ld) * cosS * tr * wMis / pdfE;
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
          vec3 wi = ls.pos - p;
          float d2 = dot(wi, wi), dist = sqrt(d2);
          wi /= dist;
          float cosS = dot(nf, wi), cosL = dot(-wi, ls.n);
          if (cosS > 0.0 && cosL > 0.0 && maxComp(ls.Le) > 0.0) {
            vec3 tr = traceShadow(po, wi, dist * 0.999);
            L += beta * albedo * INV_PI * ls.Le * (cosS * cosL / d2) * r.W * tr;
          }
        }
      }
    }
    if (!usedRestir && emissivesOn && fu.lightCount > 0u) {
      uint li = pickLight(rnd(seed));
      LightSample ls = lightSample(li, rnd2(seed));
      vec3 wi = ls.pos - p;
      float d2 = dot(wi, wi), dist = sqrt(d2);
      wi /= dist;
      float cosS = dot(nf, wi), cosL = dot(-wi, ls.n);
      if (cosS > 0.0 && cosL > 0.0 && maxComp(ls.Le) > 0.0) {
        float pdfL = ls.pdfArea * d2 / cosL;
        vec3 tr = traceShadow(po, wi, dist * 0.999);
        float wMis = powerHeuristic(pdfL, cosS * INV_PI);
        L += beta * albedo * INV_PI * ls.Le * cosS * tr * wMis / pdfL;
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

    // Rebote difuso (coseno)
    rd = cosineSampleHemisphere(nf, rnd2(seed));
    lastPdf = max(dot(nf, rd), 1e-6) * INV_PI;
    beta *= albedo;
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
  if (pix.x >= fu.renderSize.x || pix.y >= fu.renderSize.y) return;
  uint idx = pix.y * fu.renderSize.x + pix.x;
  GSurface gs;
  gs.posDepth = vec4(0.0);
  gs.normal = vec4(0.0, 1.0, 0.0, 0.0);
  Reservoir r = emptyReservoir();

  vec3 ro, rd;
  cameraRay(pix, 0u, ro, rd);
  uint tri; vec2 bary; float t; bool front;
  if (traceClosest(ro, rd, 1e30, tri, bary, t, front)) {
    vec3 p, ng; vec2 uv; float area2;
    hitGeometry(tri, bary, rd, p, uv, ng, area2, front);
    Material m = triMat(tri);
    if (m.type != MAT_WATER && m.type != MAT_GLASS) {
      vec3 nf = front ? ng : -ng;
      vec3 fwd = -vec3(fu.viewInverse[2]);
      gs.posDepth = vec4(p, max(dot(p - fu.camPos.xyz, fwd), 1e-3));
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
          vec3 d = ls.pos - p;
          float dist = length(d);
          if (maxComp(traceShadow(offsetRay(p, nf), d / dist, dist * 0.999)) <= 0.0) r.W = 0.0;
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
  vec4 pc = fu.prevViewProj * vec4(p, 1.0);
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
  uvec2 pix = gl_GlobalInvocationID.xy;
  if (pix.x >= fu.renderSize.x || pix.y >= fu.renderSize.y) return;
  const bool accumulate = (fu.flags & FLAG_ACCUMULATE) != 0u;
  uint seed = initRNG(pix, fu.frameIndex);
  const uint pixIdx = pix.y * fu.renderSize.x + pix.x;
  const bool restirOn = (fu.flags & FLAG_RESTIR) != 0u;

  vec3 origin = fu.viewInverse[3].xyz;
  vec3 sum = vec3(0.0);
  Guides g; g.written = false;
  Guides gTmp;

  uint spp = max(fu.samplesPerFrame, 1u);
  for (uint s = 0u; s < spp; ++s) {
    // Jitter aleatorio al acumular; secuencia Halton fija (desde CPU) para DLSS-RR
    vec3 ro, rd;
    cameraRay(pix, s, ro, rd);
    vec3 radiance;
    if (s == 0u) radiance = tracePath(ro, rd, seed, g, restirOn ? pixIdx : RES_INVALID);
    else { gTmp.written = true; radiance = tracePath(ro, rd, seed, gTmp, RES_INVALID); }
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
