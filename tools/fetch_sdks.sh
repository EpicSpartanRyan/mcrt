#!/usr/bin/env bash
# Igual que fetch_sdks.ps1 para Linux: DLSS SDK (include + libs Linux) y headers OptiX en external/.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$root/external"
if [ ! -f "$root/external/DLSS/include/nvsdk_ngx_helpers_dlssd_vk.h" ]; then
  git clone --filter=blob:none --no-checkout --sparse https://github.com/NVIDIA/DLSS.git "$root/external/DLSS"
  git -C "$root/external/DLSS" sparse-checkout set --no-cone '/include/*' '/lib/Linux_x86_64/*.a' '/lib/Linux_x86_64/rel/*' '/LICENSE.txt'
  git -C "$root/external/DLSS" checkout v310.9.16
fi
if [ ! -f "$root/external/optix-dev/include/optix.h" ]; then
  git clone --depth 1 --branch v9.1.0 https://github.com/NVIDIA/optix-dev.git "$root/external/optix-dev"
fi
echo "SDKs en $root/external"
