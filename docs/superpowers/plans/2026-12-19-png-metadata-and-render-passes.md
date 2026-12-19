# PNG metadata and render passes Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Exported PNGs carry all mcrt settings (drop the PNG to restore the render), and each export also writes a 32-bit PSD whose light layers sum to the image.

**Architecture:** Pure helpers (`PngMeta`, `PsdWriter`) with no Vulkan; the path tracer gets a specialization constant `kRenderPasses` (constant_id 1) that, only in the pass pipelines, classifies every radiance contribution and accumulates it into a device-address buffer; the export job reads that buffer back, optionally denoises it with OptiX AOV, and writes the PSD.

**Tech Stack:** C++20, Vulkan 1.3 compute + buffer device address, GLSL (glslangValidator, vulkan1.3), stb_image_write, miniz (zlib + crc32), OptiX 9.1 (optional), nlohmann::json.

**Spec:** `docs/superpowers/specs/2026-12-19-png-metadata-and-render-passes-design.md`

## Global Constraints

- No test suite in repo: verification = build + headless runs + small Python checks in the scratchpad (`python -I`, no PIL) + MCP on ONE window launched and closed by PID; never close Ryan's mcrt.
- Never test with MD.zip; use `samples/demo_house.schem`, `samples/demo_world.zip`.
- The user decides commits: no commit steps; report and wait for "commit".
- Passes off ⇒ PNG bit-identical to the current build (normal pipelines unchanged: pass code only behind `kRenderPasses`).
- No silent fallback: skipped PSD, un-denoised passes, missing metadata are said in the message / MCP reply.
- No new dependency (PSD hand-written, compression via miniz already in the tree).
- Export option "Exportar también PSD con pases" **on by default**; "Guardar ajustes en el PNG" on by default; MCP `export_png {passes}` default true.
- UI/log text in Spanish, like the rest of the app.

## Review Focus

- PNG dropped whose source file was moved/deleted → apply camera + settings to the current scene and say the scene was not found (Task 2 check).
- PNG dropped while a conversion is running or an export is active → refuse with a message, change nothing (Task 2 check).
- Firefly clamp (`min(radiance, 256)`) and NaN rejection → passes must be scaled by the same factor so the sum still matches (Task 3 sum check on demo_world with emissives).
- 4K export with passes on a big scene that does not fit → PNG still exported, PSD skipped with the VRAM reason (Task 5 check with `MCRT_VRAM_BALLAST_MB`).
- Shot batch export (several shots) → one PSD per shot, each with its own settings in the PNG metadata (Task 5 check).

---

### Task 1: PNG text chunk + export metadata

**Files:**
- Create: `src/app/PngMeta.h`, `src/app/PngMeta.cpp` (pure, miniz `mz_crc32`)
- Modify: `src/renderer/ImageExport.h/.cpp` (`saveImagePng` gains `const std::string& itxtJson = {}`), `src/app/App.cpp` (`finishExport`, quick screenshot), `src/app/Headless.cpp` (headless PNG), `src/ui/Settings.h/.cpp` (`bool exportMetadata = true`, `bool exportPasses = true`, JSON keys `export.metadata`, `export.passes`), `src/ui/SettingsPanel.cpp` (two checkboxes in "Exportar y presets"), `CMakeLists.txt`

**Interfaces:**
- Produces:
  - `std::vector<uint8_t> pngWithText(const std::vector<uint8_t>& png, const std::string& key, const std::string& utf8)` — inserts an `iTXt` chunk (uncompressed) before `IEND`.
  - `bool pngReadText(const std::string& path, const std::string& key, std::string& out, std::string& error)`.
  - `std::string App::exportMetadataJson() const` — `{"mcrt": "<version>", "format": 1, "source": shotsKey_ path, "zone": zone part of shotsKey_, "camera": {target, yaw, pitch, distance}, "shot": name or "", "settings": <settingsToJsonText(userSettings())>}`.
  - Key name: `"mcrt"`.

- [ ] **Step 1:** Implement `PngMeta` and the `saveImagePng` parameter; add the two settings with JSON + hash exclusion (they do not change the render) + panel checkboxes.
- [ ] **Step 2:** Headless check: `build/Release/mcrt.exe --headless --input samples/demo_house.schem --out <scratch>/meta.png --width 320 --height 180 --spp 8` then `python -I <scratch>/tools/pngtext.py <scratch>/meta.png mcrt` prints the JSON with `"format": 1` and `settings.camera.fov`.
  Expected: JSON parses; with `{"export":{"metadata":false}}` preset the chunk is absent.
- [ ] **Step 3:** Bit-identical pixels: `pngdiff.py` of the new PNG vs the same render from the current committed build → `max 0`.

### Task 2: Drop / open a PNG restores the render

