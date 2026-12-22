#include "app/Headless.h"

#include "app/ExportExtras.h"
#include "app/PassExport.h"
#include "app/FrameSetup.h"
#include "convert/Process.h"
#include "renderer/ImageExport.h"
#include "renderer/OptixDenoiser.h"
#include "renderer/PathTracer.h"
#include "scene/Environment.h"
#include "scene/GltfLoader.h"

#include <stb_image_write.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace mcrt {

static McschemoraTool mcschemoraTool(const HeadlessOptions& o) {
  Converter conv;
  conv.configure(executableDir(), o.offline);
  return {conv.mcschemoraPath(), o.offline};
}

static void printLine(const std::string& l) { std::printf("%s\n", l.c_str()); }

// Schematic + --zone: el recorte que se convierte (o el original si la zona lo cubre todo).
static bool zoneInput(const HeadlessOptions& o, std::string& input, std::string& err) {
  input = o.input;
  std::string ext = pathToUtf8(u8path(o.input).extension());
  if (!o.hasZone || ext == ".zip" || ext == ".glb" || ext == ".gltf") return true;
  return schematicZoneFile(mcschemoraTool(o), o.input, o.zone, input, printLine, err);
}

// --map: el mapa 2D del selector de zona como PNG (sin Vulkan).
static int runMapOnly(const HeadlessOptions& o) {
  using clock = std::chrono::steady_clock;
  auto t0 = clock::now();
  const McschemoraTool tool = mcschemoraTool(o);
  MapImage map;
  std::string err;
  std::string ext = pathToUtf8(u8path(o.input).extension());
  bool ok;
  if (ext == ".zip") {
    std::mutex mapMutex;
    std::atomic<bool> cancel{false};
    WorldMapProgress last;
    ok = buildWorldMap(tool, o.input, o.world.dimension, map, mapMutex, [&](const WorldMapProgress& p) { last = p; },
                       cancel, printLine, err);
    std::printf("[map] regiones: %d pintadas, %d fallidas de %d; bloques X[%d,%d] Z[%d,%d]%s%s\n", last.done - last.failed,
                last.failed, last.total, last.bounds.x0, last.bounds.x1, last.bounds.z0, last.bounds.z1,
                last.warning.empty() ? "" : "; aviso: ", last.warning.c_str());
    if (ok && !last.painted.empty()) {  // el PNG solo con lo pintado: las regiones suelen estar casi vacías
      const int px0 = std::max(0, int((last.painted.x0 - map.originX) * map.pxPerBlock));
      const int pz0 = std::max(0, int((last.painted.z0 - map.originZ) * map.pxPerBlock));
      const int px1 = std::min(map.width, int(std::ceil((last.painted.x1 + 1 - map.originX) * map.pxPerBlock)));
      const int pz1 = std::min(map.height, int(std::ceil((last.painted.z1 + 1 - map.originZ) * map.pxPerBlock)));
      if (px1 > px0 && pz1 > pz0) {
        std::vector<uint8_t> crop(size_t(px1 - px0) * size_t(pz1 - pz0) * 4);
        for (int y = pz0; y < pz1; ++y)
          std::memcpy(&crop[size_t(y - pz0) * size_t(px1 - px0) * 4], &map.rgba[(size_t(y) * size_t(map.width) + size_t(px0)) * 4],
                      size_t(px1 - px0) * 4);
        map.rgba = std::move(crop);
        map.originX = last.painted.x0;
        map.originZ = last.painted.z0;
        map.width = px1 - px0;
        map.height = pz1 - pz0;
      }
      std::printf("[map] columnas con bloques X[%d,%d] Z[%d,%d]\n", last.painted.x0, last.painted.x1, last.painted.z0,
                  last.painted.z1);
    }
  } else {
    SchematicMap info;
    ok = buildSchematicMap(tool, o.input, map, info, printLine, err);
    if (ok)
      std::printf("[map] schematic %dx%dx%d, columnas ocupadas X[%d,%d] Z[%d,%d]%s\n", info.width, info.height,
                  info.length, info.occupied.x0, info.occupied.x1, info.occupied.z0, info.occupied.z1,
                  info.lossy ? " (mcschemora necesitó --allow-loss)" : "");
  }
  if (!ok) {
    std::fprintf(stderr, "ERROR: %s\n", err.c_str());
    return 1;
  }
  if (!stbi_write_png(o.mapOnly.c_str(), map.width, map.height, 4, map.rgba.data(), map.width * 4)) {
    std::fprintf(stderr, "ERROR: no se pudo escribir %s\n", o.mapOnly.c_str());
    return 1;
  }
  std::printf("[map] %s: %dx%d px, %.3f px/bloque, origen %d,%d (%.1f s)\n", o.mapOnly.c_str(), map.width, map.height,
              map.pxPerBlock, map.originX, map.originZ, std::chrono::duration<float>(clock::now() - t0).count());
  return 0;
}

