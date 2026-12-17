# Build completo en Windows (Visual Studio 2022 + Vulkan SDK + Python con mcschemora).
#   powershell -ExecutionPolicy Bypass -File build_windows.ps1            # con DLSS-RR y OptiX
#   powershell -ExecutionPolicy Bypass -File build_windows.ps1 -NoNvidia  # solo path tracer
param([switch]$NoNvidia)
$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

if (-not $env:VULKAN_SDK) { throw "Instala el Vulkan SDK (https://vulkan.lunarg.com) y abre una consola nueva." }
python -m pip install --upgrade mcschemora

$opts = @()
if (-not $NoNvidia) {
  & powershell -ExecutionPolicy Bypass -File tools\fetch_sdks.ps1
  $opts += "-DMCRT_WITH_DLSS=ON"
  if ($env:CUDA_PATH -and (Test-Path "$env:CUDA_PATH\include\cuda.h")) {
    $opts += "-DMCRT_WITH_OPTIX=ON"
    $opts += "-DMCRT_CUDA_INCLUDE=$env:CUDA_PATH\include"
  } else {
    Write-Warning "CUDA Toolkit no encontrado (CUDA_PATH): se compila sin el denoiser OptiX."
  }
}
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 @opts
cmake --build build --config Release --parallel
Write-Host "`nListo: build\Release\mcrt.exe"
Write-Host "Prueba: build\Release\mcrt.exe build\Release\samples\demo_house.schem"