**Files:**
- Modify: `src/app/App.cpp` (`openFile` `.png` branch, apply after conversion), `src/app/App.h`, `src/app/AppMcp.cpp` (`open_file` accepts `.png`, description), `src/app/FileDialog.cpp` (scene filter adds `*.png`)

**Interfaces:**
- Consumes: `pngReadText` (Task 1), `applySettingsJsonText`, `setShotsSource`, `converter_.startSchematic/startSchematicZone/startGlb/startWorld`.
- Produces: `bool App::applyPngMetadata(const std::string& json, std::string& message)`; member `std::string pendingPngMeta_` applied in the `Result::Ready` branch after `shotsEnterScene`.

- [ ] **Step 1:** `.png` in `openFile`: no chunk → "Este PNG no tiene ajustes de mcrt"; converter busy or export active → refuse with message. Source exists and differs from the open scene key → parse zone (`world dim x0 z0 x1 z1 miny maxy` / `zone x0 z0 x1 z1` / empty), start that conversion, keep `pendingPngMeta_`. Same scene or source missing → apply now (missing: message says the scene was not found and the camera/settings were applied to the open one). Apply = settings via `applySettingsJsonText` on `settings_` (with an active shot it becomes that shot's override through the existing path), camera fields, `needReset_`.
- [ ] **Step 2:** MCP check on one window: export demo_house, change sun + camera, `open_file {path: <png>}` → `get_state` camera and `settings.sun.timeOfDay` equal the exported ones; capture → pixel diff vs the export's preview small.
- [ ] **Step 3:** MCP check: `open_file` a world PNG (demo_world export) while demo_house is open → demo_world loads with the same zone, then camera applies.
- [ ] **Step 4:** Missing source: a scratch script rewrites the `mcrt` chunk of an exported PNG copy with a non-existent `source` → `open_file` on it: message says the scene was not found, camera + settings applied to the open scene.

### Task 3: Pass classification in the path tracer

**Files:**
- Modify: `shaders/shared.h` (`uvec4 passAddr; // xy buffer, z nº píxeles, w 1 = acumular`; pass index constants), `shaders/pathtrace.glsl`, `src/renderer/PathTracer.h/.cpp` (spec constant 1, pass pipelines, pass buffer), `src/app/Headless.cpp` (`--passes` flag for verification; prints sum check)

**Interfaces:**
- Produces:
  - Pass order (buffer layer index, also PSD order bottom → top): `0 DiffDir, 1 DiffInd, 2 GlossDir, 3 GlossInd, 4 TransDir, 5 TransInd, 6 Volume, 7 Clouds, 8 Emit, 9 Env`; `PASS_COUNT = 10`.
  - Buffer layout: `vec4 acc[PASS_COUNT * W * H]`, index `pass * W * H + pixel`, `.rgb` summed radiance, accumulated like `accumImg` (cleared when `fu.accumulated == 0`).
  - `bool PathTracer::enablePasses(RenderTarget& t, bool on, std::string& error)` (allocates/frees `t.passes`, 16 B × 10 × px, creates the pass pipelines lazily for the current sharc/curve combo), `uint64_t PathTracer::passBytes(VkExtent2D) const`, `bool PathTracer::readPasses(RenderTarget& t, std::vector<float>& rgb /*10*W*H*3, averaged*/, std::string& error)`.
- Rules (shader):
  - Path state: `gLobe` (0 none, 1 diffuse, 2 glossy, 3 transmission) and `gLobeBounce`. Water/glass: first event sets glossy (reflect) or transmission (refract/pass-through). First opaque vertex: NEE split with an `evalSurfaceSplit(s, wo, wi, out vec3 fd, out vec3 fs, out float pdf)` (same sum as `evalSurface`) → diffuse part to DiffDir, specular to GlossDir; `sampleSurface` reports the lobe (`uL < pSpec`) and sets `gLobe`.
  - Direct = NEE at the lobe vertex, or emission/sky/cloud hit at the next vertex; everything later and SHaRC cached radiance = indirect.
  - Before any lobe: sky/HDRI miss → Env, emissive hit → Emit, clouds → Clouds, fog in-scatter and water-medium scattering → Volume, water sparkles → GlossDir.
  - After a lobe: fog/volume → that lobe's indirect.
  - Per sample: the same NaN/inf rejection and the 256 clamp as `renderMain`, applied as one per-channel factor `clamped / raw` to every pass of that sample.
  - Everything behind `kRenderPasses`; normal pipelines compile it out.
- [ ] **Step 1:** Implement; headless `--passes` reads the passes after the run and prints `[pases] suma vs imagen: error máx X (relativo Y)`.
- [ ] **Step 2:** `--passes` on demo_house (64 spp) and demo_world (64 spp, emissives + water + fog preset `{"fog":{"enabled":true}}`): relative max error < 1e-3 on pixels with beauty > 1e-3.
- [ ] **Step 3:** Without `--passes`: PNG bit-identical to Task 1's (pngdiff `max 0`), and ms/sample unchanged within noise.
- [ ] **Step 4:** Record ms/sample with and without passes at 1920x1080.

### Task 4: PSD writer (32-bit, layered)

**Files:**
- Create: `src/app/PsdWriter.h`, `src/app/PsdWriter.cpp` (pure; miniz `compress2`/`mz_compress`), `CMakeLists.txt`

**Interfaces:**
- Produces:
  - `struct PsdLayer { std::string name; const float* rgb; /* w*h*3 linear */ char blend[5]; /* "lddg" or "norm" */ bool visible; };`
  - `bool writePsd32(const std::string& path, int w, int h, const std::vector<PsdLayer>& layers, const float* mergedRgb, std::string& error)` — RGB, depth 32, layer records with Unicode name block (`luni`), channel compression 2 (ZIP, no prediction), merged image raw; fails if w or h > 30000 or the file would exceed 2 GB.
- [ ] **Step 1:** Implement.
- [ ] **Step 2:** Headless `--passes` also writes `<out>_pases.psd`; `python -I <scratch>/tools/psdinfo.py <psd>` (own reader of header + layer records) prints depth 32, 3 channels, the layer names in order and the blend keys.
- [ ] **Step 3:** Krita opens it: `"C:/Program Files/Krita (x64)/bin/krita.exe" --export --export-filename <scratch>/psd_flat.png <psd>` exits 0 and writes a PNG; look at it.

### Task 5: Export integration (panel, MCP, shots, VRAM)

**Files:**
- Modify: `src/app/App.cpp` (`startExport` plan includes `passBytes` when `exportPasses`; `finishExport` reads passes, builds layers, writes PSD; messages), `src/app/App.h` (`ExportJob::passes`, `passNote`), `src/app/FrameSetup.cpp/.h` (`ExportMemoryInput::passBytes`), `src/app/AppMcp.cpp` (`export_png {passes}` default true, reply `psdPath` / `psdNote`), shot batch export path

**Interfaces:**
- Consumes: `enablePasses`, `passBytes`, `readPasses` (Task 3), `writePsd32` (Task 4), `exportMetadataJson` (Task 1).
- Layers (bottom → top): the 10 light passes (`lddg`, visible) named `Difuso directo, Difuso indirecto, Glossy directo, Glossy indirecto, Transmisión directa, Transmisión indirecta, Volumen (niebla), Nubes, Emisión, Entorno`; hidden `norm`: `Albedo`, `Color glossy`, `Normal` (0.5+0.5n), `Profundidad` (normalised, near white), `Bloom`; top `Final mcrt` (`norm`, visible, sRGB→linear of the PNG). Merged = `Final mcrt`.
- [ ] **Step 1:** Implement; if passes do not fit the VRAM plan the export runs without them and the message says "PSD no exportado: <motivo>".
- [ ] **Step 2:** MCP on one window: `export_png {path, width:1920, height:1080, samples:128}` → reply has `psdPath`; PSD exists; `psdinfo.py` lists 16 layers.
- [ ] **Step 3:** VRAM: note the `[vram]` log lines for 1080p and 4K exports with passes; with `MCRT_VRAM_BALLAST_MB` large enough the PNG exports and the PSD is skipped with the reason.
- [ ] **Step 4:** Shot batch with 2 shots → 2 PNG + 2 PSD, each PNG metadata has its own shot name.

### Task 6: OptiX AOV denoising of the passes

**Files:**
- Modify: `src/renderer/OptixDenoiser.h/.cpp` (AOV model, extra layers), `src/app/App.cpp` (`finishExport` uses it when OptiX is active)

**Interfaces:**
- Produces: `bool OptixDenoiser::denoiseLayers(VkExtent2D size, const float* beautyRgb, const std::vector<const float*>& aovRgb, std::vector<std::vector<float>>& out, std::string& error)` (host-side upload; export only). Query the docs RAG for `OPTIX_DENOISER_MODEL_KIND_AOV` / `OptixDenoiserLayer` before writing it.
- [ ] **Step 1:** Implement; without OptiX the PSD message says "pases sin denoiser (OptiX no disponible: <status>)".
- [ ] **Step 2:** 64 spp export: denoised pass sum vs denoised beauty relative error reported in the message/log (AOV denoising is not exactly additive; record the number, don't gate on it).

### Task 7: Measure and document

**Files:**
- Modify: `README.md` (export section: metadata, drag-and-drop, PSD passes), spec doc (measured values + builder's calls).

- [ ] **Step 1:** Final measurements on RTX 3060: export time and VRAM with/without passes at 1080p and 4K (demo_house, demo_world), PSD size on disk.
- [ ] **Step 2:** Convert smoke: `--convert` on both samples OK.
- [ ] **Step 3:** Report to Ryan in Spanish with what was not verified (Photoshop itself).
