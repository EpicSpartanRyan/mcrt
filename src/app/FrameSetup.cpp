#include "app/FrameSetup.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mcrt {

std::string formatGB(uint64_t bytes) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.2f GB", double(bytes) / 1e9);
  return buf;
}

ExportMemoryPlan planExportMemory(const ExportMemoryInput& in) {
  ExportMemoryPlan p;
  const uint64_t needReduced = in.targetReduced + in.optixExtra;
  const uint64_t needOff = in.targetOff + in.optixExtra;
  const bool known = in.freeBytes > 0;
  if (!in.restirWanted) {
    p.restirNote = "sin ReSTIR (desactivado en los ajustes)";
  } else if (!in.sceneHasLights) {
    p.restirNote = "sin ReSTIR (la escena no tiene luces emisivas)";
  } else if (!known || needReduced <= in.freeBytes) {
    p.restir = RestirMemory::Reduced;
    p.restirNote = "ReSTIR reducido para exportar: sin reuso temporal, " +
                   std::to_string(restirBufferCount(RestirMemory::Reduced)) + " de " +
                   std::to_string(restirBufferCount(RestirMemory::Full)) + " buffers (" +
                   formatGB(in.targetReduced - in.targetOff) + ")";
  } else {
    p.restirNote = "AVISO: ReSTIR desactivado en la exportación: con ReSTIR reducido necesita ~" +
                   formatGB(needReduced) + " y hay " + formatGB(in.freeBytes) + " libres";
  }
  p.needBytes = p.restir == RestirMemory::Reduced ? needReduced : needOff;
  p.fits = !known || p.needBytes <= in.freeBytes;
  if (!known)
    p.restirNote += ". AVISO: VRAM libre desconocida (sin VK_EXT_memory_budget), no se pudo comprobar antes de empezar";
  return p;
}

static float halton(uint32_t i, uint32_t b) {
  float f = 1.0f, r = 0.0f;
  while (i > 0) {
    f /= float(b);
    r += f * float(i % b);
    i /= b;
  }
  return r;
}

glm::vec2 haltonJitter(uint32_t frame) {
  uint32_t i = (frame % 32u) + 1u;
  return {halton(i, 2) - 0.5f, halton(i, 3) - 0.5f};
}

float focusPointDepth(const RenderSettings& s, const Camera& cam, bool curveActive, bool curveAtEye) {
  glm::vec3 p = s.focusPoint;
  if (curveActive) {  // misma caída que curveDrop() en el shader
    const glm::vec3 c = curveAtEye ? cam.position() : cam.target;
    const glm::vec2 q(p.x - c.x, p.z - c.z);
    p.y -= glm::dot(q, q) * 0.5f / std::max(s.planetRadius, 1.0f);
  }
  return -(cam.view() * glm::vec4(p, 1.0f)).z;
}

