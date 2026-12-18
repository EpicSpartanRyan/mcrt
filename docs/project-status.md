# Project status and handoff

Context for a new agent session (Claude Code in VS Code, Cline, a cloud
session). Keep it short and current: update it when a PR lands or a
decision changes.

## How Ryan works

- Talk to him in Spanish. Code, comments, commits and docs stay in English
  unless the file is already Spanish (UI strings, task details).
- Commands go one per code block, so each one copies cleanly.
- Every change goes through a branch and a PR to `master`; he merges
  them himself. Don't push to `master`.
- Be fast and direct. Short answers that say what changed and what he has to do next.
- Hardware: Windows 11, RTX 3060 12 GB. Large worlds (radius 2048) use
  nearly all of the VRAM, so close Ollama while measuring or rendering
  big scenes.
- Nothing faked: no invented status, no silent fallbacks, numbers come
  from measurements (see `skills/measure-before-claiming`).

## What's done (merged PRs)

| PR | What |
|---|---|
| #1 | VS Code tasks (Initial setup / Build / Package), DLSS jitter |
| #2 | README in English |
| #3 | Native mcschemora CLI + C++ Anvil world reader, portable ZIP + installer, Windows CI |
| #4 | Licensing, `THIRD_PARTY_NOTICES.md` |
| #5 | HDRI lighting |
| #6 | MCP server (`127.0.0.1:47800/mcp`, `--mcp-stdio` bridge) and the IA button |
| #7 | DLSS 4.5 Ray Reconstruction preset selector, SHaRC radiance cache, ReSTIR |
| #8 | Big worlds: tiled conversion without the 16.7M-cell limit; copyable errors |
| #9 | VRAM: 16-byte vertices, chunked compacted BLAS, budget check, GpuToCpu memory-type fix |
| #10 | Greedy meshing (merges randomly rotated blocks, rotation re-applied by hash in the shader) |
| #11 | Review of the Muse agentic-flow commit: Claude Code support (`.claude/`, `.mcp.json`), skill hash fixes, leftovers removed; RAG step in Initial setup only warns |
| #12 | RAG sources fixed (nlohmann path, OptiX TLS via curl.exe, CMake FetchContent) and the `RAG: Build (resume)` task |
| #13 | atuin MCP started by full path (winget PATH not visible to VS Code) |
| #15 | PNG export when VRAM is almost full: VRAM estimate vs `VK_EXT_memory_budget` before starting, ReSTIR reduced (3 of 6 buffers) or off for export and said in the UI, out-of-memory shown as a copyable error instead of closing the app. Test env vars: `MCRT_VRAM_LIMIT_MB` (fake free VRAM), `MCRT_VRAM_BALLAST_MB` (really fill VRAM) |
| `rag-optix-autostart` | docs-rag starts Qdrant itself when it is not running (`.rag/rag_qdrant.py`, shared with `build-rag.py`); optix-docs is now the OptiX 9.1.0 headers + programming guide PDF (the HTML guide needed JavaScript and only staged its index); JS-only pages are rejected; re-ingest deletes a source's old points; `query_docs` description listed another project's stack (Next.js, Prisma...) |

| `master` (uncommitted) | **Zone selector**: dropping or opening (Ctrl+O) a `.schem`/`.litematic`/`.nbt`/`.mcstructure` or a world `.zip` opens *Elegir zona*, a 2D top-down map (mcschemora `render --elevation 90`, framed exactly with black-concrete corner markers) where a rectangle is dragged. Worlds: surface per region (`WorldSurfaceReader`), cached per region, nearest-to-spawn first; selection is now a rectangle (`--zone X0 Z0 X1 Z1`). Schematics: normalized to Sponge v3 and cropped (`cropSchem`) when the zone is smaller. Startup argument and MCP `open_file` skip the dialog. New headless `--map out.png`. Code: `src/convert/TopDownMap.*`, `src/ui/ZoneSelector.*` |

Verified on his machine: radius-2048 worlds render correctly. All 7
project MCP servers connect in Claude Code; `mcrt` only connects while
the app is open (Reconnect it from the MCP panel after opening mcrt).

## Open items

- `atuin setup` to enable PowerShell history capture (optional).
- Export features: render passes + ZIP + PSD, with OptiX AOV denoise.
- Export hardening: confirm on a real radius-2048 world (only verified with
  `demo_world` + `MCRT_VRAM_BALLAST_MB`). OptiX running out of memory at
  export size could not be forced on the RTX 3060 (WDDM pages instead of
  failing); after an export with OptiX, ~0.9 GB stays in use (not checked
  against master).
- Zone selector, not verified yet: the interactive drag/zoom/pan and drag & drop
  (only screenshots with the dialog opened from the command line), the
  schematic dialog on screen, a big world map (only `demo_world`, 4 regions),
  `.litematic`/`.mcstructure` input, and the Nether/End maps.
- VRAM, not covered yet: turning DLSS-RR/OptiX on *after* loading a scene that
  left little VRAM is not re-planned (the image budget is chosen at load time
  with the denoiser setting of that moment). Leaf culling makes canopies
  slightly brighter/flatter close up (`MCRT_KEEP_LEAF_FACES=1` disables it);
  maybe a UI option.
- Water shader (cozy/anime + realistic styles, ocean plane): verified with
  headless renders on `demo_house.schem` and `demo_world.zip` only (not MD.zip),
  plus OptiX headless. Not verified: DLSS-RR on screen with the new water (the
  guides use the wave normal and roughness 0), the UI panel by hand, and the
  look with HDRI lighting. Sparkles and foam only run on camera paths. Water
  isn't animated (the waves would restart accumulation every frame).
- Ideas not started: live link with the game, LabPBR textures,
  volumetric clouds, tiled export above 4K, NTC texture compression,
  geometric LOD.
