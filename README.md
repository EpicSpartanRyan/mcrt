# mcrt: real-time path tracing for Minecraft

`mcrt` opens Minecraft schematics (`.schem`, `.schematic`, `.litematic`, `.nbt`) and Java world
zones (`.zip`), converts them to GLB with [mcschemora](https://pypi.org/project/mcschemora/), and
renders them with **progressive path tracing** using Vulkan ray queries. On RTX GPUs this runs on
the RT cores, with optional **DLSS Ray Reconstruction** and **OptiX denoising**.

C++20 · CMake · Vulkan 1.3 · GLFW · Dear ImGui · tinygltf · GLM

| | |
|---|---|
| ![Window](docs/ventana_ui.jpg) | ![Schematic](docs/casa_dia.jpg) |
| ![World zone at sunset](docs/mundo_atardecer.jpg) | ![Night, emissive lighting only](docs/casa_noche.jpg) |

## Quick start (Windows + VS Code)

1. Open the repo folder in VS Code (the one containing `CMakeLists.txt`).
2. Run *Terminal → Run Task… →* **Initial setup**. You only need it once. It installs anything missing and configures CMake (details below).
3. Press **Ctrl+Shift+B** (**Build**). It builds `build\Release\mcrt.exe` and opens the sample scene.

Then drag a `.schem` or a world `.zip` onto the window, or press **Ctrl+O**.

> Tested on Windows 11 with an **RTX 3060**: about 16 ms/frame at 2619×1378 (16 samples/frame, 8 bounces), with DLSS-RR and OptiX working.

<details>
<summary><b>What "Initial setup" does</b></summary>

`tools/setup_windows.ps1` can be re-run safely; anything already installed is skipped.

- Installs missing tools with `winget`: CMake, Git, Python, Vulkan SDK, Visual Studio Build Tools with the C++ workload, and the CUDA Toolkit. If Visual Studio is installed **without** C++, it adds the workload (plain `winget` would skip it).
- Installs `mcschemora` with pip.
- On NVIDIA GPUs, downloads the DLSS SDK (v310.9.16) and OptiX 9.1 headers into `external/`.
- Configures CMake in `build\` for your Visual Studio version (2022 or 2026), enabling DLSS-RR and OptiX when available.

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
- Python 3.10+ with `pip install mcschemora`.
- A GPU with `VK_KHR_ray_query` (RTX 20 series or newer).
- For OptiX, the CUDA Toolkit (only `cuda.h` is used).

```powershell
python -m pip install mcschemora
powershell -ExecutionPolicy Bypass -File tools\fetch_sdks.ps1     # optional: DLSS SDK + OptiX headers
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DMCRT_WITH_DLSS=ON -DMCRT_WITH_OPTIX=ON -DMCRT_CUDA_INCLUDE="$env:CUDA_PATH\include"
cmake --build build --config Release --parallel
.\build\Release\mcrt.exe .\build\Release\samples\demo_house.schem
```

| Option | Default | Purpose |
|---|---|---|
| `MCRT_WITH_DLSS` | OFF | DLSS Ray Reconstruction (links `nvsdk_ngx_d.lib`, copies `nvngx_dlssd.dll`) |
| `MCRT_DLSS_SDK_DIR` | `external/DLSS` | DLSS SDK root |
| `MCRT_NGX_APP_ID` | `0x12345678ABCDEF01` | NGX application ID (NVIDIA's test ID; request your own to ship) |
| `MCRT_WITH_OPTIX` | OFF | OptiX denoiser (headers only; CUDA and OptiX load from the driver) |
| `MCRT_OPTIX_DIR` | `external/optix-dev` | OptiX headers |
| `MCRT_CUDA_INCLUDE` | auto | Folder containing `cuda.h` |

Without the SDKs the project still builds. The UI then shows DLSS-RR and OptiX as "not compiled", with the reason.

**Troubleshooting:** *"could not find any instance of Visual Studio"* means the C++ workload is missing. Add it in Visual Studio Installer, delete `build\`, and configure again.

**Linux:**
```bash
sudo apt install cmake g++ libvulkan-dev glslang-tools libglfw3-dev zenity
pip install mcschemora && cmake -S . -B build && cmake --build build -j
```
</details>

<details>
<summary><b>Usage: controls, panel and headless mode</b></summary>

| Input | Action |
|---|---|
| Left drag | Orbit |
| Left click (no drag) | Focus at that point (for depth of field) |
| Right / middle drag | Pan |
| Wheel | Zoom |
| WASD / QE (Shift ×4) | Move the pivot |
| F · Tab · P | Frame scene · hide panel · quick screenshot |

**Panel** (every change applies live):
- **Sun and sky:** time of day, sun azimuth, intensity, color and size, automatic tint by time of day, sky colors.
- **Image:** exposure, contrast, saturation, vibrance, gamma, and the tonemapper (ACES, adjustable HDR curve, Reinhard). These don't restart accumulation.
- **Fog:** volumetric, with light shafts.
- **Tracing:** bounces (1–8), samples per frame, sample limit, internal resolution, emissives, reflective water.
- **Denoisers:** DLSS-RR and OptiX.
- **Camera:** FOV, aperture, focus.
- **Export and presets:** PNG export up to 4K, JSON presets (examples in `presets/`).

Accumulation restarts when the camera or any tracing setting changes.

Scenes are converted in the background with `python tools/mcrt_convert.py in.schem out.glb`, which is equivalent to `mcschemora render in.schem out.glb`. The GLB is cached in `%TEMP%\mcrt_cache`.

**Headless:**
```powershell
mcrt.exe --headless --input house.schem --out render.png --width 3840 --height 2160 --spp 1024 --preset presets\atardecer.json
```
</details>

<details>
<summary><b>Java worlds (.zip)</b></summary>

Dropping a world `.zip` opens a dialog. Pick the center X/Z, radius, Y range and dimension. `tools/anvil.py` reads `level.dat` and the `.mca` region files straight from the zip. Supported formats: 1.18+ (`sections/block_states`) and 1.13–1.17. The selected box is written into a mcschemora schematic and exported through the same GLB path as `.schem` files.

```
python tools/mcrt_world.py convert world.zip zone.glb --center X Z --radius R --ymin A --ymax B [--save-schem zone.schem]
```

Not supported: pre-1.13 worlds, LZ4-compressed chunks, block entities. So far it has only been tested with the synthetic world in `samples/demo_world.zip`.
</details>

<details>
<summary><b>Minecraft materials</b></summary>

- **Textures:** sRGB atlas with nearest filtering.
- **Alpha test** (leaves, plants, clear glass): evaluated per texel while rays traverse the scene, including shadow rays.
- **Stained glass, ice:** thin dielectric (Fresnel reflection or tinted pass-through), so shadows come out colored.
- **Water:** IOR 1.333 with Fresnel, refraction and Beer–Lambert absorption, plus a turbidity term for the familiar blue look.
- **Emissive blocks** (see `src/scene/BlockMaterials.cpp`): glowstone, lava, sea lantern, froglights and similar emit from the whole block; lanterns, torches, campfires, candles and similar emit only from their bright texels. They are sampled as real light sources (power-based next-event estimation with MIS).
- **Biome tints:** taken from the GLB when present; otherwise the plains-biome defaults are used.
</details>

<details>
<summary><b>DLSS Ray Reconstruction and OptiX</b></summary>

Both are toggled under **Denoisers**. Each one shows its status, and the exact reason when it isn't available.

- **DLSS-RR:**
  - Traces a few samples per frame without accumulating and reconstructs the image from the path tracer's guide buffers: diffuse and specular albedo, normals with roughness, linear depth and motion vectors.
  - *Internal resolution* is DLSS's input resolution.
  - The jitter sign defaults to the inverted convention, which is the one verified on the RTX 3060. If the image shimmers on other hardware, set `MCRT_DLSS_JITTER_SIGN=1`.
- **OptiX:** denoises the accumulated image using albedo and normal guides every N samples, and also when exporting a PNG.
</details>

<details>
<summary><b>Architecture</b></summary>

```
shaders/   pathtrace.comp (ray query path tracer), post.comp (tonemapping/grading), optix_pack.comp, shared.h
src/app/       window, render loop, input, export, headless mode
src/renderer/  Vulkan context, BLAS/TLAS, path tracer, DLSS-RR (NGX), OptiX (CUDA interop), PNG export
src/scene/     GLB loading, Minecraft block rules, camera
src/ui/        settings + JSON presets, ImGui panel
src/convert/   background conversion, process launching
tools/         mcschemora conversion, Anvil reader, setup/build/SDK scripts, sample generators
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
| Java worlds | ⚠️ Only with a synthetic world, not a real Minecraft save |
| Drag & drop, file dialogs | ⚠️ Share code with the command-line path, but weren't tested interactively |
</details>

<details>
<summary><b>Known limitations and roadmap</b></summary>

- Materials are Lambertian except water and glass. There are no metals and no LabPBR resource packs.
- Water and lava aren't animated.
- Lights are picked by global power, so small lights near a big lava pool stay noisy. A light tree or ReSTIR would fix this.
- Big world zones convert slowly (pure Python).
- The scene is a single flattened BLAS.
- OptiX waits for the Vulkan queue to go idle before each denoise; external semaphores would remove that wait.
- **Behind a TLS-intercepting proxy**, mcschemora can't download its data. Run `python tools/prefetch_mcschemora_cache.py --schem file.schem`, then convert in offline mode (a checkbox in the UI).
</details>

<details>
<summary><b>Licenses</b></summary>

mcrt code: MIT. Dependencies:
- mcschemora: MIT, plus its own asset licenses.
- GLFW: zlib. Dear ImGui, tinygltf and GLM: MIT.
- The DLSS SDK and OptiX are under NVIDIA licenses. They are not included and are downloaded by `tools/fetch_sdks.*`.
</details>