// --convert: solo la conversión a GLB (sin Vulkan). Sirve para CI y para comprobar la
// ruta .schem/.zip -> mcschemora en máquinas sin GPU con ray tracing.
static int runConvertOnly(const HeadlessOptions& o) {
  Converter conv;
  conv.configure(executableDir(), o.offline);
  std::string ext = pathToUtf8(u8path(o.input).extension());
  std::vector<std::string> glbs;
  std::string err, input;
  if (!zoneInput(o, input, err)) {
    std::fprintf(stderr, "ERROR: %s\n", err.c_str());
    return 1;
  }
  bool ok = (ext == ".zip") ? conv.worldToGlb(o.input, o.world, glbs, err) : conv.schematicToGlb(input, glbs, err);
  std::printf("%s", conv.log().c_str());
  if (!ok) {
    std::fprintf(stderr, "ERROR: %s\n", err.c_str());
    return 1;
  }
  // Una zona grande produce varias baldosas: salida.glb, o salida_1.glb, salida_2.glb...
  std::vector<std::string> outs;
  for (size_t i = 0; i < glbs.size(); ++i) {
    fs::path out = u8path(o.convertOnly);
    if (glbs.size() > 1) out = out.parent_path() / (pathToUtf8(out.stem()) + "_" + std::to_string(i + 1) + pathToUtf8(out.extension()));
    std::error_code ec;
    fs::copy_file(u8path(glbs[i]), out, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      std::fprintf(stderr, "ERROR: no se pudo copiar a %s: %s\n", pathToUtf8(out).c_str(), ec.message().c_str());
      return 1;
    }
    outs.push_back(pathToUtf8(out));
  }
  SceneData scene;
  if (!loadGlbScenes(outs, scene, err)) {  // valida que los GLB se cargan
    std::fprintf(stderr, "ERROR: %s\n", err.c_str());
    return 1;
  }
  for (auto& out : outs) std::printf("[convert] %s OK\n", out.c_str());
  return 0;
}

