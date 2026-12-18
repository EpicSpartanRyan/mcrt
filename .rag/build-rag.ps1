# Build the mcrt docs RAG (Windows native, no Docker).
# Thin wrapper: finds Python, delegates to build-rag.py.
# Usage: powershell -ExecutionPolicy Bypass -File .rag\build-rag.ps1 [-Resume] [-Only slug] [-StartOnly] [-Optional]
# -Optional (used by "Initial setup"): a failure (no Python, Ollama not
# running, ...) prints a warning and exits 0 so the setup still succeeds.
param([switch]$Resume, [string]$Only, [switch]$StartOnly, [switch]$Optional)
$ErrorActionPreference = "Stop"

function Skip-Optional([string]$why) {
    Write-Warning "RAG not built: $why"
    Write-Warning "The rest of the setup is fine. mcrt builds and runs without the RAG; only the docs-rag MCP tools need it."
    Write-Warning "If only some sources failed, the rest are indexed: retry them with the 'RAG: Build (resume)' task."
    Write-Warning "If nothing was built, check Ollama is running (ollama serve) and run 'RAG: Build'."
    exit 0
}

try {
    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py) { $py = Get-Command py -ErrorAction SilentlyContinue }
    if (-not $py) { throw "Python not found. Install it: winget install Python.Python.3.12" }
    $argsList = @("$PSScriptRoot\build-rag.py")
    if ($Resume) { $argsList += "--resume" }
    if ($Only) { $argsList += @("--only", $Only) }
    if ($StartOnly) { $argsList += "--start-only" }
    & $py.Source @argsList
    $code = $LASTEXITCODE
} catch {
    if ($Optional) { Skip-Optional $_.Exception.Message }
    throw
}
if ($code -ne 0 -and $Optional) { Skip-Optional "build-rag.py exited with code $code (see the messages above)" }
exit $code
