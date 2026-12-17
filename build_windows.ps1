# Build completo en Windows desde una consola (lo mismo que las tareas de VS Code
# "Initial setup" + "Build", sin abrir la app):
#   powershell -ExecutionPolicy Bypass -File build_windows.ps1            # con DLSS-RR y OptiX
#   powershell -ExecutionPolicy Bypass -File build_windows.ps1 -NoNvidia  # solo path tracer
param([switch]$NoNvidia)
$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

$setupArgs = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "tools\setup_windows.ps1")
if ($NoNvidia) { $setupArgs += "-NoNvidia" }
& powershell @setupArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_and_run.ps1 -NoRun
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "Prueba: build\Release\mcrt.exe build\Release\samples\demo_house.schem"
