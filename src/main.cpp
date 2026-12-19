// mcrt: renderer de Minecraft con path tracing (Vulkan ray query -> RT cores).
#include "app/App.h"
#include "app/Headless.h"
#include "app/LookBake.h"
#include "mcp/McpServer.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

static void usage() {
  std::printf(
      "Uso:\n"
      "  mcrt [archivo.schem|.litematic|.nbt|.glb|.zip] [--preset p.json] [--validation] [--no-vsync] [--no-fast]\n"
      "       [--pack texture_pack.zip|carpeta|vanilla] [--pack-res 128]   texture pack (LabPBR si trae _n/_s)\n"
      "  mcrt --headless --input archivo.schem --out render.png [--width 1920 --height 1080 --spp 512]\n"
      "       [--preset p.json] [--yaw 45 --pitch 30 --zoom 1.0 --target x y z] [--time 17.5] [--hdri venice_sunset_1k.hdr] [--optix] [--offline] [--passes]\n"
      "  mcrt --bake-look editado.exr [--look x_pases_look.cube] [--out final.png]   look de mcrt sobre un EXR (Krita)\n"
      "       [--world-center X Z --world-radius R --world-y MIN MAX] [--zone X0 Z0 X1 Z1]\n"
      "  mcrt --mcp-stdio [--mcp-port 47800]   puente MCP stdio para agentes de IA (abre mcrt si hace falta)\n"
      "  Ventana: [--mcp-port N] [--no-mcp]    servidor MCP en http://127.0.0.1:47800/mcp\n"
      "  mcrt --convert salida.glb --input archivo.schem|mundo.zip [--world-...] [--zone ...] [--offline]   (sin GPU)\n"
      "  mcrt --map mapa.png --input archivo.schem|mundo.zip [--world-dim overworld|nether|end] [--offline]\n"
      "       mapa 2D desde arriba del selector de zona (sin GPU). --zone: rectángulo de bloques; en un\n"
      "       schematic, coordenadas locales (0..ancho-1, 0..largo-1) y recorta antes de convertir\n"
      "Variables: MCRT_DEVICE=<parte del nombre de GPU>\n");
}

int main(int argc, char** argv) {
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
#endif
  bool headless = false, mcpStdio = false;
  std::string bakeIn, bakeCube;  // --bake-look / --look
  mcrt::AppOptions app;
  mcrt::HeadlessOptions hl;
  int worldCx = 0, worldCz = 0, worldRadius = 48;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
    if (a == "--help" || a == "-h") { usage(); return 0; }
    else if (a == "--headless") headless = true;
    else if (a == "--input") hl.input = app.inputFile = next();
    else if (a == "--out") hl.output = next();
    else if (a == "--width") hl.width = app.width = std::atoi(next().c_str());
    else if (a == "--height") hl.height = app.height = std::atoi(next().c_str());
    else if (a == "--spp") hl.samples = std::atoi(next().c_str());
    else if (a == "--preset") hl.preset = app.presetFile = next();
    else if (a == "--yaw") hl.yaw = float(std::atof(next().c_str()));
    else if (a == "--pitch") hl.pitch = float(std::atof(next().c_str()));
    else if (a == "--zoom") hl.zoom = float(std::atof(next().c_str()));
    else if (a == "--target") {
      hl.hasTarget = true;
      for (float& v : hl.target) v = float(std::atof(next().c_str()));
    }
    else if (a == "--time") hl.timeOfDay = float(std::atof(next().c_str()));
    else if (a == "--optix") hl.optix = true;
    else if (a == "--passes") hl.passes = true;
    else if (a == "--offline") hl.offline = true;
    else if (a == "--hdri") hl.hdri = next();
    else if (a == "--pack") { hl.texturePack = app.texturePack = next(); app.hasTexturePack = true; }
    else if (a == "--pack-res") hl.packMaxRes = app.packMaxRes = std::atoi(next().c_str());
    else if (a == "--convert") { hl.convertOnly = next(); headless = true; }
    else if (a == "--validation") hl.validation = app.validation = true;
    else if (a == "--no-vsync") app.vsync = false;
    else if (a == "--fast") app.fastMode = true;      // modo rápido (vista previa fluida, por defecto)
    else if (a == "--no-fast") app.fastMode = false;  // arrancar con la calidad completa
    else if (a == "--mcp-stdio") mcpStdio = true;
    else if (a == "--mcp-port") app.mcpPort = std::atoi(next().c_str());
    else if (a == "--no-mcp") app.mcp = false;
    else if (a == "--world-center") { worldCx = std::atoi(next().c_str()); worldCz = std::atoi(next().c_str()); }
    else if (a == "--world-radius") worldRadius = std::atoi(next().c_str());
    else if (a == "--world-dim") hl.world.dimension = next();
    else if (a == "--zone") {
      hl.zone.x0 = std::atoi(next().c_str());
      hl.zone.z0 = std::atoi(next().c_str());
      hl.zone.x1 = std::atoi(next().c_str());
      hl.zone.z1 = std::atoi(next().c_str());
      hl.hasZone = true;
    }
    else if (a == "--map") { hl.mapOnly = next(); headless = true; }
    else if (a == "--bake-look") bakeIn = next();
    else if (a == "--look") bakeCube = next();
    else if (a == "--world-y") { hl.world.minY = std::atoi(next().c_str()); hl.world.maxY = std::atoi(next().c_str()); }
    else if (a == "--auto-screenshot") app.autoScreenshot = next();
    else if (a == "--auto-frames") app.autoFrames = std::atoi(next().c_str());
    else if (a == "--auto-export") app.autoExport = next();
    else if (a == "--auto-save-preset") app.autoSavePreset = next();
    else if (!a.empty() && a[0] != '-') hl.input = app.inputFile = a;
    else { std::fprintf(stderr, "Opción desconocida: %s\n", a.c_str()); usage(); return 2; }
  }
  if (!bakeIn.empty()) {  // EXR editado (Krita) + look del render -> PNG, sin GPU
    std::string msg, err;
    const std::string out = hl.output != "render.png" ? hl.output : mcrt::bakedPngPath(bakeIn);
    if (!mcrt::bakeLookPng(bakeIn, bakeCube, out, msg, err)) {
      std::fprintf(stderr, "ERROR: %s\n", err.c_str());
      return 1;
    }
    std::printf("[look] %s\n", msg.c_str());
    return 0;
  }
  if (mcpStdio) return mcrt::runMcpStdioBridge(app.mcpPort);
  hl.world.setCenterRadius(worldCx, worldCz, worldRadius);
  if (hl.hasZone) {  // --zone gana a --world-center/--world-radius
    hl.world.x0 = hl.zone.x0;
    hl.world.z0 = hl.zone.z0;
    hl.world.x1 = hl.zone.x1;
    hl.world.z1 = hl.zone.z1;
  }
  if (const char* p = std::getenv("MCRT_MCP_PORT"); p && *p && app.mcpPort == mcrt::kDefaultMcpPort) app.mcpPort = std::atoi(p);
#ifdef _WIN32
  // Abierto desde el Explorador o el menú Inicio, la consola es solo nuestra: se oculta.
  // Desde una terminal (PowerShell, VS Code) se comparte y se mantiene para ver los logs.
  if (!headless) {
    DWORD pids[2];
    if (GetConsoleProcessList(pids, 2) == 1) FreeConsole();
  }
#endif
  if (headless) {
    if (hl.input.empty()) { usage(); return 2; }
    return mcrt::runHeadless(hl);
  }
  mcrt::App appInstance;
  return appInstance.run(app);
}
