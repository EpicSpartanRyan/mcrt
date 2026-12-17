# Configuración inicial en Windows (tarea de VS Code "Initial setup").
# Instala lo que falte (CMake, Git, Vulkan SDK, C++ de Visual Studio, Rust y CUDA), descarga
# los SDKs de NVIDIA y deja configurado CMake en build\. Ya no hace falta Python.
# Se puede repetir sin problema: lo que ya está instalado se salta.
#
#   powershell -ExecutionPolicy Bypass -File tools\setup_windows.ps1            # todo
#   powershell -ExecutionPolicy Bypass -File tools\setup_windows.ps1 -NoNvidia  # sin DLSS-RR ni OptiX
#   powershell -ExecutionPolicy Bypass -File tools\setup_windows.ps1 -NoCuda    # DLSS-RR sí, OptiX no (no instala CUDA)
param([switch]$NoNvidia, [switch]$NoCuda)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

function Step($msg) { Write-Host "`n==> $msg" -ForegroundColor Cyan }
function Ok($msg) { Write-Host "    $msg" -ForegroundColor Green }

# Recarga PATH, VULKAN_SDK y CUDA_PATH del registro: los instaladores los cambian, pero
# esta consola (y la de VS Code) no los ve hasta reiniciarse.
function Update-SessionEnv {
  $machine = [Environment]::GetEnvironmentVariable("Path", "Machine")
  $user = [Environment]::GetEnvironmentVariable("Path", "User")
  $env:Path = "$machine;$user"
  foreach ($name in @("VULKAN_SDK", "CUDA_PATH")) {
    $val = [Environment]::GetEnvironmentVariable($name, "Machine")
    if (-not $val) { $val = [Environment]::GetEnvironmentVariable($name, "User") }
    if ($val) { Set-Item -Path "env:$name" -Value $val }
  }
}

function Test-Command($name) { [bool](Get-Command $name -ErrorAction SilentlyContinue) }

