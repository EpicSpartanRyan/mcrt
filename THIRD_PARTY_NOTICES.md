# Third-party notices

The MIT license in [`LICENSE`](LICENSE) covers **mcrt's own source code only**. Release packages
(the portable ZIP and the installer) also contain or embed the third-party components below. Each
one stays under its own terms. The MIT license does not relicense any of them, and does not
relicense any NVIDIA SDK component. Full license texts ship in the package's `licenses/` folder.

**NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.**
Minecraft is a trademark of Mojang Synergies AB. See the
[Minecraft EULA](https://www.minecraft.net/en-us/eula) and
[usage guidelines](https://www.minecraft.net/en-us/usage-guidelines).

## Inside `mcrt.exe`

| Component | Version | License | Package file |
|---|---|---|---|
| [GLFW](https://www.glfw.org) | 3.4 | zlib | `licenses/glfw-zlib.txt` |
| [Dear ImGui](https://github.com/ocornut/imgui) | 1.91.9 | MIT | `licenses/dear-imgui-MIT.txt` |
| [cpp-httplib](https://github.com/yhirose/cpp-httplib) | 0.71.0 | MIT | `licenses/cpp-httplib-MIT.txt` |
| [tinygltf](https://github.com/syoyo/tinygltf) | 2.9.6 | MIT | `licenses/tinygltf-MIT.txt` |
| [stb_image / stb_image_write](https://github.com/nothings/stb) (via tinygltf) | | MIT or public domain | `licenses/stb.txt` |
| [nlohmann/json](https://github.com/nlohmann/json) (via tinygltf) | 3.10.4 | MIT | `licenses/nlohmann-json.txt` |
| [GLM](https://github.com/g-truc/glm) | 1.0.1 | MIT (Happy Bunny / MIT) | `licenses/glm-MIT.txt` |
| [miniz](https://github.com/richgel999/miniz) | 3.0.2 | MIT | `licenses/miniz-MIT.txt` |
| [tinyexr](https://github.com/syoyo/tinyexr) | 1.0.13 | BSD-3-Clause | `licenses/tinyexr-BSD-3-Clause.txt` |
| NVIDIA DLSS SDK (NGX static library) | 310.9.16 | NVIDIA DLSS SDK license | `licenses/nvidia-dlss-sdk.txt` |
| NVIDIA OptiX SDK headers (compiled in; OptiX itself is loaded from the driver) | 9.1 | NVIDIA proprietary | `licenses/nvidia-optix.txt` |
| [NVIDIA SHaRC](https://github.com/NVIDIA-RTX/SHARC) (RTX Global Illumination SDK) shader headers, compiled into `shaders/pathtrace_sharc.comp.spv` and `shaders/sharc_*.comp.spv` | 1.6.5.0 | NVIDIA RTX SDKs license | `licenses/nvidia-rtx-sdk-sharc.txt` |

## Shipped next to `mcrt.exe`

| Component | License | Package file |
|---|---|---|
| `nvngx_dlssd.dll`: NVIDIA DLSS Ray Reconstruction runtime | NVIDIA DLSS SDK license | `licenses/nvidia-dlss-sdk.txt` |
| `mcschemora.exe`: [mcschemora](https://github.com/tiltedlabs-ai/mcschemora) v0.3.1 CLI, built from source | MIT | `licenses/mcschemora/LICENSE`, `licenses/mcschemora/NOTICE` |
| Data embedded in `mcschemora.exe`: special block geometry | MPL-2.0 (source: `data/block-models/models.json` in mcschemora v0.3.1) | `licenses/mcschemora/block-models/` |
| Data embedded in `mcschemora.exe`: entity geometry | Mojang Minecraft asset terms + PrismarineJS MIT | `licenses/mcschemora/entity-models/` |
| Data embedded in `mcschemora.exe`: Minecraft Wiki sprites | Per-file credits and terms | `licenses/mcschemora/wiki-sprites/ATTRIBUTION.json` |
| Data embedded in `mcschemora.exe`: catalogs, recipes, material values | See the source records | `licenses/mcschemora/{catalogs,recipes,material-values,runtime-data}/SOURCE.md` |
| Rust crates compiled into `mcschemora.exe` | MIT / Apache-2.0 / other permissive licenses | `licenses/mcschemora-rust-crates.txt` |
| `hdri/quarry_01_1k.hdr`: [Quarry 01](https://polyhaven.com/a/quarry_01), Poly Haven | CC0 1.0 (public domain) | `licenses/hdri-CC0.txt` |
| `hdri/venice_sunset_1k.hdr`: [Venice Sunset](https://polyhaven.com/a/venice_sunset) by Greg Zaal, Poly Haven | CC0 1.0 (public domain) | `licenses/hdri-CC0.txt` |
| `hdri/moonless_golf_1k.hdr`: [Moonless Golf](https://polyhaven.com/a/moonless_golf), Poly Haven | CC0 1.0 (public domain) | `licenses/hdri-CC0.txt` |
| UI sounds embedded in `mcrt.exe` (camera shutter by SecureSubset, pencil writing by Tomoyo Ichijouji, via Freesound) | CC0 1.0 (public domain) | `licenses/sounds-CC0.txt` |

The `licenses/mcschemora/` folder reproduces mcschemora's own notice set, which its Python
distribution also ships. It is generated at build time from mcschemora's source, the same way
upstream does it.

The bundled HDRIs are the 1K versions from [Poly Haven](https://polyhaven.com), whose assets are
all CC0: they can be redistributed and used commercially, with no attribution required (credited
here anyway).

## Not included

- **Minecraft textures and models** are not redistributed. mcschemora downloads them the first
  time you convert something, from [PrismarineJS/minecraft-assets](https://github.com/PrismarineJS/minecraft-assets)
  and [PrismarineJS/minecraft-data](https://github.com/PrismarineJS/minecraft-data), and caches
  them on your machine.
- **CUDA**: only the `cuda.h` header is used at build time. The CUDA driver is loaded from the
  NVIDIA driver at runtime.
- The **Vulkan loader** (`vulkan-1.dll`) comes with the GPU driver.

## Attribution

This application uses **NVIDIA DLSS** (DLSS SDK, Ray Reconstruction) and **NVIDIA OptiX™**.
NVIDIA, DLSS, OptiX and RTX are trademarks of NVIDIA Corporation.

## Algorithms (references, no code copied)

- PCG hash for GPU random numbers: Jarzynski & Olano, *Hash Functions for GPU Rendering*, JCGT 2020.
- Orthonormal basis: Duff et al., *Building an Orthonormal Basis, Revisited*, JCGT 2017.
- ACES filmic approximation: K. Narkowicz, 2015.
- ReSTIR DI: Bitterli et al., *Spatiotemporal reservoir resampling for real-time ray tracing with dynamic
  direct lighting*, SIGGRAPH 2020. Own implementation (biased variant), not RTXDI code.
- Tone-mapping curve: T. Lottes, *Advanced Techniques and Optimization of HDR Color Pipelines*, GDC 2016.
- The DLSS-RR and OptiX integration follows the approach of
  [nvpro-samples/vk_gltf_renderer](https://github.com/nvpro-samples/vk_gltf_renderer) (Apache-2.0).
  It was used as a reference only; no code was copied.
