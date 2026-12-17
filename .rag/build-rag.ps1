# Build the mcrt docs RAG (Windows native, no Docker).
# Thin wrapper: finds Python, delegates to build-rag.py.
# Usage: powershell -ExecutionPolicy Bypass -File .rag\build-rag.ps1 [-Resume] [-Only slug] [-StartOnly]
param([switch]$Resume, [string]$Only, [switch]$StartOnly)
$ErrorActionPreference = "Stop"
$py = Get-Command python -ErrorAction SilentlyContinue
if (-not $py) { $py = Get-Command py -ErrorAction SilentlyContinue }
if (-not $py) { throw "Python not found. Install it: winget install Python.Python.3.12" }
$argsList = @("$PSScriptRoot\build-rag.py")
if ($Resume) { $argsList += "--resume" }
if ($Only) { $argsList += @("--only", $Only) }
if ($StartOnly) { $argsList += "--start-only" }
& $py.Source @argsList
exit $LASTEXITCODE
