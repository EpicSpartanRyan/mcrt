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

Verified on his machine: radius-2048 worlds render correctly. All 7
project MCP servers connect in Claude Code; `mcrt` only connects while
the app is open (Reconnect it from the MCP panel after opening mcrt).

## Open items

- RAG: after #12, run `RAG: Build (resume)` (optix-docs,
  nlohmann-json-docs) and `RAG: Re-ingest one source` → `cmake-docs`.
  Confirm OptiX downloads through the curl.exe fallback.
- `atuin setup` to enable PowerShell history capture (optional).
- Export features: render passes + ZIP + PSD, with OptiX AOV denoise.
- Harden export when VRAM is almost full.
- Ideas not started: live link with the game, LabPBR textures,
  volumetric clouds, tiled export above 4K, NTC texture compression,
  geometric LOD.