gpu::FrameUniforms makeFrameUniforms(const FrameInputs& in) {
  const RenderSettings& s = *in.settings;
  Camera cam = in.camera;
  cam.fovY = s.fov;
  glm::mat4 view = cam.view();
  glm::mat4 proj = cam.projection(in.aspect);

  gpu::FrameUniforms fu{};
  fu.viewInverse = glm::inverse(view);
  fu.projInverse = glm::inverse(proj);
  fu.viewProj = proj * view;
  fu.prevViewProj = in.prevViewProj;
  fu.camPos = glm::vec4(cam.position(), s.lensRadius());

  SunSky sky = computeSunSky(s);
  float halfAngle = glm::radians(std::max(0.01f, s.sunSize) * 0.5f);
  float cosMax = std::cos(halfAngle);
  float solidAngle = 2.0f * 3.14159265f * (1.0f - cosMax);
  const bool hdri = s.useHdri && in.envLoaded;
  fu.sunDir = glm::vec4(sky.sunDir, cosMax);
  // Con HDRI el sol ya está en la imagen: el procedural solo ilumina si se pide (FLAG_ENV_SUN),
  // pero se sigue dibujando en el cielo de fondo
  fu.sunRadiance = glm::vec4(sky.sunIrradiance, solidAngle);
  fu.envParams = glm::vec4(glm::radians(s.hdriRotation), s.hdriIntensity, in.envDist.x, in.envDist.y);
  fu.skyZenith = glm::vec4(sky.zenith, 0.0f);
  fu.skyHorizon = glm::vec4(sky.horizon, 0.0f);
  fu.groundColor = glm::vec4(sky.ground, 0.0f);
  fu.fog = glm::vec4(s.fogColor, s.fogDensity);
  fu.fogParams = glm::vec4(s.fogAnisotropy, s.fogFalloff, s.fogBaseY, s.fogSunScale);
  fu.fogParams2 = glm::vec4(s.fogHaze, s.fogPatchiness, 0.0f, 0.0f);
  fu.cloudParams = glm::vec4(s.cloudHeight, s.cloudThickness, s.cloudCellSize, s.cloudCoverage);
  fu.cloudParams2 = glm::vec4(s.cloudRoundness, s.cloudShadows, 0.0f, 0.0f);
  // Mundo esférico: centro (xz) bajo la cámara o el pivote, 1/(2R) y la Y por encima de la que ya no
  // hay nada que ver (escena, océano y nubes): un rayo curvado que la supera subiendo ya es cielo
  {
    const glm::vec3 c = in.curveAtEye ? in.camera.position() : in.camera.target;
    float ceilY = std::max(in.sceneMax.y, s.oceanY + 2.0f);
    if (s.clouds) ceilY = std::max(ceilY, s.cloudHeight + s.cloudThickness * 2.5f);
    fu.curveParams = glm::vec4(c.x, c.z, 0.5f / std::max(s.planetRadius, 1.0f), ceilY + 1.0f);
  }
  fu.params = glm::vec4(s.focusDistance, s.emissiveScale, s.skyIntensity, s.clipEnd);  // w = clip end
  fu.lensParams = glm::vec4(float(s.blades), glm::radians(s.bladeRotation), s.apertureRatio, s.clipStart);
  fu.jitter = in.jitter;
  fu.samplesPerFrame = uint32_t(std::max(1, in.samplesPerFrame));
  fu.maxBounces = uint32_t(std::clamp(s.maxBounces, 1, 8));
  fu.flags = (s.skyEnabled ? FLAG_SKY : 0u) | (s.emissivesEnabled ? FLAG_EMISSIVES : 0u) |
             (s.waterReflective ? FLAG_WATER_REFL : 0u) | (s.fogEnabled ? FLAG_FOG : 0u) |
             (in.accumulate ? FLAG_ACCUMULATE : 0u) | (in.useJitter ? FLAG_JITTER : 0u) |
             (hdri ? FLAG_ENV_HDRI : 0u) | (hdri && s.hdriVisible ? FLAG_ENV_VISIBLE : 0u) |
             (hdri && s.hdriKeepSun ? FLAG_ENV_SUN : 0u) | (s.sharc ? FLAG_SHARC : 0u) |
             (s.restir ? FLAG_RESTIR : 0u) | (s.ocean ? FLAG_OCEAN : 0u) |
             (s.pixelLighting ? FLAG_PIXEL_LIGHT : 0u) | (s.clouds && s.skyEnabled ? FLAG_CLOUDS : 0u) |
             (s.curvedWorld ? FLAG_CURVE : 0u);
  // Agua: el color es la transmitancia tras 'waterClarity' bloques -> absorción = -ln(color) / distancia
  {
    glm::vec3 c = glm::clamp(s.waterColor, glm::vec3(0.01f), glm::vec3(0.999f));
    float d = std::max(s.waterClarity, 0.25f);
    fu.waterMedium = glm::vec4(-glm::log(c) / d, std::max(s.waterTurbidity, 0.0f) / d);
    fu.waterWaves = glm::vec4(s.waveStrength, std::max(s.waveScale, 0.25f), s.oceanY, 1.333f);
    fu.waterExtra = glm::vec4(s.waterWhitecaps, s.waterShore, s.waterFalls, s.waterPixelArt ? 1.0f : 0.0f);
    fu.waterExtraColor = glm::vec4(s.waterColor, 0.0f);
    fu.waterStyle = glm::vec4(float(s.waterStyle), s.waterFoam, s.waterStyle == 1 ? s.waterSparkles : 0.0f, s.waterCaustics);
  }
  // Bordes iluminados: el grosor se da en píxeles de salida; el path tracer trabaja a renderScale
  fu.styleParams = glm::vec4(s.edgeHighlight, 0.5f * float(s.edgeWidth) * s.renderScale, 0.0f, 0.0f);
  // SHaRC: la escala de radiancia cuantiza la suma atómica en u32 (1e3 = resolución 0.001 por muestra)
  fu.sharcParams = glm::vec4(s.sharcSceneScale, 1000.0f, float(s.sharcAccumFrames), 64.0f);
  fu.restirParams = glm::uvec4(uint32_t(s.restirCandidates), uint32_t(s.restirSpatial), s.restirTemporal ? 20u : 0u, 16u);
  fu.pbrParams = glm::vec4(s.pbrNormalStrength, s.pbrEmission, s.pbrAo, s.pbrSpecular ? 1.0f : 0.0f);

  return fu;
}

gpu::PostParams makePostParams(const RenderSettings& s, PostSource src) {
  gpu::PostParams pp{};
  pp.exposure = s.exposure;
  pp.contrast = s.contrast;
  pp.saturation = s.saturation;
  pp.vibrance = s.vibrance;
  pp.gamma = s.gamma;
  pp.tonemapper = uint32_t(s.tonemapper);
  pp.hdrPeak = s.hdrPeak;
  pp.hdrShoulder = s.hdrShoulder;
  pp.hdrContrast = s.hdrContrast;
  pp.inputScale = src == PostSource::Accumulated ? 0.0f : 1.0f;  // 0 => dividir por el nº de muestras (alfa)
  pp.bloomIntensity = s.bloom ? s.bloomIntensity : 0.0f;
  pp.warmth = s.warmth;
  pp.sdrWhiteScale = 1.0f;  // neutro: la preview lo sustituye por W/180, la exportacion no
  return pp;
}

gpu::BloomParams makeBloomParams(const RenderSettings& s) {
  gpu::BloomParams bp{};
  bp.threshold = s.bloomThreshold;
  bp.knee = 0.5f * s.bloomThreshold;  // transición suave de medio umbral: sin corte duro en el borde del brillo
  bp.radius = s.bloomRadius;
  bp.localContrast = s.bloomLocalContrast;
  return bp;
}

}  // namespace mcrt
