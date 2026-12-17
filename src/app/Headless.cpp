#include "app/Headless.h"

#include "app/FrameSetup.h"
#include "convert/Process.h"
#include "renderer/ImageExport.h"
#include "renderer/OptixDenoiser.h"
#include "renderer/PathTracer.h"
#include "scene/Environment.h"
#include "scene/GltfLoader.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace mcrt {

// --convert: solo la conversión a GLB (sin Vulkan). Sirve para CI y para comprobar la
// ruta .schem/.zip -> mcschemora en máquinas sin GPU con ray tracing.
static int runConvertOnly(const HeadlessOptions& o) {
  Converter conv;
  conv.configure(executableDir(), o.offline);
  std::string ext = pathToUtf8(u8path(o.input).extension());
  std::vector<std::string> glbs;
  std::string err;
  bool ok = (ext == ".zip") ? conv.worldToGlb(o.input, o.world, glbs, err) : conv.schematicToGlb(o.input, glbs, err);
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
    std::string ext = pathToUtf8(u8path(o.input).extension());
    auto t0 = clock::now();
    if (ext == ".glb" || ext == ".gltf") conv.startGlb(o.input);
    else if (ext == ".zip") conv.startWorld(o.input, o.world);
    else conv.startSchematic(o.input);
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
    cam.frame(scene.boundsMin, scene.boundsMax);
    if (o.yaw > -999.0f) cam.yaw = o.yaw;
    if (o.pitch > -999.0f) cam.pitch = o.pitch;
    cam.distance *= o.zoom;
    settings.focusDistance = cam.distance;

    RenderTarget target;
    VkExtent2D size{uint32_t(o.width), uint32_t(o.height)};
    tracer.createTarget(target, size, size);
    FrameInputs fi;
    fi.settings = &settings;
    fi.camera = cam;
    fi.aspect = float(o.width) / float(o.height);
    fi.accumulate = true;
    fi.envLoaded = tracer.hasEnvironment();
    fi.envDist = tracer.environmentDistSize();

    auto tr = clock::now();
    float gpuMs = 0.0f;
    uint32_t done = 0, batches = 0;
    const uint32_t total = uint32_t(std::max(1, o.samples));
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
    float secs = std::chrono::duration<float>(clock::now() - tr).count();

    PostSource src = PostSource::Accumulated;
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
    VkCommandBuffer cmd = ctx.beginOneTime();
    tracer.recordPost(cmd, target, makePostParams(settings, src), src);
    ctx.endOneTime(cmd);
    if (saveImagePng(ctx, target.ldr, o.output, err)) {
      std::printf("[headless] %s: %dx%d, %u spp en %.1f s (%.1f ms GPU/muestra a esta resolución)%s\n", o.output.c_str(),
                  o.width, o.height, done, secs, gpuMs / float(done),
                  src == PostSource::Optix ? ", OptiX" : "");
      rc = 0;
    } else {
      std::fprintf(stderr, "ERROR: %s\n", err.c_str());
    }
    tracer.destroyTarget(target);
    optix.destroy();
    tracer.destroy();
  }
  ctx.destroy();
  return rc;
}

}  // namespace mcrt