function Install-Winget($id, [string[]]$extra = @()) {
  if (-not (Test-Command "winget")) {
    throw "winget no está disponible. Instala 'App Installer' desde Microsoft Store y repite."
  }
  Write-Host "    winget install $id ..."
  $wargs = @("install", "--id", $id, "-e", "--accept-package-agreements", "--accept-source-agreements") + $extra
  & winget @wargs
  # winget devuelve código != 0 cuando ya está instalado y no hay actualización: no es un error.
  Update-SessionEnv
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
# Primer elemento de un array JSON. En Windows PowerShell 5.1, ConvertFrom-Json devuelve el
# array como un solo objeto (sin enumerar), así que se vuelve a enumerar explícitamente.
function First-JsonItem($lines) {
  $text = ($lines | Out-String).Trim()
  if (-not $text) { return $null }
  $parsed = $text | ConvertFrom-Json
  $items = @($parsed | ForEach-Object { $_ })
  if ($items.Count -gt 0) { return $items[0] }
  return $null
}
function Find-VsWithCpp {
  if (-not (Test-Path $vswhere)) { return $null }
  $json = & $vswhere -all -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json
  return First-JsonItem $json
}
function Find-AnyVs {
  if (-not (Test-Path $vswhere)) { return $null }
  return First-JsonItem (& $vswhere -all -products * -format json)
}

Update-SessionEnv
if ($root -match "OneDrive") {
  Write-Warning "El proyecto está dentro de OneDrive. Si la compilación falla con 'access denied' o 'file in use', muévelo fuera (p. ej. C:\dev\mcrt)."
}

# --- 1. Herramientas básicas -----------------------------------------------------------
Step "CMake y Git"
if (Test-Command "cmake") { Ok "CMake: $((cmake --version | Select-Object -First 1))" } else { Install-Winget "Kitware.CMake" }
if (Test-Command "git") { Ok "Git: $((git --version))" } else { Install-Winget "Git.Git" }
foreach ($tool in @("cmake", "git")) {
  if (-not (Test-Command $tool)) { throw "No encuentro '$tool' tras instalarlo. Cierra y abre VS Code y repite la tarea." }
}

# --- 2. Vulkan SDK ---------------------------------------------------------------------
Step "Vulkan SDK"
if ($env:VULKAN_SDK -and (Test-Path (Join-Path $env:VULKAN_SDK "Bin\glslangValidator.exe"))) {
  Ok "Vulkan SDK: $env:VULKAN_SDK"
} else {
  Install-Winget "KhronosGroup.VulkanSDK"
  if (-not $env:VULKAN_SDK) { throw "El Vulkan SDK no quedó instalado (falta VULKAN_SDK). Instálalo desde https://vulkan.lunarg.com y repite." }
}

# --- 3. Compilador de C++ (Visual Studio / Build Tools) ---------------------------------
Step "Compilador de C++ de Visual Studio"
$vs = Find-VsWithCpp
if (-not $vs) {
  $any = Find-AnyVs
  $setupExe = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\setup.exe"
  if ($any -and (Test-Path $setupExe)) {
    # Hay un Visual Studio sin el componente de C++: winget lo saltaría, así que se modifica.
    $workload = if ($any.productId -like "*BuildTools*") { "Microsoft.VisualStudio.Workload.VCTools" } else { "Microsoft.VisualStudio.Workload.NativeDesktop" }
    Write-Host "    Añadiendo C++ a '$($any.displayName)' (acepta el aviso de administrador de Windows)..."
    $p = Start-Process -FilePath $setupExe -Wait -PassThru -ArgumentList @(
      "modify", "--installPath", "`"$($any.installationPath)`"", "--add", $workload,
      "--includeRecommended", "--passive", "--norestart")
    Write-Host "    Visual Studio Installer terminó con código $($p.ExitCode)"
  } else {
    Write-Host "    Instalando Visual Studio Build Tools 2022 con C++ (~3 GB; acepta el aviso de administrador)..."
    Install-Winget "Microsoft.VisualStudio.2022.BuildTools" @("--override", "--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive --wait")
  }
  $vs = Find-VsWithCpp
}
if (-not $vs) {
  throw "No hay ningún Visual Studio con el compilador de C++. Abre 'Visual Studio Installer', pulsa Modificar y marca 'Desarrollo para el escritorio con C++'."
}
$major = [int]($vs.installationVersion.Split(".")[0])
$generator = switch ($major) {
  17 { "Visual Studio 17 2022" }
  18 { "Visual Studio 18 2026" }
  default { throw "Versión de Visual Studio no reconocida: $($vs.installationVersion)" }
}
Ok "$($vs.displayName) $($vs.installationVersion) -> generador '$generator'"

# --- 4. Rust (compila mcschemora, el conversor .schem -> GLB, como .exe nativo) -------------
Step "Rust (para compilar mcschemora)"
$cargoDir = Join-Path $env:USERPROFILE ".cargo\bin"
function Add-CargoPath {
  if (-not (Test-Command "cargo") -and (Test-Path (Join-Path $cargoDir "cargo.exe"))) { $env:Path = "$env:Path;$cargoDir" }
}
Add-CargoPath
if (-not (Test-Command "cargo")) {
  Install-Winget "Rustlang.Rustup"
  Add-CargoPath
}
if (-not (Test-Command "rustup") -and -not (Test-Command "cargo")) {
  throw "No encuentro Rust tras instalarlo. Cierra y abre VS Code y repite la tarea (o instala desde https://rustup.rs)."
}
if (Test-Command "rustup") {
  # Idempotente: asegura el toolchain estable (MSVC) que usa CMake para compilar mcschemora
  & rustup toolchain install stable --profile minimal
  if ($LASTEXITCODE -ne 0) { throw "rustup toolchain install stable falló" }
}
Ok "Rust: $((cargo --version))"

# --- 5. DLSS-RR y OptiX ----------------------------------------------------------------------
$cmakeOpts = @()
if (-not $NoNvidia) {
  Step "SDKs de NVIDIA (DLSS Ray Reconstruction y OptiX)"
  $nvidia = @(Get-CimInstance Win32_VideoController | Where-Object { $_.Name -match "NVIDIA" })
  if ($nvidia.Count -eq 0) {
    Write-Warning "No se detectó GPU NVIDIA: se compila solo el path tracer (sin DLSS-RR ni OptiX)."
  } else {
    Ok "GPU: $($nvidia[0].Name)"
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "fetch_sdks.ps1")
    if ($LASTEXITCODE -ne 0) { throw "fetch_sdks.ps1 falló" }
    $cmakeOpts += "-DMCRT_WITH_DLSS=ON"
    if (-not $NoCuda) {
      if (-not ($env:CUDA_PATH -and (Test-Path (Join-Path $env:CUDA_PATH "include\cuda.h")))) {
        Write-Host "    Instalando CUDA Toolkit (solo se usa cuda.h para OptiX; ~3 GB)..."
        Install-Winget "Nvidia.CUDA"
      }
      if ($env:CUDA_PATH -and (Test-Path (Join-Path $env:CUDA_PATH "include\cuda.h"))) {
        Ok "CUDA: $env:CUDA_PATH"
        $cmakeOpts += "-DMCRT_WITH_OPTIX=ON"
        $cmakeOpts += "-DMCRT_CUDA_INCLUDE=$(Join-Path $env:CUDA_PATH 'include')"
      } else {
        Write-Warning "No encuentro cuda.h: se compila sin el denoiser OptiX (DLSS-RR sí)."
      }
    }
  }
}

# --- 6. Configurar CMake ------------------------------------------------------------------
Step "Configurando CMake ($generator)"
$cache = Join-Path $root "build\CMakeCache.txt"
if ((Test-Path $cache) -and -not (Select-String -Path $cache -SimpleMatch "CMAKE_GENERATOR:INTERNAL=$generator" -Quiet)) {
  Write-Host "    build\ se configuró con otro generador: se borra"
  Remove-Item -Recurse -Force (Join-Path $root "build")
}
& cmake -S . -B build -G $generator -A x64 @cmakeOpts
if ($LASTEXITCODE -ne 0) { throw "La configuración de CMake falló (revisa el mensaje de arriba)" }

Write-Host "`nListo. Ahora ejecuta la tarea 'Build' (Ctrl+Shift+B) para compilar y abrir mcrt." -ForegroundColor Green
