# Agentic flow (Claude / Cline)

Windows native, no devcontainer, no Docker. One task sets it all up:

**Terminal → Run Task → Initial setup** runs, in order:

1. **Setup: toolchain y SDKs** — existing `tools/setup_windows.ps1`
   (CMake, Git, Vulkan SDK, VS C++, Rust, CUDA, DLSS + OptiX SDKs).
2. **Skills and MCP Servers: Install** — `tools/install-agentic.ps1`:
   installs uv/Node/Python/Atuin via winget if missing, the
   blackbox-debug VS Code extension, skills from `skills-lock.json`
   into `.agents/skills/` (gitignored), merges MCP servers into
   Cline's settings, builds the code-review-graph index and warms
   Semble.
3. **RAG: Build** — `.rag/build-rag.ps1`: downloads pinned Qdrant
   1.20.2 Windows binary (sha256-verified) to
   `%USERPROFILE%\.mcrt-rag`, starts it on localhost:6333, stages
   the 19 documentation sources in `.rag/docs/sources.json`
   (pinned to the exact dependency versions in
   `cmake/Dependencies.cmake`), embeds with Ollama
   `nomic-embed-text` and upserts into the `mcrt-docs` collection
   (hybrid BM25+RRF, int8 quantization). Needs Ollama running.

Day to day: **RAG: Query**, **RAG: Re-ingest one source**,
**RAG: Start Qdrant** (after reboot). MCP servers: blackbox
(diagnostics), code-review-graph, semble, semgrep, docs-rag
(`query_docs`/`get_doc` over the RAG), atuin (shell history).

Local state, never committed: `.agents/`, `.rag/docs/sources/`,
`.rag/docs/qdrant/`, `%USERPROFILE%\.mcrt-rag` (binary, venv, logs).
