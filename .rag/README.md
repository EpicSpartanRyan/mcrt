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
DLSS 310.9.16, OptiX 9.1.0, mcschemora 0.3.1). Fetch sources are
llms.txt (mcschemora, Qdrant), CMake reStructuredText, the OptiX 9.1
programming guide PDF (sha256-pinned, text extracted with pypdf by
`.rag/pdf_to_text.py`, one section per page) and minecraft.wiki
format pages. HTML pages that only load with JavaScript ("Page
cannot be loaded", "JavaScript is disabled", ...) are rejected
instead of staged; use a PDF, headers or a .txt for those. Bump the
registry together with the dependency.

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

Qdrant does not have to be started by hand after a reboot:
`query_docs` checks it first and, if nothing answers on
localhost:6333, starts it with `.rag/rag_qdrant.py` (same code as
**RAG: Start Qdrant**, a lock file so two MCP servers never start
two) and says so in its reply. Startup takes ~18 s on the RTX 3060
machine. It never downloads: if `qdrant.exe` is missing, run
**RAG: Build** once. Ollama is not started.

Re-ingesting a source deletes all of its old points first, so
removed or shortened files leave no stale chunks.
