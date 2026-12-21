#include "ui/Settings.h"

#include <json.hpp>  // nlohmann/json (incluido con tinygltf)

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace mcrt {

using nlohmann::json;

namespace {
uint64_t fnv(uint64_t h, const void* data, size_t n) {
  auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
  return h;
}
template <typename T>
uint64_t mix(uint64_t h, const T& v) { return fnv(h, &v, sizeof(T)); }

json vec(const glm::vec3& v) { return json::array({v.x, v.y, v.z}); }
void getVec(const json& j, const char* k, glm::vec3& v) {
  if (j.contains(k) && j[k].is_array() && j[k].size() == 3) v = {j[k][0].get<float>(), j[k][1].get<float>(), j[k][2].get<float>()};
}
template <typename T>
void get(const json& j, const char* k, T& v) {
  if (j.contains(k) && !j[k].is_null()) v = j[k].get<T>();
}
float smooth(float a, float b, float x) {
  float t = std::fmin(std::fmax((x - a) / (b - a), 0.0f), 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
}  // namespace

// Sensor full frame (36 x 24 mm): la focal se mide contra los 24 mm de alto, así no depende del
// aspecto de la ventana (fov es vertical)
constexpr float kSensorHeightMm = 24.0f;
float RenderSettings::focalLengthMm() const {
  return 0.5f * kSensorHeightMm / std::tan(glm::radians(std::clamp(fov, 1.0f, 179.0f)) * 0.5f);
}
void RenderSettings::setFocalLengthMm(float mm) {
  fov = glm::degrees(2.0f * std::atan(0.5f * kSensorHeightMm / std::max(mm, 0.1f)));
}
float RenderSettings::lensRadius() const {
  if (!dof) return 0.0f;
  return focalLengthMm() * 0.001f / (2.0f * std::max(fStop, 1e-4f));  // mm -> bloques (m)
}

uint64_t RenderSettings::renderHash() const {
  uint64_t h = 1469598103934665603ull;
  h = mix(h, timeOfDay); h = mix(h, sunAzimuth); h = mix(h, sunColorByTime); h = mix(h, sunColor);
  h = mix(h, sunIntensity); h = mix(h, sunSize); h = mix(h, skyIntensity); h = mix(h, skyZenith);
  h = mix(h, skyHorizon); h = mix(h, groundColor); h = mix(h, skyEnabled); h = mix(h, fogEnabled);
  h = mix(h, fogDensity); h = mix(h, fogColor); h = mix(h, fogAnisotropy); h = mix(h, fogFalloff); h = mix(h, fogBaseY); h = mix(h, fogSunScale); h = mix(h, fogHaze); h = mix(h, fogPatchiness); h = mix(h, maxBounces); h = mix(h, renderScale);
  h = mix(h, emissivesEnabled); h = mix(h, emissiveScale); h = mix(h, waterReflective); h = mix(h, dlssRR);
  h = mix(h, fov); h = mix(h, dof); h = mix(h, fStop); h = mix(h, blades); h = mix(h, bladeRotation);
  h = mix(h, apertureRatio); h = mix(h, clipStart); h = mix(h, clipEnd); h = mix(h, focusMode);
  h = mix(h, focusPoint); h = mix(h, focusDistance); h = mix(h, samplesPerFrame);
  h = mix(h, useHdri); h = mix(h, hdriRotation); h = mix(h, hdriIntensity); h = mix(h, hdriVisible);
  h = mix(h, hdriKeepSun); h = fnv(h, hdri.data(), hdri.size());
  h = mix(h, sharc); h = mix(h, sharcSceneScale); h = mix(h, sharcAccumFrames); h = mix(h, restir);
  h = mix(h, restirCandidates); h = mix(h, restirSpatial); h = mix(h, restirTemporal);
  h = mix(h, waterColor); h = mix(h, waterClarity); h = mix(h, waterTurbidity); h = mix(h, waveStrength);
  h = mix(h, waveScale); h = mix(h, ocean); h = mix(h, oceanY); h = mix(h, waterStyle); h = mix(h, waterFoam);
  h = mix(h, waterSparkles); h = mix(h, waterCaustics); h = mix(h, waterWhitecaps); h = mix(h, waterShore);
  h = mix(h, waterFalls); h = mix(h, waterPixelArt); h = mix(h, pixelLighting); h = mix(h, edgeHighlight); h = mix(h, edgeWidth);
  h = mix(h, clouds); h = mix(h, cloudHeight); h = mix(h, cloudThickness); h = mix(h, cloudCellSize);
  h = mix(h, cloudCoverage); h = mix(h, cloudRoundness); h = mix(h, cloudShadows);
  h = mix(h, curvedWorld); h = mix(h, planetRadius);
  h = mix(h, pbrNormalStrength); h = mix(h, pbrSpecular); h = mix(h, pbrEmission); h = mix(h, pbrAo);
  return h;
}

static json settingsToJson(const RenderSettings& s) {
  json j;
  j["version"] = 1;
  j["sun"] = {{"timeOfDay", s.timeOfDay}, {"azimuth", s.sunAzimuth}, {"colorByTime", s.sunColorByTime},
              {"color", vec(s.sunColor)}, {"intensity", s.sunIntensity}, {"size", s.sunSize}};
  j["sky"] = {{"enabled", s.skyEnabled}, {"intensity", s.skyIntensity}, {"zenith", vec(s.skyZenith)},
              {"horizon", vec(s.skyHorizon)}, {"ground", vec(s.groundColor)}};
  j["hdri"] = {{"enabled", s.useHdri}, {"file", s.hdri}, {"rotation", s.hdriRotation},
               {"intensity", s.hdriIntensity}, {"visible", s.hdriVisible}, {"keepSun", s.hdriKeepSun}};
  j["fog"] = {{"enabled", s.fogEnabled}, {"density", s.fogDensity}, {"color", vec(s.fogColor)},
              {"anisotropy", s.fogAnisotropy}, {"falloff", s.fogFalloff}, {"baseY", s.fogBaseY},
              {"rays", s.fogSunScale}, {"haze", s.fogHaze}, {"patchiness", s.fogPatchiness}};
  j["clouds"] = {{"enabled", s.clouds}, {"height", s.cloudHeight}, {"thickness", s.cloudThickness},
                 {"cellSize", s.cloudCellSize}, {"coverage", s.cloudCoverage}, {"roundness", s.cloudRoundness},
                 {"shadows", s.cloudShadows}};
  j["planet"] = {{"enabled", s.curvedWorld}, {"radius", s.planetRadius}};
  j["texturePack"] = {{"file", s.texturePack}, {"maxRes", s.packMaxRes}, {"normalStrength", s.pbrNormalStrength},
                      {"specular", s.pbrSpecular}, {"emission", s.pbrEmission}, {"ao", s.pbrAo}};
  j["integrator"] = {{"maxBounces", s.maxBounces}, {"samplesPerFrame", s.samplesPerFrame}, {"maxSamples", s.maxSamples},
                     {"renderScale", s.renderScale}, {"emissives", s.emissivesEnabled}, {"emissiveScale", s.emissiveScale},
                     {"reflectiveWater", s.waterReflective}, {"pixelLighting", s.pixelLighting},
                     {"edgeHighlight", s.edgeHighlight}, {"edgeWidth", s.edgeWidth}};
  j["water"] = {{"color", vec(s.waterColor)}, {"clarity", s.waterClarity}, {"turbidity", s.waterTurbidity},
                {"waveStrength", s.waveStrength}, {"waveScale", s.waveScale}, {"ocean", s.ocean}, {"oceanY", s.oceanY},
                {"style", s.waterStyle}, {"foam", s.waterFoam}, {"sparkles", s.waterSparkles}, {"caustics", s.waterCaustics},
                {"whitecaps", s.waterWhitecaps}, {"shore", s.waterShore}, {"falls", s.waterFalls},
                {"pixelArt", s.waterPixelArt}};
  j["advanced"] = {{"sharc", s.sharc}, {"sharcSceneScale", s.sharcSceneScale}, {"sharcAccumFrames", s.sharcAccumFrames},
                   {"restir", s.restir}, {"restirCandidates", s.restirCandidates}, {"restirSpatial", s.restirSpatial},
                   {"restirTemporal", s.restirTemporal}};
  j["denoise"] = {{"dlssRR", s.dlssRR}, {"dlssPreset", s.dlssPreset}, {"optix", s.optixDenoiser}, {"optixEveryNFrames", s.optixEveryNFrames}};
  j["camera"] = {{"fov", s.fov}, {"dof", s.dof}, {"fStop", s.fStop}, {"blades", s.blades},
                 {"bladeRotation", s.bladeRotation}, {"ratio", s.apertureRatio}, {"clipStart", s.clipStart},
                 {"clipEnd", s.clipEnd}, {"focusMode", s.focusMode == 1 ? "point" : "distance"},
                 {"focusPoint", {s.focusPoint.x, s.focusPoint.y, s.focusPoint.z}},
                 {"focusDistance", s.focusDistance}, {"moveSpeed", s.moveSpeed}, {"dofRecompose", s.dofRecompose}};
  j["post"] = {{"exposure", s.exposure}, {"contrast", s.contrast}, {"saturation", s.saturation},
               {"vibrance", s.vibrance}, {"gamma", s.gamma}, {"tonemapper", int(s.tonemapper)},
               {"hdrPeak", s.hdrPeak}, {"hdrShoulder", s.hdrShoulder}, {"hdrContrast", s.hdrContrast},
               {"warmth", s.warmth}, {"bloom", s.bloom}, {"bloomIntensity", s.bloomIntensity}, {"bloomThreshold", s.bloomThreshold},
               {"bloomRadius", s.bloomRadius}, {"bloomLocalContrast", s.bloomLocalContrast}};
  j["export"] = {{"width", s.exportWidth}, {"height", s.exportHeight}, {"samples", s.exportSamples},
                 {"metadata", s.exportMetadata}, {"passes", s.exportPasses}, {"shotName", s.exportShotName},
                 {"dither", int(s.exportDither)}};
  return j;
}

static bool settingsFromJson(RenderSettings& s, const json& j, std::string& error) {
  if (!j.is_object()) {
    error = "Se esperaba un objeto JSON";
    return false;
  }
  try {
    if (j.contains("sun")) {
      auto& o = j["sun"];
      get(o, "timeOfDay", s.timeOfDay); get(o, "azimuth", s.sunAzimuth); get(o, "colorByTime", s.sunColorByTime);
      getVec(o, "color", s.sunColor); get(o, "intensity", s.sunIntensity); get(o, "size", s.sunSize);
    }
    if (j.contains("sky")) {
      auto& o = j["sky"];
      get(o, "enabled", s.skyEnabled); get(o, "intensity", s.skyIntensity); getVec(o, "zenith", s.skyZenith);
      getVec(o, "horizon", s.skyHorizon); getVec(o, "ground", s.groundColor);
    }
    if (j.contains("hdri")) {
      auto& o = j["hdri"];
      get(o, "enabled", s.useHdri); get(o, "file", s.hdri); get(o, "rotation", s.hdriRotation);
      get(o, "intensity", s.hdriIntensity); get(o, "visible", s.hdriVisible); get(o, "keepSun", s.hdriKeepSun);
    }
    if (j.contains("fog")) {
      auto& o = j["fog"];
      get(o, "enabled", s.fogEnabled); get(o, "density", s.fogDensity); getVec(o, "color", s.fogColor);
      get(o, "anisotropy", s.fogAnisotropy); get(o, "falloff", s.fogFalloff); get(o, "baseY", s.fogBaseY);
      get(o, "rays", s.fogSunScale); get(o, "haze", s.fogHaze); get(o, "patchiness", s.fogPatchiness);
    }
    if (j.contains("clouds")) {
      auto& o = j["clouds"];
      get(o, "enabled", s.clouds); get(o, "height", s.cloudHeight); get(o, "thickness", s.cloudThickness);
      get(o, "cellSize", s.cloudCellSize); get(o, "coverage", s.cloudCoverage); get(o, "roundness", s.cloudRoundness);
      get(o, "shadows", s.cloudShadows);
    }
    if (j.contains("planet")) {
      auto& o = j["planet"];
      get(o, "enabled", s.curvedWorld); get(o, "radius", s.planetRadius);
    }
    if (j.contains("texturePack")) {
      auto& o = j["texturePack"];
      get(o, "file", s.texturePack); get(o, "maxRes", s.packMaxRes); get(o, "normalStrength", s.pbrNormalStrength);
      get(o, "specular", s.pbrSpecular); get(o, "emission", s.pbrEmission); get(o, "ao", s.pbrAo);
    }
    if (j.contains("integrator")) {
      auto& o = j["integrator"];
      get(o, "maxBounces", s.maxBounces); get(o, "samplesPerFrame", s.samplesPerFrame); get(o, "maxSamples", s.maxSamples);
      get(o, "renderScale", s.renderScale); get(o, "emissives", s.emissivesEnabled);
      get(o, "emissiveScale", s.emissiveScale); get(o, "reflectiveWater", s.waterReflective);
      get(o, "pixelLighting", s.pixelLighting); get(o, "edgeHighlight", s.edgeHighlight);
      get(o, "edgeWidth", s.edgeWidth);
    }
    if (j.contains("water")) {
      auto& o = j["water"];
      getVec(o, "color", s.waterColor); get(o, "clarity", s.waterClarity); get(o, "turbidity", s.waterTurbidity);
      get(o, "waveStrength", s.waveStrength); get(o, "waveScale", s.waveScale); get(o, "ocean", s.ocean);
      get(o, "oceanY", s.oceanY); get(o, "style", s.waterStyle); get(o, "foam", s.waterFoam);
      get(o, "sparkles", s.waterSparkles); get(o, "caustics", s.waterCaustics);
      get(o, "whitecaps", s.waterWhitecaps); get(o, "shore", s.waterShore); get(o, "falls", s.waterFalls);
      get(o, "pixelArt", s.waterPixelArt);
    }
    if (j.contains("advanced")) {
      auto& o = j["advanced"];
      get(o, "sharc", s.sharc); get(o, "sharcSceneScale", s.sharcSceneScale); get(o, "sharcAccumFrames", s.sharcAccumFrames);
      get(o, "restir", s.restir); get(o, "restirCandidates", s.restirCandidates); get(o, "restirSpatial", s.restirSpatial);
      get(o, "restirTemporal", s.restirTemporal);
    }
    if (j.contains("denoise")) {
      auto& o = j["denoise"];
      get(o, "dlssRR", s.dlssRR); get(o, "dlssPreset", s.dlssPreset); get(o, "optix", s.optixDenoiser); get(o, "optixEveryNFrames", s.optixEveryNFrames);
    }
    if (j.contains("camera")) {
      auto& o = j["camera"];
      get(o, "fov", s.fov); get(o, "focusDistance", s.focusDistance); get(o, "moveSpeed", s.moveSpeed);
      get(o, "dof", s.dof); get(o, "fStop", s.fStop); get(o, "blades", s.blades); get(o, "dofRecompose", s.dofRecompose);
      get(o, "bladeRotation", s.bladeRotation); get(o, "ratio", s.apertureRatio);
      get(o, "clipStart", s.clipStart); get(o, "clipEnd", s.clipEnd); getVec(o, "focusPoint", s.focusPoint);
      if (o.contains("focusMode") && o["focusMode"].is_string()) s.focusMode = o["focusMode"].get<std::string>() == "point" ? 1 : 0;
      // Presets y tomas de antes: "aperture" era el radio de lente en bloques
      if (o.contains("aperture") && o["aperture"].is_number()) {
        const float r = o["aperture"].get<float>();
        s.dof = r > 0.0f;
        if (r > 0.0f) s.fStop = s.focalLengthMm() * 0.001f / (2.0f * r);
      }
    }
    if (j.contains("post")) {
      auto& o = j["post"];
      int tm = int(s.tonemapper);
      get(o, "exposure", s.exposure); get(o, "contrast", s.contrast); get(o, "saturation", s.saturation);
      get(o, "vibrance", s.vibrance); get(o, "gamma", s.gamma); get(o, "tonemapper", tm);
      get(o, "hdrPeak", s.hdrPeak); get(o, "hdrShoulder", s.hdrShoulder); get(o, "hdrContrast", s.hdrContrast);
      get(o, "warmth", s.warmth); get(o, "bloom", s.bloom); get(o, "bloomIntensity", s.bloomIntensity);
      get(o, "bloomThreshold", s.bloomThreshold); get(o, "bloomRadius", s.bloomRadius);
      get(o, "bloomLocalContrast", s.bloomLocalContrast);
      s.tonemapper = Tonemapper(std::clamp(tm, 0, kTonemapperCount - 1));
    }
    if (j.contains("export")) {
      auto& o = j["export"];
      get(o, "width", s.exportWidth); get(o, "height", s.exportHeight); get(o, "samples", s.exportSamples);
      get(o, "metadata", s.exportMetadata); get(o, "passes", s.exportPasses); get(o, "shotName", s.exportShotName);
      int dither = int(s.exportDither); get(o, "dither", dither);
      s.exportDither = ExportDither(std::clamp(dither, 0, kExportDitherCount - 1));
    }
  } catch (const std::exception& e) {
    error = std::string("Tipos inválidos: ") + e.what();
    return false;
  }
  clampSettings(s);
  return true;
}

void applyWaterStyle(RenderSettings& s, int style) {
  RenderSettings d;  // por defecto = cozy
  s.waterStyle = style;
  if (style == 0) {  // realista: agua más oscura y profunda, olas finas, sin espuma
    s.waterColor = {0.04f, 0.40f, 0.66f};
    s.waterClarity = 3.0f;
    s.waterTurbidity = 0.6f;
    s.waveStrength = 0.5f;
    s.waveScale = 3.0f;
    s.waterFoam = 0.0f;
    s.waterSparkles = 0.0f;
    s.waterCaustics = 1.0f;
    s.waterWhitecaps = 0.0f;
    s.waterShore = 0.0f;
    s.waterFalls = 0.0f;
  } else {
    s.waterColor = d.waterColor;
    s.waterClarity = d.waterClarity;
    s.waterTurbidity = d.waterTurbidity;
    s.waveStrength = d.waveStrength;
    s.waveScale = d.waveScale;
    s.waterFoam = d.waterFoam;
    s.waterSparkles = d.waterSparkles;
    s.waterCaustics = d.waterCaustics;
    s.waterWhitecaps = d.waterWhitecaps;
    s.waterShore = d.waterShore;
    s.waterFalls = d.waterFalls;
  }
}

bool fitOceanToScene(RenderSettings& s, float minY, float maxY) {
  if (!s.ocean || (s.oceanY >= minY && s.oceanY <= maxY)) return false;
  s.oceanY = (62.9f >= minY && 62.9f <= maxY) ? 62.9f : minY + 1.9f;
  return true;
}

bool fitFogToScene(RenderSettings& s, float minY, float maxY) {
  if (s.fogBaseY >= minY && s.fogBaseY <= maxY) return false;
  s.fogBaseY = (62.9f >= minY && 62.9f <= maxY) ? 62.9f : minY + 1.9f;
  return true;
}

bool fitCloudsToScene(RenderSettings& s, float minY, float maxY) {
  (void)minY;
  const float gap = s.cloudHeight - maxY;
  if (gap >= 8.0f && gap <= 120.0f) return false;
  // Cortan la escena, o quedan tan altas sobre una escena baja que solo se verían en el horizonte
  s.cloudHeight = std::ceil(maxY) + 50.0f;
  return true;
}

void clampSettings(RenderSettings& s) {
  auto c3 = [](glm::vec3& v, float hi) { v = glm::clamp(v, glm::vec3(0.0f), glm::vec3(hi)); };
  s.timeOfDay = std::clamp(s.timeOfDay, 0.0f, 24.0f);
  s.sunAzimuth = std::fmod(std::fmod(s.sunAzimuth, 360.0f) + 360.0f, 360.0f);
  s.sunIntensity = std::clamp(s.sunIntensity, 0.0f, 100.0f);
  s.sunSize = std::clamp(s.sunSize, 0.05f, 10.0f);
  s.skyIntensity = std::clamp(s.skyIntensity, 0.0f, 20.0f);
  c3(s.sunColor, 10.0f); c3(s.skyZenith, 10.0f); c3(s.skyHorizon, 10.0f); c3(s.groundColor, 10.0f); c3(s.fogColor, 10.0f);
  s.hdriRotation = std::clamp(s.hdriRotation, -360.0f, 360.0f);
  s.hdriIntensity = std::clamp(s.hdriIntensity, 0.0f, 100.0f);
  s.fogDensity = std::clamp(s.fogDensity, 0.0f, 1.0f);
  s.fogAnisotropy = std::clamp(s.fogAnisotropy, 0.0f, 0.95f);
  s.fogFalloff = std::clamp(s.fogFalloff, 0.0f, 512.0f);
  s.fogBaseY = std::clamp(s.fogBaseY, -2048.0f, 4096.0f);
  s.fogSunScale = std::clamp(s.fogSunScale, 0.0f, 50.0f);
  s.fogHaze = std::clamp(s.fogHaze, 0.0f, 1.0f);
  s.fogPatchiness = std::clamp(s.fogPatchiness, 0.0f, 1.0f);
  s.cloudHeight = std::clamp(s.cloudHeight, -2048.0f, 4096.0f);
  s.cloudThickness = std::clamp(s.cloudThickness, 0.5f, 64.0f);
  s.cloudCellSize = std::clamp(s.cloudCellSize, 1.0f, 128.0f);
  s.cloudCoverage = std::clamp(s.cloudCoverage, 0.0f, 1.0f);
  s.cloudRoundness = std::clamp(s.cloudRoundness, 0.0f, 1.0f);
  s.cloudShadows = std::clamp(s.cloudShadows, 0.0f, 1.0f);
  s.planetRadius = std::clamp(s.planetRadius, 16.0f, 100000.0f);
  s.packMaxRes = std::clamp(s.packMaxRes, 16, 256);
  s.pbrNormalStrength = std::clamp(s.pbrNormalStrength, 0.0f, 4.0f);
  s.pbrEmission = std::clamp(s.pbrEmission, 0.0f, 20.0f);
  s.pbrAo = std::clamp(s.pbrAo, 0.0f, 1.0f);
  s.maxBounces = std::clamp(s.maxBounces, 1, 8);
  s.samplesPerFrame = std::clamp(s.samplesPerFrame, 1, 64);
  s.maxSamples = std::clamp(s.maxSamples, 0, 1 << 20);
  s.renderScale = std::clamp(s.renderScale, 0.25f, 2.0f);
  s.emissiveScale = std::clamp(s.emissiveScale, 0.0f, 100.0f);
  s.waterColor = glm::clamp(s.waterColor, glm::vec3(0.01f), glm::vec3(1.0f));
  s.waterClarity = std::clamp(s.waterClarity, 0.25f, 1000.0f);
  s.waterTurbidity = std::clamp(s.waterTurbidity, 0.0f, 4.0f);
  s.waveStrength = std::clamp(s.waveStrength, 0.0f, 2.0f);
  s.waveScale = std::clamp(s.waveScale, 0.25f, 256.0f);
  s.oceanY = std::clamp(s.oceanY, -4096.0f, 4096.0f);
  s.waterStyle = std::clamp(s.waterStyle, 0, 1);
  s.waterFoam = std::clamp(s.waterFoam, 0.0f, 1.0f);
  s.waterSparkles = std::clamp(s.waterSparkles, 0.0f, 1.0f);
  s.waterCaustics = std::clamp(s.waterCaustics, 0.0f, 3.0f);
  s.waterWhitecaps = std::clamp(s.waterWhitecaps, 0.0f, 1.0f);
  s.waterShore = std::clamp(s.waterShore, 0.0f, 1.0f);
  s.waterFalls = std::clamp(s.waterFalls, 0.0f, 1.0f);
  s.edgeHighlight = std::clamp(s.edgeHighlight, 0.0f, 2.0f);
  s.edgeWidth = std::clamp(s.edgeWidth, 1, 8);
  s.optixEveryNFrames = std::clamp(s.optixEveryNFrames, 1, 1024);
  s.sharcSceneScale = std::clamp(s.sharcSceneScale, 5.0f, 500.0f);
  s.sharcAccumFrames = std::clamp(s.sharcAccumFrames, 1, 1024);
  s.restirCandidates = std::clamp(s.restirCandidates, 1, 64);
  s.restirSpatial = std::clamp(s.restirSpatial, 0, 16);
  if (s.dlssPreset != 0 && (s.dlssPreset < 4 || s.dlssPreset > 6)) s.dlssPreset = 6;
  s.fov = std::clamp(s.fov, 5.0f, 150.0f);
  s.fStop = std::clamp(s.fStop, 0.005f, 64.0f);
  s.blades = s.blades < 3 ? 0 : std::min(s.blades, 16);
  s.bladeRotation = std::clamp(s.bladeRotation, -360.0f, 360.0f);
  s.apertureRatio = std::clamp(s.apertureRatio, 0.1f, 10.0f);
  s.clipStart = std::clamp(s.clipStart, 0.0f, 1000.0f);
  s.clipEnd = std::clamp(s.clipEnd, s.clipStart + 0.01f, 100000.0f);
  s.focusMode = s.focusMode == 1 ? 1 : 0;
  s.focusDistance = std::clamp(s.focusDistance, 0.05f, 5000.0f);
  s.moveSpeed = std::clamp(s.moveSpeed, 0.01f, 100.0f);
  s.exposure = std::clamp(s.exposure, -20.0f, 20.0f);
  s.contrast = std::clamp(s.contrast, 0.0f, 4.0f);
  s.saturation = std::clamp(s.saturation, 0.0f, 4.0f);
  s.vibrance = std::clamp(s.vibrance, -1.0f, 4.0f);
  s.gamma = std::clamp(s.gamma, 0.5f, 5.0f);
  s.hdrPeak = std::clamp(s.hdrPeak, 1.01f, 1000.0f);
  s.hdrShoulder = std::clamp(s.hdrShoulder, 0.5f, 2.0f);
  s.hdrContrast = std::clamp(s.hdrContrast, 0.5f, 4.0f);
  s.warmth = std::clamp(s.warmth, 0.0f, 2.0f);
  s.bloomIntensity = std::clamp(s.bloomIntensity, 0.0f, 10.0f);
  s.bloomThreshold = std::clamp(s.bloomThreshold, 0.0f, 100.0f);
  s.bloomRadius = std::clamp(s.bloomRadius, 0.0f, 1.0f);
  s.bloomLocalContrast = std::clamp(s.bloomLocalContrast, 0.0f, 8.0f);
  s.exportWidth = std::clamp(s.exportWidth, 0, 3840);
  s.exportHeight = std::clamp(s.exportHeight, 0, 2160);
  s.exportSamples = std::clamp(s.exportSamples, 1, 1 << 20);
}

std::string settingsToJsonText(const RenderSettings& s, int indent) { return settingsToJson(s).dump(indent); }

bool applySettingsJsonText(RenderSettings& s, const std::string& text, std::string& error) {
  json j = json::parse(text, nullptr, false);
  if (j.is_discarded()) {
    error = "JSON inválido";
    return false;
  }
  return settingsFromJson(s, j, error);
}

bool saveSettingsJson(const RenderSettings& s, const std::string& path, std::string& error) {
  std::ofstream f(std::filesystem::path(std::u8string(path.begin(), path.end())));
  if (!f) {
    error = "No se puede escribir " + path;
    return false;
  }
  f << settingsToJson(s).dump(2);
  return true;
}

bool loadSettingsJson(RenderSettings& s, const std::string& path, std::string& error) {
  std::ifstream f(std::filesystem::path(std::u8string(path.begin(), path.end())));
  if (!f) {
    error = "No se puede abrir " + path;
    return false;
  }
  json j = json::parse(f, nullptr, false);
  if (j.is_discarded()) {
    error = "JSON inválido: " + path;
    return false;
  }
  if (!settingsFromJson(s, j, error)) {
    error = "Preset " + path + ": " + error;
    return false;
  }
  return true;
}

SunSky computeSunSky(const RenderSettings& s) {
  SunSky out;
  const float pi = 3.14159265f;
  float elevDeg = 68.0f * std::sin((s.timeOfDay - 6.0f) / 12.0f * pi);
  float azDeg = s.sunAzimuth + (s.timeOfDay - 12.0f) * 12.0f;
  float el = elevDeg * pi / 180.0f, az = azDeg * pi / 180.0f;
  out.sunDir = glm::normalize(glm::vec3(std::sin(az) * std::cos(el), std::sin(el), -std::cos(az) * std::cos(el)));

  glm::vec3 sunTint(1.0f), horizonTint(1.0f);
  float day = 1.0f, skyDay = 1.0f;
  if (s.sunColorByTime) {
    float h = smooth(0.0f, 25.0f, elevDeg);                       // 0 en el horizonte, 1 a 25°
    sunTint = glm::mix(glm::vec3(1.0f, 0.42f, 0.14f), glm::vec3(1.0f), h);
    horizonTint = glm::mix(glm::vec3(1.0f, 0.62f, 0.42f), glm::vec3(1.0f), smooth(-4.0f, 18.0f, elevDeg));
    day = smooth(-1.5f, 4.0f, elevDeg);                           // el sol se apaga bajo el horizonte
    skyDay = glm::mix(0.015f, 1.0f, smooth(-10.0f, 8.0f, elevDeg));  // noche: cielo casi negro
  } else if (elevDeg < -1.0f) {
    day = 0.0f;
  }
  out.sunIrradiance = s.sunColor * sunTint * (s.sunIntensity * day);
  out.zenith = s.skyZenith * (s.skyIntensity * skyDay);
  out.horizon = s.skyHorizon * horizonTint * (s.skyIntensity * skyDay);
  out.ground = s.groundColor * (s.skyIntensity * skyDay);
  return out;
}

}  // namespace mcrt
