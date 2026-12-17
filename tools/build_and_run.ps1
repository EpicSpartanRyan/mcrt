# Tarea de VS Code "Build": compila mcrt en Release y lo abre con una escena.
#   powershell -ExecutionPolicy Bypass -File tools\build_and_run.ps1                     # escena de ejemplo
#   powershell -ExecutionPolicy Bypass -File tools\build_and_run.ps1 -Scene casa.schem
#   powershell -ExecutionPolicy Bypass -File tools\build_and_run.ps1 -NoRun              # solo compilar
param([string]$Scene = "", [switch]$NoRun)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# PATH actualizado aunque las herramientas se hayan instalado con esta ventana ya abierta
$env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + [Environment]::GetEnvironmentVariable("Path", "User")

if (-not (Test-Path (Join-Path $root "build\CMakeCache.txt"))) {
  throw "No hay build configurado. Ejecuta primero la tarea 'Initial setup' (o tools\setup_windows.ps1)."
}

& cmake --build build --config Release --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$exe = Join-Path $root "build\Release\mcrt.exe"
if (-not (Test-Path $exe)) { throw "No se generó $exe" }
Write-Host "`nCompilado: $exe" -ForegroundColor Green
if ($NoRun) { return }

if (-not $Scene) { $Scene = Join-Path $root "build\Release\samples\demo_house.schem" }
Write-Host "Abriendo $Scene (cierra la ventana de mcrt para terminar la tarea)`n"
& $exe $Scene
