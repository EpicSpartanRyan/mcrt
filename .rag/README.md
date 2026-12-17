# Docs RAG — mcrt

Local retrieval over the official documentation for mcrt's exact
dependency versions, so the agent answers Vulkan/DLSS/OptiX/SHaRC/
ImGui questions from the docs instead of from memory. Qdrant holds
the vectors; Ollama embeds (`nomic-embed-text`, 768-dim); search is
hybrid (dense + BM25, RRF fusion) with int8 quantization.

## Sources (19)

Registry: `.rag/docs/sources.json` — the single source of truth.
Clone sources are pinned by tag + full SHA to the versions in
`cmake/Dependencies.cmake` (GLFW 3.4, GLM 1.0.1, ImGui 1.91.9,
miniz 3.0.2, cpp-httplib 0.71.0, tinygltf 2.9.6, SHaRC 1.6.5.0,
DLSS 310.9.16, mcschemora 0.3.1). Fetch sources are llms.txt
(mcschemora, Qdrant), CMake reStructuredText, OptiX 9 HTML guide
and minecraft.wiki format pages. Bump the registry together with
the dependency.

Library documentation only — never repo code, schematics, worlds
or Minecraft assets.

## Build / query

VS Code tasks: **RAG: Build**, **RAG: Re-ingest one source**,
**RAG: Start Qdrant**, **RAG: Query**. Under the hood
`.rag/build-rag.ps1` → `.rag/build-rag.py` (Windows-native Qdrant
binary, sha256-verified, no Docker). State:
`%USERPROFILE%\.mcrt-rag` (binary, venv, logs); staged docs and
Qdrant data in `.rag/docs/sources/` + `.rag/docs/qdrant/`
(gitignored). The docs-rag MCP server
(`.rag/query-rag-mcp.py`) exposes `query_docs` and `get_doc`.
