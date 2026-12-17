# Descarga el DLSS SDK (solo include/ y libs de Windows, sin los ~600 MB del repo completo)
# y los headers de OptiX en external/. Uso (PowerShell, desde la raíz del repo):
#     powershell -ExecutionPolicy Bypass -File tools\fetch_sdks.ps1
param([switch]$NoDlss, [switch]$NoOptix)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$ext = Join-Path $root "external"
New-Item -ItemType Directory -Force $ext | Out-Null

if (-not $NoDlss) {
  $d = Join-Path $ext "DLSS"
  if (-not (Test-Path (Join-Path $d "include\nvsdk_ngx_helpers_dlssd_vk.h"))) {
    Write-Host "Descargando DLSS SDK v310.9.16 (sparse)..."
    git clone --filter=blob:none --no-checkout --sparse https://github.com/NVIDIA/DLSS.git $d
    git -C $d sparse-checkout set --no-cone "/include/*" "/lib/Windows_x86_64/x64/*" "/lib/Windows_x86_64/rel/*" "/lib/Windows_x86_64/dev/*" "/LICENSE.txt" "/doc/DLSS-RR Integration Guide.pdf"
    git -C $d checkout v310.9.16
  }
  Write-Host "DLSS SDK: $d"
}

if (-not $NoOptix) {
  $o = Join-Path $ext "optix-dev"
  if (-not (Test-Path (Join-Path $o "include\optix.h"))) {
    Write-Host "Descargando headers de OptiX 9.1..."
    git clone --depth 1 --branch v9.1.0 https://github.com/NVIDIA/optix-dev.git $o
  }
  Write-Host "OptiX headers: $o"
}
