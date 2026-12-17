# Tarea de VS Code "Package": compila en Release y genera en build\ el ZIP portable y el
# instalador NSIS (mcrt-<versión>-Windows-x64.zip / .exe). Instala NSIS con winget si falta.
#   powershell -ExecutionPolicy Bypass -File tools\package.ps1
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + [Environment]::GetEnvironmentVariable("Path", "User")

if (-not (Test-Path (Join-Path $root "build\CMakeCache.txt"))) {
  throw "No hay build configurado. Ejecuta primero la tarea 'Initial setup' (o tools\setup_windows.ps1)."
}

$nsis = @("${env:ProgramFiles(x86)}\NSIS\makensis.exe", "$env:ProgramFiles\NSIS\makensis.exe") | Where-Object { Test-Path $_ }
if (-not $nsis -and -not (Get-Command makensis -ErrorAction SilentlyContinue)) {
  Write-Host "Instalando NSIS (para el instalador .exe)..."
  & winget install --id NSIS.NSIS -e --accept-package-agreements --accept-source-agreements
  # CMake guarda en caché que no encontró makensis: se vuelve a configurar para que lo detecte
  & cmake -U MAKENSIS_EXECUTABLE build | Out-Null
}

& cmake --build build --config Release --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Push-Location build
try {
  & cpack -C Release
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} finally {
  Pop-Location
}
Write-Host "`nPaquetes generados:" -ForegroundColor Green
Get-ChildItem (Join-Path $root "build") -Filter "mcrt-*-Windows-x64.*" | ForEach-Object { Write-Host "  $($_.FullName)" }
