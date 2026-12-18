# AGENTS.md — mcrt

Real-time Minecraft path tracer: C++20, CMake, Vulkan 1.3 ray query,
DLSS Ray Reconstruction and OptiX denoising (optional, NVIDIA SDKs),
SHaRC radiance cache (on by default), ReSTIR DI (own implementation),
Dear ImGui 1.91.9, GLFW 3.4, GLM 1.0.1, tinygltf 2.9.6, miniz 3.0.2,
cpp-httplib 0.71.0 (MCP server), mcschemora v0.3.1 Rust CLI for
.schem/.litematic/.nbt -> GLB conversion, native Anvil reader for
Java world .zip zones. Windows native; no devcontainer, no Docker.

Start with `docs/project-status.md`: how Ryan works (Spanish, one
command per block, PRs to master), what is done and what is open.

## Environment

- Everything runs through VS Code tasks — no manual commands.
  First time: "Initial setup" (toolchain + NVIDIA SDKs, then
  skills/MCP, then docs RAG build). "Build" is Ctrl+Shift+B and
  opens the sample scene; "Package" makes ZIP + installer.
- Dependencies come from FetchContent at the exact tags in
  `cmake/Dependencies.cmake`; DLSS/OptiX SDKs live in `external/`
  (gitignored), fetched by `tools/fetch_sdks.ps1`.
- Cline talks to local Ollama at `http://localhost:11434`, model
  `mellum-cline`, context 131072, timeout 900000. Plan and Act are
  the same model. Claude Code (v2.1.277+) reads this file natively
  as long as there is no `CLAUDE.md`; do not add one.
- Ollama and mcrt share the RTX 3060's 12 GB. Large worlds can use
  almost all of it, so do not run a big render and a local model at
  the same time when measuring VRAM or ms/frame.
- No test suite in-repo: verification is build + headless convert
  smoke (`--convert` on samples) + CI. Say plainly what was not
  verified on real NVIDIA hardware.

## Agent skills and MCP

- Skills: 16 in the committed `skills-lock.json` (3 local in
  `skills/`). The "Skills and MCP Servers: Install" task restores
  them into `.agents/skills/` (Cline) and links them into
  `.claude/skills/` (Claude Code); both are gitignored. Edit the
  local ones in `skills/` and update their `computedHash`.
  Read a skill's `SKILL.md` before using it.
- MCP servers: blackbox (VS Code diagnostics), code-review-graph,
  semble, semgrep, docs-rag, atuin (shell history) and mcrt itself
  (`http://127.0.0.1:47800/mcp`, only while the app is open — use it
  to drive renders and capture views instead of guessing). Source of
  truth: `.vscode/cline_mcp_settings.json` (with `{{HOME}}`-style
  placeholders). The install task merges it into Cline's settings
  and generates `.mcp.json` for Claude Code (gitignored, machine
  paths). Read-only tools are pre-approved for Claude Code in
  `.claude/settings.json`, mirroring Cline's `autoApprove`.
- Docs RAG: `.rag/`, collection `mcrt-docs` in Qdrant
  (localhost:6333), sources in `.rag/docs/sources.json`, pinned to
  the exact dependency versions above. Query the docs before
  guessing Vulkan/DLSS/OptiX/SHaRC/ImGui APIs. Library docs only,
  never repo code or Minecraft assets.

## Working discipline

- `ub-mode` is the umbrella discipline; `tdd`, `diagnosing-bugs`
  and `code-review` stay for depth. Overrides: the user decides
  when work is committed and pushed; action log once, at the end.
- Measure before claiming: ms/frame, VRAM and triangle counts come
  from real worlds/schematics on the RTX 3060, never estimates
  dressed as measurements. Verify the handover path end to end:
  build, run, headless convert, CI green after every push.
- Calibrate ImGui sliders against measured data (real scenes),
  defaults included — a slider whose range does nothing is a bug.
- No fake DLSS/OptiX/SHaRC status and no silent fallbacks: if a
  denoiser or cache is not active, the UI and the report say so with
  the reason.
- Versioning x.y.z; commit format `vX.Y.Z: <lowercase summary>`
  for releases, conventional commits otherwise.

## Architecture notes

- `shaders/` GLSL compute (pathtrace, post, optix_pack, ReSTIR,
  SHaRC variants) -> SPIR-V via glslangValidator, vulkan1.3.
- `src/renderer/` Vulkan context, BLAS/TLAS, path tracer, DLSS-RR
  guide buffers, OptiX interop. `src/scene/` GLB loading, greedy
  meshing, block materials, camera. `src/convert/` mcschemora
  process, NBT, Anvil world reader. `src/mcp/` MCP server.
- Materials are Lambertian except water/glass; emissives are real
  light sources (NEE + MIS). Scene is chunked BLAS + TLAS.
- Third-party licenses are tracked in `THIRD_PARTY_NOTICES.md`;
  adding a dependency means updating it and the RAG sources.