int runHeadless(const HeadlessOptions& o) {
  if (!o.mapOnly.empty()) return runMapOnly(o);
  if (!o.convertOnly.empty()) return runConvertOnly(o);
  using clock = std::chrono::steady_clock;
  RenderSettings settings;
  std::string err;
  if (!o.preset.empty() && !loadSettingsJson(settings, o.preset, err)) {
    std::fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  if (o.timeOfDay >= 0.0f) settings.timeOfDay = o.timeOfDay;

  VulkanContext ctx;
  ContextCreateInfo ci;
  ci.validation = o.validation;
  ci.requestExternalMemory = o.optix && OptixDenoiser::compiledIn();
  if (const char* dev = std::getenv("MCRT_DEVICE")) ci.preferredDevice = dev;
  if (!ctx.init(ci, err)) {
    std::fprintf(stderr, "ERROR: %s\n", err.c_str());
    return 1;
  }
  int rc = 1;
  {
    PathTracer tracer;
    OptixDenoiser optix;
    if (!tracer.init(ctx, pathToUtf8(u8path(executableDir()) / "shaders"), err)) {
      std::fprintf(stderr, "ERROR: %s\n", err.c_str());
      ctx.destroy();
      return 1;
    }
    std::printf("[headless] SHaRC: %s\n", tracer.sharcStatus().c_str());
    if (o.optix) {
      optix.init(ctx);
      std::printf("[optix] %s\n", optix.status().c_str());
    }

    // --- Conversión + carga (mismo camino que la app interactiva) ---
    Converter conv;
    conv.configure(executableDir(), o.offline);
    if (!o.texturePack.empty()) settings.texturePack = o.texturePack == "vanilla" ? std::string() : o.texturePack;
    if (o.packMaxRes > 0) settings.packMaxRes = std::clamp(o.packMaxRes, 16, 256);
    conv.setTexturePack(settings.texturePack, settings.packMaxRes);
    std::string ext = pathToUtf8(u8path(o.input).extension());
    auto t0 = clock::now();
    if (ext == ".glb" || ext == ".gltf") conv.startGlb(o.input);
    else if (ext == ".zip") conv.startWorld(o.input, o.world);
    else {
      std::string input;
      if (!zoneInput(o, input, err)) {
        std::fprintf(stderr, "ERROR: %s\n", err.c_str());
        tracer.destroy();
        ctx.destroy();
        return 1;
      }
      conv.startSchematic(input);
    }
    SceneData scene;
    std::string msg;
    Converter::Result res;
    while ((res = conv.poll(scene, msg)) == Converter::Result::None)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::printf("%s", conv.log().c_str());
    if (res == Converter::Result::Failed) {
      std::fprintf(stderr, "ERROR: %s\n", msg.c_str());
      tracer.destroy();
      ctx.destroy();
      return 1;
    }
    std::printf("[headless] %s (conversión+carga %.2f s)\n", msg.c_str(),
                std::chrono::duration<float>(clock::now() - t0).count());
    if (!tracer.setScene(scene, err)) {
      std::fprintf(stderr, "ERROR: %s\n", err.c_str());
      tracer.destroy();
      ctx.destroy();
      return 1;
    }
    if (!o.hdri.empty()) {
      settings.useHdri = true;
      settings.hdri = o.hdri;
    }
    if (settings.useHdri) {
      EnvironmentData env;
      std::string path = resolveEnvironmentPath(executableDir(), settings.hdri);
      if (!loadEnvironmentHdr(path, env, err)) {
        std::fprintf(stderr, "ERROR: %s\n", err.c_str());
        tracer.destroy();
        ctx.destroy();
        return 1;
      }
      tracer.setEnvironment(&env);
    }

    Camera cam;
    if (o.yaw > -999.0f) cam.yaw = o.yaw;        // antes de frame(): el pivote se desplaza según el yaw
    if (o.pitch > -999.0f) cam.pitch = o.pitch;
    std::printf("[headless] límites de la escena: (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)\n", scene.boundsMin.x,
                scene.boundsMin.y, scene.boundsMin.z, scene.boundsMax.x, scene.boundsMax.y, scene.boundsMax.z);
    if (fitCloudsToScene(settings, scene.boundsMin.y, scene.boundsMax.y))
      std::printf("[headless] nubes: base subida a Y %.1f (por encima de la escena)\n", settings.cloudHeight);
    if (fitFogToScene(settings, scene.boundsMin.y, scene.boundsMax.y))
      std::printf("[headless] niebla: altura base ajustada a Y %.1f\n", settings.fogBaseY);
    if (fitOceanToScene(settings, scene.boundsMin.y, scene.boundsMax.y))
      std::printf("[headless] océano ajustado a Y %.1f (fuera de la escena)\n", settings.oceanY);
    cam.frame(scene.boundsMin, scene.boundsMax, cameraFloorY(settings));  // tras ajustar el océano
    if (o.hasTarget) cam.target = glm::vec3(o.target[0], o.target[1], o.target[2]);
    cam.distance *= o.zoom;
    if (settings.focusMode == 1) {  // enfoque fijo en un punto (preset): su distancia desde esta cámara
      const float d = focusPointDepth(settings, cam, settings.curvedWorld, false);
      if (d > 0.01f) settings.focusDistance = d;
      else std::printf("[headless] el punto de enfoque queda detrás de la cámara: enfoque a %.2f bloques\n", settings.focusDistance);
    } else {
      settings.focusDistance = cam.distance;
    }

    RenderTarget target;
    VkExtent2D size{uint32_t(o.width), uint32_t(o.height)};
    tracer.createTarget(target, size, size);
    if (o.passes && !tracer.enablePasses(target, true, err)) std::fprintf(stderr, "[pases] %s\n", err.c_str());
    const float passLensRadius = settings.lensRadius();
    // PARA CLAUDE (2026-12-21, Bryan): con pases + DOF, dos fases como en App: fisico con lente
    // para el PNG (calidad preview) y estenopeico para los pases nitidos.
    const bool twoPhase = o.passes && target.passes.buffer && passLensRadius > 0.0f && settings.dofRecompose;
    if (settings.curvedWorld) {
      std::printf("[headless] mundo esférico: preparando sus pipelines...\n");
      tracer.waitCurvePipelines();
    }
    FrameInputs fi;
    fi.settings = &settings;
    fi.camera = cam;
    fi.aspect = float(o.width) / float(o.height);
    fi.accumulate = true;
    fi.envLoaded = tracer.hasEnvironment();
    fi.envDist = tracer.environmentDistSize();
    fi.sceneMin = scene.boundsMin;
    fi.sceneMax = scene.boundsMax;

    auto tr = clock::now();
    float gpuMs = 0.0f;
    uint32_t done = 0, batches = 0;
    const uint32_t total = uint32_t(std::max(1, o.samples));
    auto traceAll = [&]() {
      done = 0;
      while (done < total) {
      uint32_t batch = std::min<uint32_t>(total - done, uint32_t(std::max(1, settings.samplesPerFrame)));
      fi.samplesPerFrame = int(batch);
      gpu::FrameUniforms fu = makeFrameUniforms(fi);
      fu.prevViewProj = fu.viewProj;
      VkCommandBuffer cmd = ctx.beginOneTime();
      tracer.recordTimestamp(cmd, 0);
      tracer.recordTrace(cmd, target, fu);
      tracer.recordTimestamp(cmd, 1);
      ctx.endOneTime(cmd);
      gpuMs += tracer.lastTraceMs();
      done += batch;
      ++batches;
        if (batches % 16 == 0 || done == total)
          std::printf("[headless] %u/%u muestras (%.1f ms GPU por lote)\n", done, total, gpuMs / batches);
      }
    };
    PostSource src = PostSource::Accumulated;
    auto optixPost = [&]() {
      src = PostSource::Accumulated;
      if (o.optix && optix.available() && optix.ensureSize(target.renderSize)) {
      VkCommandBuffer cmd = ctx.beginOneTime();
      tracer.recordOptixPack(cmd, target, cam.view(), optix.colorBuffer(), optix.albedoBuffer(), optix.normalBuffer());
      ctx.endOneTime(cmd);
      if (optix.denoise()) {
        cmd = ctx.beginOneTime();
        tracer.recordCopyOptixOutput(cmd, target, optix.outputBuffer());
        ctx.endOneTime(cmd);
        src = PostSource::Optix;
      }
    }
    if (settings.curvedWorld)
      std::printf("[headless] mundo esférico (radio %.0f): %s\n", settings.planetRadius, tracer.curveStatus().c_str());
      VkCommandBuffer cmd = ctx.beginOneTime();
      tracer.recordPost(cmd, target, makePostParams(settings, src), src, makeBloomParams(settings));
      ctx.endOneTime(cmd);
    };
    traceAll();
    optixPost();
    float secs = std::chrono::duration<float>(clock::now() - tr).count();
    std::string zoneKey;  // como las tomas: "world ..." o "zone ..." (vacío = archivo entero)
    if (ext == ".zip")
      zoneKey = "world " + o.world.dimension + " " + std::to_string(o.world.x0) + " " + std::to_string(o.world.z0) + " " +
                std::to_string(o.world.x1) + " " + std::to_string(o.world.z1) + " " + std::to_string(o.world.minY) + " " +
                std::to_string(o.world.maxY);
    else if (o.hasZone)
      zoneKey = "zone " + std::to_string(o.zone.x0) + " " + std::to_string(o.zone.z0) + " " + std::to_string(o.zone.x1) +
                " " + std::to_string(o.zone.z1);
    const std::string meta = settings.exportMetadata
                                 ? exportMetadataText(settings, cam, pathToUtf8(fs::absolute(u8path(o.input))), zoneKey, "")
                                 : std::string();
    std::string jpgPath, jpgErr;
    PassCheck pc;
    bool psdOk = false;
    std::string perr;
    const std::string psd = passesPsdPath(o.output), exr = passesExrPath(o.output);
    std::vector<float> finalLinear;
    bool savedPng = false;
    if (twoPhase) {
      finalLinear = captureCompositeLinear(ctx, target, makePostParams(settings, src));
      savedPng = saveImagePngAndJpg(ctx, target.ldr, o.output, err, meta, jpgPath, jpgErr, true, {},
                                    DitherMode(int(settings.exportDither)));
      std::printf("[headless] PNG con DOF fisico guardado; fase 2/2: pases nitidos\n");
      settings.dof = false;
      target.accumulated = 0;
      traceAll();
      optixPost();
      secs = std::chrono::duration<float>(clock::now() - tr).count();
    }
    // PARA CLAUDE (2026-12-21, crash de Bryan): PNG antes que los pases, como en App.
    if (!twoPhase)
      savedPng = saveImagePngAndJpg(ctx, target.ldr, o.output, err, meta, jpgPath, jpgErr, true, {},
                                    DitherMode(int(settings.exportDither)));
    if (o.passes)
      psdOk = exportPassesPsd(ctx, tracer, target, makePostParams(settings, src),
                              PassCamera{settings.focusDistance, settings.fov, passLensRadius, settings.apertureRatio, cam.right(),
                                         glm::normalize(glm::cross(cam.right(), cam.forward())), cam.forward()},
                              psd, exr, pc, perr, twoPhase ? &finalLinear : nullptr);
    if (savedPng) {
      std::printf("[headless] %s%s: %dx%d, %u spp en %.1f s (%.1f ms GPU/muestra a esta resolución)%s\n",
                  o.output.c_str(), jpgPath.empty() ? "" : (" + " + jpgPath).c_str(), o.width, o.height, done, secs,
                  gpuMs / float(done), src == PostSource::Optix ? ", OptiX" : "");
      if (!jpgErr.empty()) std::fprintf(stderr, "AVISO: JPG no exportado: %s\n", jpgErr.c_str());
      rc = 0;
    } else {
      std::fprintf(stderr, "ERROR: %s\n", err.c_str());
    }
    if (o.passes && rc == 0) {
      if (psdOk) {
        std::printf("[pases] %s, %s; suma vs imagen: error máx %.6g (relativo %.3g)%s%s\n", psd.c_str(), exr.c_str(),
                    pc.maxErr, pc.relErr, pc.optix ? "; capas OptiX (+/-)" : "", pc.bloom ? "; capa Bloom" : "");
        std::printf("[look] reconstrucción vs PNG (niveles 0..255): post en CPU máx %.2f media %.3f; LUT .cube máx %.2f "
                    "media %.3f\n",
                    pc.lookExactMax, pc.lookExactMean, pc.lookLutMax, pc.lookLutMean);
      } else
        std::fprintf(stderr, "[pases] PSD no exportado: %s\n", perr.c_str()), rc = 1;
    }
    tracer.destroyTarget(target);
    optix.destroy();
    tracer.destroy();
  }
  ctx.destroy();
  return rc;
}

}  // namespace mcrt
