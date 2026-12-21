# mcrt: real-time path tracing for Minecraft

`mcrt` opens Minecraft schematics (`.schem`, `.schematic`, `.litematic`, `.nbt`) and Java world
zones (`.zip`), converts them to GLB with [mcschemora](https://pypi.org/project/mcschemora/), and
renders them with **progressive path tracing** using Vulkan ray queries. On RTX GPUs this runs on
the RT cores, with optional **DLSS Ray Reconstruction** and **OptiX denoising**.

C++20 · CMake · Vulkan 1.3 · GLFW · Dear ImGui · tinygltf · GLM · [MIT license](LICENSE)

> Not an official Minecraft product. Not approved by or associated with Mojang or Microsoft.

| | |
|---|---|
| ![Window](docs/ventana_ui.jpg) | ![Schematic](docs/casa_dia.jpg) |
| ![World zone at sunset](docs/mundo_atardecer.jpg) | ![Night, emissive lighting only](docs/casa_noche.jpg) |

## Download

Grab the latest build from [**Releases**](https://github.com/EpicSpartanRyan/mcrt/releases):

- **`mcrt-<version>-Windows-x64.zip`**: portable. Unzip anywhere and run `mcrt.exe`.
- **`mcrt-<version>-Windows-x64.exe`**: installer, with Start menu and desktop shortcuts.

Nothing else to install: no Python, no Visual C++ redistributable. You need a GPU with Vulkan ray queries (RTX 20 series or newer) and an up-to-date driver. Minecraft textures aren't bundled: the first conversion downloads them (internet needed once) and caches them for offline use.

## Build from source (Windows + VS Code)

1. Open the repo folder in VS Code (the one containing `CMakeLists.txt`).
2. Run *Terminal → Run Task… →* **Initial setup**. You only need it once. It installs anything missing and configures CMake (details below).
3. Press **Ctrl+Shift+B** (**Build**). It builds `build\Release\mcrt.exe` and opens the sample scene. The first build also compiles mcschemora from its Rust source, which takes a few minutes.
4. Optional: run the **Package** task to build the portable ZIP and the installer in `build\`.

Then drag a `.schem` or a world `.zip` onto the window, or press **Ctrl+O**.

> Tested on Windows 11 with an **RTX 3060**: about 16 ms/frame at 2619×1378 (16 samples/frame, 8 bounces), with DLSS-RR and OptiX working.

<details>
<summary><b>What "Initial setup" does</b></summary>

`tools/setup_windows.ps1` can be re-run safely; anything already installed is skipped.

- Installs missing tools with `winget`: CMake, Git, Vulkan SDK, Visual Studio Build Tools with the C++ workload, Rust (rustup) and the CUDA Toolkit. If Visual Studio is installed **without** C++, it adds the workload (plain `winget` would skip it).
- On NVIDIA GPUs, downloads the DLSS SDK (v310.9.16) and OptiX 9.1 headers into `external/`.
- Configures CMake in `build\` for your Visual Studio version (2022 or 2026), enabling DLSS-RR and OptiX when available.
- Installs the agentic tooling (skills and MCP servers for Cline and Claude Code) with `tools/install-agentic.ps1`; see [docs/agentic-flow.md](docs/agentic-flow.md).
- Builds the docs RAG, which needs [Ollama](https://ollama.com) running. If it can't (no Ollama, no Python), it only prints a warning and the setup still finishes; run the **RAG: Build** task later. mcrt builds and runs without it.

Accept the Windows administrator prompts when they appear. The first run can take a while (Build Tools and CUDA are about 3 GB each). If a freshly installed tool isn't found, restart VS Code and run the task again.

Without VS Code:
```powershell
powershell -ExecutionPolicy Bypass -File tools\setup_windows.ps1   # -NoNvidia (no DLSS/OptiX), -NoCuda (no OptiX)
powershell -ExecutionPolicy Bypass -File tools\build_and_run.ps1   # -Scene file.schem, -NoRun (build only)
```
</details>

<details>
<summary><b>Manual build and CMake options</b></summary>

Requirements:
- Visual Studio 2022+ with the C++ workload, CMake ≥ 3.24, Git.
- Vulkan SDK 1.3+.
- Rust (`winget install Rustlang.Rustup`), used to build mcschemora.
- A GPU with `VK_KHR_ray_query` (RTX 20 series or newer).
- For OptiX, the CUDA Toolkit (only `cuda.h` is used).

```powershell
powershell -ExecutionPolicy Bypass -File tools\fetch_sdks.ps1     # optional: DLSS SDK + OptiX headers
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DMCRT_WITH_DLSS=ON -DMCRT_WITH_OPTIX=ON -DMCRT_CUDA_INCLUDE="$env:CUDA_PATH\include"
cmake --build build --config Release --parallel
.\build\Release\mcrt.exe .\build\Release\samples\demo_house.schem
cd build; cpack -C Release   # optional: portable ZIP + NSIS installer (needs NSIS for the .exe)
```

| Option | Default | Purpose |
|---|---|---|
| `MCRT_WITH_DLSS` | OFF | DLSS Ray Reconstruction (links `nvsdk_ngx_s.lib`, copies `nvngx_dlssd.dll`) |
| `MCRT_DLSS_SDK_DIR` | `external/DLSS` | DLSS SDK root |
| `MCRT_NGX_APP_ID` | `0x12345678ABCDEF01` | NGX application ID (NVIDIA's test ID; request your own to ship) |
| `MCRT_WITH_OPTIX` | OFF | OptiX denoiser (headers only; CUDA and OptiX load from the driver) |
| `MCRT_OPTIX_DIR` | `external/optix-dev` | OptiX headers |
| `MCRT_CUDA_INCLUDE` | auto | Folder containing `cuda.h` |
| `MCRT_MCSCHEMORA_TAG` | `v0.3.1` | mcschemora version built with cargo |
| `MCRT_MCSCHEMORA_EXE` | empty | Use a prebuilt `mcschemora.exe` instead of building it |
| `MCRT_RUST_TOOLCHAIN` | `stable` | rustup toolchain for that build (empty = the one pinned by mcschemora) |

Without the SDKs the project still builds. The UI then shows DLSS-RR and OptiX as "not compiled", with the reason.

**Troubleshooting:** *"could not find any instance of Visual Studio"* means the C++ workload is missing. Add it in Visual Studio Installer, delete `build\`, and configure again.

**Linux:**
```bash
sudo apt install cmake g++ libvulkan-dev glslang-tools libglfw3-dev zenity
curl https://sh.rustup.rs -sSf | sh   # Rust, if missing
cmake -S . -B build && cmake --build build -j
```
</details>

<details>
<summary><b>Usage: controls, panel and headless mode</b></summary>

| Input | Action |
|---|---|
| Middle drag · Shift+middle · Ctrl+middle | Orbit (turntable) · pan · dolly (Blender style) |
| Left drag | Orbit |
| Left click (no drag) | Focus at that point (for depth of field) |
| Right drag | Pan |
| Wheel | Zoom toward the cursor |
| Numpad 1 / 3 / 7 (Ctrl: opposite) · 4 / 6 / 8 / 2 · + / − | Front / right / top views · orbit 15° · zoom (animated, 200 ms) |
| Shift+` | Walk: mouse look, WASD/QE move, wheel speed; left click/Enter confirm, right click/Esc cancel |
| Block-figure button (top left) | Minecraft-style: mouse captured, starts flying with no clip (Space up, Shift down); double-tap Space to walk with gravity and collisions (Space jump, Shift sneak, Ctrl sprint, swim in the ocean); wheel speed; Esc or Win exits |
| Camera button (top left) | Camera shots: save up to 100 positions/angles per scene (kept in `%APPDATA%\mcrt\shots`); with a shot active, panel changes become that shot's override on top of the global settings. With more than one shot, exporting opens a picker with every shot selected (click-drag paints the selection) and renders the chosen ones (`<name>_01_<shot>.png`, ...); the status bar shows the shot being rendered and a *Cancelar render* button stops the batch keeping finished exports |
| Bolt button (top left) | Fast preview (on by default): 0.5x render scale (DLSS performance), 1 spp/frame, 2 bounces; `--no-fast` starts without it |
| WASD / QE (Shift ×4) | Move the pivot |
| F / Home · Tab · P | Frame scene · hide panel · quick screenshot |

**Panel** (every change applies live):
- **Sun and sky:** time of day, sun azimuth, intensity, color and size, automatic tint by time of day, sky colors.
- **Image:** exposure, contrast, saturation, vibrance, gamma, and the tonemapper (ACES, adjustable HDR curve, Reinhard). These don't restart accumulation.
- **HDRI:** light the scene with an `.hdr` environment map (importance sampled, with rotation and intensity). By default it only lights the scene and the camera keeps seeing the procedural sky; *Ver HDRI de fondo* shows the map itself, and *Sumar sol procedural* adds the procedural sun as an extra light. Three CC0 maps from Poly Haven are included in `hdri/`; load your own with the panel's *Cargar...* button or by dropping a `.hdr` on the window.
- **Texture pack:** swap the vanilla textures for a Java resource pack (`.zip` or folder, overlays included). Packs with LabPBR `_n`/`_s` maps add normal-map relief, AO, glossy and metallic reflections (GGX) and emission. The combo lists the packs found in `texture-packs\` next to `mcrt.exe` and in `.minecraft\resourcepacks`; *Cargar...* opens any other one. Changing the pack only reloads the textures: the camera, settings and shots stay. *Resolución máx.* caps HD packs (16–256 px per block). Pixel-art shadows stay on the 1/16-block grid. mcrt doesn't ship any pack (see Licenses); it was tested with [Bare Bones PBR](https://www.curseforge.com/minecraft/texture-packs/bare-bones-pbr-x128) and [Vanilla Mashup (PBR)](https://modrinth.com/resourcepack/vanilla-mashup-pbr).
- **Fog:** volumetric, with light shafts.
- **Tracing:** bounces (1–8), samples per frame, sample limit, internal resolution, emissives.
- **Water:** style (*Realista* or *Cozy / anime*), color, clarity, turbidity, wave strength and size, caustics, shore foam and star sparkles (cozy only). *Océano* adds an infinite water plane at a chosen Y that floods everything below it.
- **Denoisers:** DLSS-RR and OptiX.
- **Camera:** FOV, aperture, focus.
- **Export and presets:** PNG export up to 4K plus an SDR JPG of the same image next to it (quality 92, 4:4:4, for web), optional shot name burned into a corner of the PNG/JPG for preselection (passes stay clean), 8-bit dithering for the PNG/JPG (none / blue noise 512, default / Floyd-Steinberg / blue noise + Floyd; PSD/EXR stay float, no dithering), JSON presets (examples in `presets/`). A **Nerd statistics** section shows exact VRAM by category (geometry, BVH, textures, accumulation, passes, denoiser), exact rays/samples and GPU ms per pass for the last exported render, accumulated compute estimates per core type (CUDA/RT/tensor, model constants shown), and a copy-to-clipboard button with the full report as plain text.
- **Settings inside the PNG:** every exported PNG carries all settings, the camera and the source scene (iTXt chunk `mcrt`). Drop it on the window (or `open_file` it over MCP) to get the same render back; the scene is reopened with its zone if it is a different one.
- **Render passes (PSD):** next to the PNG, `<name>_pases.psd` (32-bit linear) with the light split into layers that add up in Linear Dodge to the pre-tonemap image (diffuse, glossy and transmission direct/indirect, volume, clouds, emission, environment), hidden albedo / glossy color / normal / depth layers, and the final image on top; plus `<name>_pases.exr` (multilayer, half float, ZIP) with the same layers and the HDR sum of the passes as the main image (it also carries Krita's layer info, so Krita opens it already rebuilt: light layers in Add, the rest hidden; layer names are ASCII because Krita does not read channels with accented names). Krita 5.3 does not open 32-bit PSDs at all; the PSD is for Photoshop. Passes are not denoised; when OptiX was on, *OptiX (+)* (Add) and *OptiX (-)* (Subtract) carry the denoiser's difference, and *Bloom* (Add) the bloom, so the stack opens as the clean pre-tonemap image. The PNG's look (exposure, tonemapper, warmth, grading, gamma) goes in `<name>_pases_look.cube` (log2-encoded input) with `<name>_pases.ocio`: pick that config in Krita's LUT Management docker (or Blender/Nuke/Resolve) to see the stack exactly like the PNG (measured: 0.27 levels mean difference). Krita only applies it on screen: to get the final image after editing, export the document from Krita as EXR and drop it on mcrt (or `open_file` it, or `mcrt --bake-look edited.exr [--look x_pases_look.cube] [--out final.png]`). mcrt composites its layers as Krita shows them (normal / add / subtract, opacity, visibility), applies that render's look and writes `<name>_look.png` (measured on a Krita-rewritten EXR: max 2 levels, mean 0.03 vs the original PNG). The `.cube` is found next to the EXR by name. On by default (*Exportar también PSD con pases*; MCP `export_png {passes}`); skipped with the reason when the buffer does not fit in VRAM (160 B per pixel x2). The first export after a new build waits for the driver to compile the pass shaders (minutes, once; then cached). Headless: `--passes`.

Accumulation restarts when the camera or any tracing setting changes.

![Procedural lighting vs. lighting from the three bundled HDRIs](docs/hdri_preview.jpg)

Scenes are converted in the background by `mcschemora.exe render in.schem out.glb --force`, the native mcschemora CLI that ships next to `mcrt.exe`. The GLB is cached in `%TEMP%\mcrt_cache`. Quick screenshots go to `Pictures\mcrt`.

**Headless:**
```powershell
mcrt.exe --headless --input house.schem --out render.png --width 3840 --height 2160 --spp 1024 --preset presets\atardecer.json
mcrt.exe --headless --input house.schem --out sunset.png --hdri venice_sunset_1k.hdr   # bundled name or path to a .hdr
mcrt.exe --headless --input house.schem --out pbr.png --pack "texture-packs\Vanilla Mashup 1.5.zip" --pack-res 128   # or --pack vanilla
mcrt.exe --convert house.glb --input house.schem   # conversion only, no GPU needed
```
</details>

<details>
<summary><b>AI agents (MCP server)</b></summary>

mcrt has a built-in [MCP](https://modelcontextprotocol.io) server, so an AI agent (a local LLM in LM Studio or Open WebUI, Claude Desktop, Codex, Cursor...) can drive it. The **IA** button at the top left shows a ready-to-paste prompt with the connection config and usage instructions, and can turn the server off.

- **URL (Streamable HTTP):** `http://127.0.0.1:47800/mcp`, local connections only. `--mcp-port N` (or `MCRT_MCP_PORT`) changes the port, `--no-mcp` disables it.
- **stdio:** `mcrt.exe --mcp-stdio` bridges to the open window, and starts mcrt if it isn't running. For clients that launch a command:
  ```json
  { "mcpServers": { "mcrt": { "command": "C:\\Program Files\\mcrt\\mcrt.exe", "args": ["--mcp-stdio"] } } }
  ```

| Tool | What it does |
|---|---|
| `get_state` | Scene, samples, GPU/denoisers, camera, bundled HDRIs and presets, and every setting |
| `open_file` | `.schem` `.litematic` `.nbt` `.mcstructure` `.glb`, world `.zip` (center/radius/Y range), `.hdr`, preset `.json`; waits until the scene is ready |
| `set_parameters` | Any panel setting as partial preset JSON, e.g. `{"settings": {"sun": {"timeOfDay": 18}}}` |
| `set_camera` | Frame the scene, yaw, pitch, distance, pivot, FOV |
| `capture_view` | Returns the current viewport as an image so the agent can see the result |
| `export_png` | Final PNG up to 3840×2160 at N samples per pixel, plus an SDR JPG next to it and the passes PSD and EXR (`passes`, default true) |
| `save_preset` | Saves the current settings as a preset |

![IA panel](docs/ia_panel.jpg)

Tested with the official MCP Python SDK over both transports.
</details>

<details>
<summary><b>Java worlds (.zip)</b></summary>

Dropping a world `.zip` (or a schematic) opens the **Elegir zona** dialog: a 2D top-down map of the file. Drag a rectangle with the left mouse button, zoom with the wheel, pan with the right or middle button, or type the corners; for worlds also pick the Y range and dimension. The map shows the surface (the highest block of each column, flowers/grass/torches skipped; in the Nether, below the roof). It is painted by mcschemora's own orthographic renderer one region at a time, nearest to spawn first, in parallel, and cached per region. For a schematic, a rectangle smaller than the build crops it (blocks, biomes, block entities and entities) before converting; choosing all of it converts the original file. Schematics opened from the command line or by MCP agents skip the dialog. A native C++ reader (`src/convert/AnvilWorld.cpp`) reads `level.dat` and the `.mca` region files straight from the zip. Supported formats: 1.18+ (`sections/block_states`) and 1.13–1.17. It writes the selected box as a Sponge v3 `.schem`, keeping world coordinates and the world's DataVersion, then converts it through the same mcschemora path as any schematic. On the sample world it produces exactly the same blocks as the earlier Python reader.

There is no fixed size limit. mcschemora accepts at most ~16.7 million cells per file, so larger zones are split into column tiles (up to 512×512 blocks, sized to the Y range), converted by several mcschemora processes in parallel and merged when loading; identical texture atlases are shared. *Todo el mundo* selects every generated region. In practice the limit is RAM, VRAM and time. GPU memory per triangle is kept low: 12-byte vertices (positions stored as integers in 1/512 of a block; the ray tracing BVH is built from exactly the same decoded positions, so faces still meet without cracks), material and light data packed in 4 bytes per triangle, and the BVH built in compacted 2M-triangle blocks (20.3–20.7 bytes per triangle measured on the RTX 3060). On a 4000×2000-block zone of a real world that is 61 bytes per triangle in total (47 M triangles, 2.7 GB). Leaf blocks drop the faces they share with another leaf block, which are never seen from outside the canopy (on that zone 58.2 M → 47.0 M triangles and 3.4 → 2.7 GB; close up, canopies look slightly brighter and flatter; `MCRT_KEEP_LEAF_FACES=1` keeps them). mcschemora already drops hidden faces inside each file, but not across tile seams (each tile is converted on its own), so mcrt also drops pairs of coinciding opaque faces from two different blocks (that zone: −1.25 M faces, −1.7 % triangles, same image). While a scene is uploaded the render image is released; afterwards it is created at the largest size that fits, and if that means a lower internal resolution or ReSTIR without temporal reuse (or off), the panel says so. On top of that, **greedy meshing** joins neighbouring block faces with the same texture into larger rectangles (up to 32×32); the shader repeats the texture per block inside the atlas, and for the blocks Minecraft rotates at random (grass, dirt, sand, stone...) it re-rotates each block from a hash of its position. On the sample world it cuts triangles 5.6× (86k → 15k) with the same image; logs, planks and other oriented blocks keep their exact orientation. If a scene still doesn't fit, mcrt checks the free VRAM first and shows an error with the estimate instead of closing. On the sample world a single tile and 9 small tiles render the same image. `--convert` writes `zone_1.glb`, `zone_2.glb`... when there is more than one tile.

When a conversion fails, the panel shows mcschemora's own error line and a **Copiar error** button that copies it together with the conversion log.

```
mcrt.exe --convert zone.glb --input world.zip --world-center X Z --world-radius R --world-y A B
mcrt.exe --convert zone.glb --input world.zip --zone X0 Z0 X1 Z1 --world-y A B
mcrt.exe --convert part.glb --input build.schem --zone X0 Z0 X1 Z1   # local schematic coordinates
mcrt.exe --map map.png --input world.zip|build.schem [--world-dim nether]   # the dialog's map as a PNG
```

Not supported: pre-1.13 worlds, LZ4-compressed chunks, block entities. So far it has only been tested with the synthetic world in `samples/demo_world.zip`.
</details>

<details>
<summary><b>Minecraft materials</b></summary>

- **Textures:** sRGB atlas with nearest filtering.
- **Alpha test** (leaves, plants, clear glass): evaluated per texel while rays traverse the scene, including shadow rays.
- **Stained glass, ice:** thin dielectric (Fresnel reflection or tinted pass-through), so shadows come out colored.
- **Water:** procedural waves (24 analytic sine waves, filtered by pixel footprint) over a dielectric surface (IOR 1.333, Fresnel reflection and refraction) and a participating medium. The color is the transmittance after *Claridad* blocks; *Turbidez* is gray scattering with a Henyey–Greenstein phase and sun next-event estimation, which gives the deep blue body and light shafts underwater. Shadow rays leaving the water carry caustics: from the refraction Jacobian of the waves in the realistic style, or a warped Voronoi network in the cozy style. Shore foam is found with eight short rays just under the surface; it only runs on camera paths. The ocean is an analytic plane intersected in the same trace functions, so ReSTIR, SHaRC and the denoiser guides see it like any other water.
- **Emissive blocks** (see `src/scene/BlockMaterials.cpp`): glowstone, lava, sea lantern, froglights and similar emit from the whole block; lanterns, torches, campfires, candles and similar emit only from their bright texels. They are sampled as real light sources (power-based next-event estimation with MIS).
- **Biome tints:** taken from the GLB when present; otherwise the plains-biome defaults are used.
</details>

<details>
<summary><b>DLSS Ray Reconstruction and OptiX</b></summary>

Both are toggled under **Denoisers**. Each one shows its status, and the exact reason when it isn't available.

- **DLSS-RR:**
  - Traces a few samples per frame without accumulating and reconstructs the image from the path tracer's guide buffers: diffuse and specular albedo, normals with roughness, linear depth and motion vectors.
  - *Internal resolution* is DLSS's input resolution.
  - *Modelo RR* picks the model: **DLSS 4.5** (preset F, second-generation transformer, the default), DLSS 4 (presets E and D), or whatever the driver chooses. DLSS 4.5 needs NVIDIA driver 580 or newer.
  - The jitter sign defaults to the inverted convention, which is the one verified on the RTX 3060. If the image shimmers on other hardware, set `MCRT_DLSS_JITTER_SIGN=1`.
- **OptiX:** denoises the accumulated image using albedo and normal guides every N samples, and also when exporting a PNG.
</details>

<details>
<summary><b>Advanced lighting: SHaRC and ReSTIR</b></summary>

Both are on by default, under **Iluminación avanzada**, and both run on any GPU with ray queries.

- **SHaRC radiance cache** ([NVIDIA RTX Global Illumination SDK](https://github.com/NVIDIA-RTX/SHARC)): every frame, one path per 5×5 pixel block fills a world-space voxel hash grid with the light leaving each surface. Indirect bounces then stop at the first cached voxel, so paths are shorter and pick up the light of many more bounces. Needs 64-bit buffer atomics and float16 (any RTX card); otherwise it shows as unavailable and mcrt renders without it. Uses 160 MiB of VRAM.
  - Measured on Linux (lavapipe), inside the sample house at 512 spp: the same image as without the cache (mean brightness 65.94 vs 65.97) in about a quarter less time. At low sample counts it barely changes the noise there, because most of it comes from the first bounce.
- **ReSTIR DI** for emissive blocks (own implementation of Bitterli et al. 2020, biased variant with visibility reuse): each pixel picks one of 16 candidate lights by its contribution, then reuses the choices of the previous frame and of 4 neighbours. Light then comes from the lights that matter at that point (a nearby torch) instead of the brightest ones in the scene (the lava pool).
  - Measured on the sample house at night, 4 spp: error against a 512 spp reference drops from 10.8 to 8.4 (RMSE, 8-bit), with the same average brightness.

Both are approximations: SHaRC can soften indirect light in tight corners, and ReSTIR's biased reuse can slightly darken contact edges. Turn them off for a strict reference render.
</details>

<details>
<summary><b>Architecture</b></summary>

```
shaders/   pathtrace.comp (ray query path tracer), post.comp (tonemapping/grading), optix_pack.comp, shared.h
src/app/       window, render loop, input, export, headless mode
src/renderer/  Vulkan context, BLAS/TLAS, path tracer, DLSS-RR (NGX), OptiX (CUDA interop), PNG export
src/scene/     GLB loading, Minecraft block rules, camera
src/ui/        settings + JSON presets, ImGui panel
src/mcp/       MCP server (JSON-RPC over HTTP on localhost) and the --mcp-stdio bridge
src/convert/   background conversion, NBT, Anvil world reader (.zip -> .schem), process launching
tools/         setup/build/package/SDK scripts; Python sample generators (dev only)
.github/       CI: Windows build, no-GPU conversion test, ZIP + installer, releases on v* tags
```

[`nvpro-samples/vk_gltf_renderer`](https://github.com/nvpro-samples/vk_gltf_renderer) was used as a reference for the NGX/DLSS-RR sequence, the guide buffers and the OptiX denoiser setup. No code was copied from it. Its ~80k lines of Slang on `nvpro_core2` were too heavy to adapt to Minecraft materials. Everything else is original code.
</details>

<details>
<summary><b>Verification status</b></summary>

| Area | Status |
|---|---|
| Conversion, path tracer, UI, PNG export (4K), presets, headless | ✅ Windows 11 + RTX 3060, and Linux (Mesa lavapipe, CPU) |
| DLSS-RR and OptiX | ✅ RTX 3060 (Windows 11, MSVC 19.44, DLSS SDK 310.9.16, OptiX 9.1, CUDA 13.5) |
| VS Code tasks (Initial setup / Build) | ✅ On a machine that already had every tool; the install path on a clean machine is untested |
| Native conversion (no Python) | ✅ Linux: the native mcschemora CLI produces a GLB byte-identical to the Python package; the C++ world reader matches the Python one block for block. On Windows it runs in CI |
| Portable ZIP / installer | ⚠️ Built and checked by CI (no Visual C++ runtime dependency, portable conversion works); the installer itself hasn't been run on a user machine yet |
| Java worlds | ⚠️ Only with a synthetic world, not a real Minecraft save |
| MCP server and `--mcp-stdio` | ⚠️ Linux: official MCP Python SDK over HTTP and stdio (including auto-start), every tool exercised. On Windows only built by CI so far |
| Drag & drop, file dialogs | ⚠️ Share code with the command-line path, but weren't tested interactively |
</details>

<details>
<summary><b>Known limitations and roadmap</b></summary>

- Vanilla materials are Lambertian except water and glass; metals and glossy surfaces come from LabPBR texture packs. From packs only the textures are used: their block models, CTM/OptiFine connected textures, POM (the `_n` height channel) and porosity/subsurface scattering aren't supported, and animated textures use their first frame.
- Water and lava aren't animated.
- A camera under block water (not the ocean) starts outside the water medium, so it sees no absorption until a ray crosses a water surface. Under the ocean plane it works, but in a cave below the ocean's Y it also counts as underwater.
- Volumetric water costs: on `demo_world.zip` at 1920×1080, the default view takes 4.8 ms per sample without the ocean and 13.2 ms with it (RTX 3060), mostly multiple scattering in the water. *Turbidez* at 0 brings it back to 4.8 ms.
- ReSTIR only covers the first visible surface; deeper bounces still pick emissive lights by global power.
- Neural Radiance Cache (NRC) isn't integrated: its library is Windows-only and its shader code is HLSL. SHaRC fills that role.
- The scene is a single flattened BLAS.
- OptiX waits for the Vulkan queue to go idle before each denoise; external semaphores would remove that wait.
- **Behind a TLS-intercepting proxy**, mcschemora can't download its data (it only trusts public CAs). A developer workaround exists: `tools/prefetch_mcschemora_cache.py` (needs Python + `pip install mcschemora`) fills the cache, then convert in offline mode (a checkbox in the UI).
</details>

<details>
<summary><b>Licenses</b></summary>

mcrt's own code is under the [MIT license](LICENSE). Release packages also contain third-party components that keep their own terms. [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) lists them, and the full texts ship in the package's `licenses/` folder:

- **HDRIs** in `hdri/`: Quarry 01, Venice Sunset and Moonless Golf from [Poly Haven](https://polyhaven.com), CC0.
- **C/C++ libraries** in `mcrt.exe`: GLFW (zlib), Dear ImGui, tinygltf, stb, nlohmann/json, GLM, miniz, cpp-httplib (MIT).
- **mcschemora.exe:** mcschemora itself is MIT. It embeds data under other terms: block geometry (MPL-2.0), Mojang/PrismarineJS entity geometry, and Minecraft Wiki sprites. CMake rebuilds mcschemora's own notice set into `licenses/mcschemora/`, exactly as its official distribution ships it.
- **Rust crates compiled into mcschemora.exe:** listed in `third_party/licenses/mcschemora-rust-crates.txt`, all MIT, ISC, Unicode, Apache-2.0, CDLA-Permissive-2.0 or BSD-3. After changing `MCRT_MCSCHEMORA_TAG`, regenerate the list with `tools/update_rust_licenses.ps1` (or `.sh`), which uses `cargo-about`.
- **NVIDIA:**
  - The DLSS SDK (static library and `nvngx_dlssd.dll`) and the OptiX headers are under NVIDIA's licenses. They aren't in the repo and aren't covered by MIT.
  - The DLSS SDK license requires attributing its use in the app's *About* box, which is in the panel.
  - Using NVIDIA logos in marketing needs NVIDIA's approval.
- **Minecraft assets** aren't redistributed; mcschemora downloads them on first use.
- **Inspiration:** three effects are modelled on Minecraft shader packs, with thanks to their authors: the stylized clouds on [Rethinking Voxels](https://modrinth.com/shader/rethinking-voxels) by gri573, the edge highlight on the "Dungeons" mode of [Super Duper Vanilla](https://modrinth.com/shader/super-duper-vanilla) by Eldeston, and the volumetric light on [Sildur's Vibrant Shaders](https://sildurs-shaders.github.io) by Sildur. mcrt doesn't ship these packs.
- **Texture packs** aren't redistributed either: each one belongs to its authors and is used under its own terms (Vanilla Mashup is All Rights Reserved and Bare Bones forbids reuploads). Download them from their official pages: [Bare Bones PBR](https://www.curseforge.com/minecraft/texture-packs/bare-bones-pbr-x128), [Vanilla Mashup (PBR)](https://modrinth.com/resourcepack/vanilla-mashup-pbr). The `texture-packs/` folder is gitignored.
</details>
