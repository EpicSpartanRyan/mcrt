# mcrt: path tracing de Minecraft en Vulkan (RT cores de NVIDIA)

`mcrt` abre schematics de Minecraft (`.schem`, `.schematic`, `.litematic`, `.nbt`) y zonas de
mundos Java (`.zip`). Los convierte a GLB con [mcschemora](https://pypi.org/project/mcschemora/)
y los renderiza con **path tracing progresivo en tiempo real** con Vulkan
`VK_KHR_ray_query` + `VK_KHR_acceleration_structure` (en GPUs RTX el recorrido del BVH y la
intersección de triángulos corren en los RT cores).

C++20 · CMake · Vulkan 1.3 · GLFW · Dear ImGui · tinygltf · GLM · DLSS SDK (NGX) y OptiX opcionales.

---

## Estado real (léelo primero)

| Pieza | Estado | Cómo se verificó |
|---|---|---|
| Conversión `.schem` → GLB (mcschemora como proceso externo) | ✅ funciona | Ejecutado: `samples/demo_house.schem` → GLB de 1.15 MB en 0.33 s |
| Carga GLB (tinygltf), BLAS/TLAS, path tracer con ray query | ✅ funciona | Compilado y ejecutado; renders PNG revisados visualmente |
| Ventana GLFW + panel ImGui + acumulación progresiva | ✅ funciona | Ejecutado en Xvfb; captura del swapchain con la UI incluida |
| Interacción real (orbitar con el ratón, sliders en vivo) | ✅ funciona | La app en ejecución se manejó con `xdotool`: arrastre de órbita y slider "Hora del día" 10.5 → 20.9 h; la imagen pasa a noche en vivo y la acumulación se reinicia |
| Drag & drop / diálogo de archivos | ⚠️ parcial | El callback de *drop* llama a la misma `openFile()` que el argumento de línea de comandos (probado), pero el evento DnD de X11/Win32 no se simuló. Los diálogos (Win32 `GetOpenFileNameW` / zenity) no se probaron de forma interactiva |
| Sol con sombras RT, cielo procedural, rebotes 1-8, emisivos con NEE, agua, cristal, alpha test, niebla volumétrica | ✅ funciona | Renders de día, atardecer, noche y con niebla |
| Exposición, contraste, saturación, vibrance, curva HDR, gamma (sin reiniciar la acumulación) | ✅ funciona | Ejecutado |
| Export PNG hasta 4K, presets JSON, modo headless | ✅ funciona | Export por la ruta de la UI a **3840×2160** (verificado), guardar preset → recargarlo en headless, render headless |
| Fase 2: `.zip` de mundo Java → zona centro/radio → GLB | ✅ funciona con un mundo **sintético** | Mundo generado por `tools/make_sample_world.py` en formato Anvil 1.18+ real; **no probado con un mundo de Minecraft real** |
| DLSS Ray Reconstruction (NGX) | ⚠️ **compila y enlaza, nunca se ejecutó** | Compilado contra DLSS SDK **v310.9.16** (`libnvsdk_ngx.a`). Aquí no hay GPU NVIDIA: en runtime informa *"No disponible: la GPU 'llvmpipe' no es NVIDIA RTX"* y la app sigue con acumulación |
| Denoiser OptiX (interop Vulkan→CUDA) | ⚠️ **compila, nunca se ejecutó** | Compilado con OptiX **9.1** + `cuda.h` (CUDA 12.9). En runtime: *"No disponible: requiere GPU NVIDIA"* |
| Build en Windows/MSVC | ⚠️ **no compilado con MSVC** | Todo el código se comprobó con MinGW-w64 (`-fsyntax-only`, rama `_WIN32`, con DLSS + OptiX activados). Esa comprobación encontró un bug real que está corregido (faltaba `VK_USE_PLATFORM_WIN32_KHR`). No hay binario de Windows probado |

**Dónde se probó:** Ubuntu 24.04, sin GPU, con **Mesa lavapipe 25.2** (Vulkan por software en
CPU, que implementa `VK_KHR_ray_query`). El mismo binario y los mismos shaders corren ahí, a unos
150-250 ms por muestra a 480×270. En una RTX el trazado es órdenes de magnitud más rápido. **No
se midió en hardware NVIDIA**, así que no hay cifras de rendimiento RTX.

### Capturas (renderizadas aquí, en CPU con lavapipe)
| | |
|---|---|
| ![ventana](docs/ventana_ui.jpg) Ventana con el panel | ![día](docs/casa_dia.jpg) `demo_house.schem`, 160 spp: linternas emisivas, cristal, hojas con alpha test |
| ![mundo](docs/mundo_atardecer.jpg) Fase 2: zona de `demo_world.zip` al atardecer | ![noche](docs/casa_noche.jpg) Noche: solo luz emisiva (linternas, glowstone, lava) |

---

## Arquitectura

```
mcrt/
├─ CMakeLists.txt, cmake/Dependencies.cmake   FetchContent: glfw 3.4, glm 1.0.1, imgui 1.91.9, tinygltf 2.9.6
├─ shaders/                                   GLSL → SPIR-V con glslangValidator (en el build)
│  ├─ shared.h          structs C++/GLSL (Vertex, Material, LightTri, FrameUniforms, PostParams)
│  ├─ common.glsl       RNG PCG, muestreo, Fresnel, offset de rayos (Ray Tracing Gems cap. 6)
│  ├─ pathtrace.comp    path tracer (ray query), NEE de sol y emisivos con MIS, agua, cristal, niebla
│  ├─ post.comp         exposición, tonemapping (ACES / curva HDR de Lottes / Reinhard), grading, gamma
│  └─ optix_pack.comp   imágenes → buffers lineales para OptiX
├─ src/
│  ├─ main.cpp                     CLI: modo ventana o --headless
│  ├─ app/        App (ventana, bucle, input, export, drag&drop), FrameSetup, Headless, FileDialog
│  ├─ renderer/   VulkanContext+Swapchain, Resources, AccelStructure (BLAS/TLAS), PathTracer,
│  │              DlssRR (NGX), OptixDenoiser (CUDA interop), ImageExport (PNG)
│  ├─ scene/      GltfLoader (aplanado + luces), BlockMaterials (reglas por bloque), Camera
│  ├─ ui/         Settings (+JSON), SettingsPanel (ImGui)
│  └─ convert/    Converter (hilo de fondo), Process (lanza Python sin consola)
├─ tools/
│  ├─ mcrt_convert.py              .schem → GLB (mcschemora)
│  ├─ mcrt_world.py, anvil.py      fase 2: mundo .zip → zona → GLB
│  ├─ make_sample_schem.py, make_sample_world.py   generan los ejemplos de samples/
│  ├─ prefetch_mcschemora_cache.py solo para redes con proxy TLS (ver Problemas conocidos)
│  └─ fetch_sdks.ps1 / .sh         DLSS SDK + headers OptiX
├─ samples/   demo_house.schem, demo_world.zip
└─ presets/   dia_soleado, atardecer, noche_emisivos, niebla_matinal (.json)
```

### Qué se tomó de `nvpro-samples/vk_gltf_renderer` y qué es nuevo

Lo revisé (commit `ec55fd4`, dic. 2026). Son unas 80 000 líneas en **Slang** sobre `nvpro_core2`,
con editor de escenas, PBR glTF completo, Bruneton, cáusticas, OIDN, etc. **Decidí no usarlo como
base de código** por tres motivos:
1. Adaptar sus materiales PBR genéricos a las reglas de Minecraft (emisión por bloque, agua,
   tintes, alpha test por texel) obligaba a tocar decenas de archivos de su framework.
2. No se podía compilar ni verificar aquí con un esfuerzo razonable (Slang + nvpro_core2 + GPU real).
3. Te habría dejado un fork enorme difícil de mantener.

**Lo que tomé como referencia directa (sin copiar código):**
- **DLSS-RR** (`src/dlss_wrapper.cpp` de ellos → `src/renderer/DlssRR.cpp` aquí):
  - secuencia de NGX (consulta de extensiones Vulkan antes de crear la instancia y el dispositivo, `Init`, `GetCapabilityParameters`, comprobaciones `NeedsUpdatedDriver` / `Available` / `FeatureInitResult`);
  - flags de creación `IsHDR | MVLowRes`, `DLUnified`, rugosidad empaquetada en `normal.w`, profundidad lineal;
  - matrices vista y proyección en fila mayor;
  - el conjunto de guías: albedo difuso, albedo especular, normales, profundidad y vectores de movimiento.
- **OptiX** (`src/optix_denoiser.cpp` de ellos): modelo HDR con guías de albedo y normal, buffers
  lineales `float4`, `optixDenoiserComputeIntensity` + `Invoke`, y sincronización simple
  (esperar la cola Vulkan y luego `cuStreamSynchronize`).
- Diseño general: path tracer progresivo con guías para denoisers y un pase de tonemapping separado.

**Código nuevo:** todo lo demás: el path tracer GLSL con ray query, la geometría BLAS opaca/alpha, la
NEE de triángulos emisivos con CDF por potencia y MIS, el agua (dieléctrico + absorción + turbidez),
el cristal fino con sombras teñidas, la niebla volumétrica, el post (curva HDR, vibrance), las
reglas de bloques, la UI, la conversión asíncrona, el export y la fase 2 (lector Anvil propio). A
diferencia de vk_gltf_renderer, el driver CUDA se carga dinámicamente: para OptiX solo hacen falta
headers, no hace falta enlazar contra `cuda.lib`.

---

## Compilar en Windows

### Requisitos
- Windows 10/11 x64, **Visual Studio 2022** (C++ desktop), **CMake ≥ 3.24**, **Git**.
- **Vulkan SDK** 1.3+ ([LunarG](https://vulkan.lunarg.com)): aporta `glslangValidator` y el loader.
- **Python 3.10+** en el PATH con `python -m pip install mcschemora` (MIT, versión probada 0.3.1).
- GPU con `VK_KHR_ray_query` (RTX 20 o posterior; Ampere o posterior recomendado). Para DLSS-RR,
  un driver reciente (NGX te dirá el mínimo exacto si es antiguo). Para OptiX, el **CUDA Toolkit**
  (solo por `cuda.h`).

### Opción rápida (script)
```powershell
git clone <este repo> mcrt; cd mcrt
powershell -ExecutionPolicy Bypass -File build_windows.ps1          # con DLSS-RR y OptiX
powershell -ExecutionPolicy Bypass -File build_windows.ps1 -NoNvidia # solo el path tracer
```

### Paso a paso
```powershell
python -m pip install mcschemora

# 1) SDKs de NVIDIA (opcional). Descarga dispersa del DLSS SDK v310.9.16 (solo include/ y libs
#    de Windows, sin bajar todo el repo) y headers de OptiX 9.1 en external\:
powershell -ExecutionPolicy Bypass -File tools\fetch_sdks.ps1

# 2) Configurar (las dependencias C++ se descargan solas con FetchContent desde GitHub)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 ^
      -DMCRT_WITH_DLSS=ON ^
      -DMCRT_WITH_OPTIX=ON -DMCRT_CUDA_INCLUDE="%CUDA_PATH%\include"

# 3) Compilar
cmake --build build --config Release --parallel

# 4) Ejecutar
build\Release\mcrt.exe build\Release\samples\demo_house.schem
```

Opciones de CMake:

| Opción | Por defecto | Para qué |
|---|---|---|
| `MCRT_WITH_DLSS` | OFF | Integra DLSS-RR. Enlaza `nvsdk_ngx_d.lib` y copia `nvngx_dlssd.dll` junto al .exe |
| `MCRT_DLSS_SDK_DIR` | `external/DLSS` | Raíz del DLSS SDK |
| `MCRT_NGX_APP_ID` | `0x12345678ABCDEF01` | ID de aplicación NGX (el de pruebas). Para distribuir, pide uno a NVIDIA |
| `MCRT_WITH_OPTIX` | OFF | Integra el denoiser OptiX. Solo usa headers: `nvoptix` y `nvcuda.dll` vienen con el driver |
| `MCRT_OPTIX_DIR` | `external/optix-dev` | Headers de OptiX |
| `MCRT_CUDA_INCLUDE` | (CUDAToolkit) | Carpeta con `cuda.h` |

Sin los SDKs, el proyecto compila igual. En la UI, DLSS-RR y OptiX aparecen como *"no compilado"*
con el motivo exacto.

### Linux (lo que se usó para verificar)
```bash
sudo apt install cmake g++ libvulkan-dev glslang-tools libglfw3-dev libx11-dev libxrandr-dev \
                 libxinerama-dev libxcursor-dev libxi-dev zenity mesa-vulkan-drivers
python3 -m pip install mcschemora
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
./build/mcrt build/samples/demo_house.schem
# con SDKs:  tools/fetch_sdks.sh && cmake -S . -B build -DMCRT_WITH_DLSS=ON -DMCRT_WITH_OPTIX=ON -DMCRT_CUDA_INCLUDE=/usr/local/cuda/include
```

---

## Uso

### Abrir una escena
- **Arrastra** un `.schem`, `.schematic`, `.litematic`, `.nbt`, `.glb` o `.zip` de mundo a la ventana.
- O usa **Abrir… (Ctrl+O)**, o pásalo como argumento: `mcrt.exe casa.schem`.

La conversión corre en un hilo de fondo; el log aparece en *Escena y conversión*. El GLB queda en
caché en `%TEMP%\mcrt_cache\` (la clave es la ruta + fecha de modificación), así que reabrir un
archivo es instantáneo.

### Comando exacto de conversión
La app ejecuta:
```
python <exe>\tools\mcrt_convert.py "entrada.schem" "%TEMP%\mcrt_cache\entrada_<hash>.glb" [--offline]
```
El script carga el schematic con `mcschemora.Schematic.load()` y escribe el GLB con
`Schematic.export_glb()`. Es equivalente al CLI de mcschemora:
```
mcschemora render entrada.schem salida.glb --force
```
mcschemora detecta el formato, resuelve los block states de la versión del schematic y renderiza
modelos y texturas con los assets de Java **1.21.6**. Cada bloque es un nodo llamado
`minecraft:<id>[<estado>]` (p. ej. `minecraft:lantern[hanging=false,waterlogged=false]`), y
mcrt usa ese nombre para los materiales. El intérprete se elige en *Escena y conversión → Python*
(vacío = `python`).

### Controles
| Entrada | Acción |
|---|---|
| Arrastrar con botón izquierdo | Orbitar |
| **Click izquierdo sin arrastrar** | **Enfocar** en ese punto (lee la profundidad en la GPU; útil con *Apertura* > 0) |
| Botón derecho / medio | Desplazar |
| Rueda | Zoom |
| W A S D / Q E (Shift = x4) | Mover el pivote (horizontal / vertical) |
| F | Encuadrar la escena · **Tab** ocultar el panel · **P** captura rápida del viewport (PNG en la carpeta actual) |

### Panel (todo se aplica en tiempo real, sin reiniciar la app)
- **Sol y cielo**: hora del día, azimut, intensidad, color y tamaño angular del sol (penumbra), teñido automático según la hora, cielo con cénit y horizonte e intensidad.
- **Imagen**: exposición (EV), contraste, saturación, **vibrance** (satura más los colores apagados; equivale a RTX/Digital Vibrance), gamma y tonemapper. El tonemapper puede ser lineal, ACES, **curva HDR ajustable** (Lottes 2016: peak, hombro y contraste de curva, un mapeo HDR→SDR configurable en el espíritu de RTX HDR) o Reinhard extendido. **Estos ajustes no reinician la acumulación**: se aplican en el pase de post.
- **Niebla**: densidad y color, con dispersión volumétrica real (rayos de luz en las sombras).
- **Trazado**: rebotes (1-8), muestras por frame, límite de muestras, resolución interna, emisivos on/off y fuerza, agua reflectiva on/off.
- **Denoisers**: DLSS-RR y OptiX (cada uno con su estado y el motivo si no está disponible) y "denoise cada N muestras".
- **Cámara**: FOV, apertura y distancia de enfoque (DOF), velocidad.
- **Exportar y presets**: PNG a 720p, 1080p, 1440p, 4K o tamaño libre (máx. 3840×2160), con N muestras. Se renderiza aparte del viewport, en lotes pequeños para no disparar el TDR de Windows, con barra de progreso. También guarda y carga presets JSON (hay ejemplos en `presets/`).

El contador de muestras y los ms por frame (CPU) y por pase de trazado (GPU, con timestamps)
aparecen arriba del panel y en el título de la ventana. La acumulación se reinicia al mover la
cámara o al cambiar cualquier ajuste que afecte al trazado.

### Modo headless (sin ventana; lotes o pruebas)
Hay flags de prueba que usan exactamente las rutas de la UI: `--auto-frames N --auto-screenshot ventana.png` (captura del swapchain con la UI), `--auto-export render.png` (exporta con los ajustes de export del preset) y `--auto-save-preset p.json`.

```
mcrt.exe --headless --input casa.schem --out render.png --width 3840 --height 2160 --spp 1024 ^
         --preset presets\atardecer.json --yaw 215 --pitch 24 --zoom 0.6 [--time 17.5] [--optix]
mcrt.exe --headless --input mundo.zip --world-center 120 -340 --world-radius 64 --world-y 40 140 --out zona.png
```

### Fase 2: mundos Java (.zip)
Al soltar un `.zip` se abre un diálogo con el nombre, la versión y el spawn. Ahí eliges el **centro
X/Z**, el **radio** (8-256 bloques), el **rango Y** y la **dimensión**, y pulsas *Renderizar zona*.
- Equivale a: `python tools/mcrt_world.py convert mundo.zip zona.glb --center X Z --radius R --ymin A --ymax B`.
- `tools/anvil.py` lee `level.dat` (gzip) y los region files `.mca` **directamente del zip**: cabecera de sectores, chunks zlib o gzip, paletas empaquetadas en `long`.
- Formatos soportados: 1.18+ (`sections/block_states`) y 1.13-1.17 (`Level/Sections`, con el empaquetado anterior a 1.16).
- Después se vuelca la caja a un `Schematic` de mcschemora con `set_many` por sección y se exporta con **la misma ruta GLB que los .schem**.
- `--save-schem zona.schem` guarda también la zona como schematic.

---

## Materiales de Minecraft

| Caso | Cómo se trata |
|---|---|
| Texturas | Atlas sRGB del GLB, filtrado *nearest* (pixel art) |
| Alpha test (hojas, plantas, cristal claro, rejas) | Materiales `MASK` en una geometría no opaca del BLAS. El alpha del texel se evalúa durante el recorrido (candidatos del ray query), tanto en rayos de cámara y rebote como en **rayos de sombra** |
| Cristal tintado, hielo, slime… (`BLEND`) | Lámina fina: reflexión de Fresnel (IOR 1.5) o paso recto teñido por el texel. **Las sombras salen teñidas** |
| Agua | Dieléctrico IOR 1.333 (Fresnel, reflexión y refracción) con absorción de Beer-Lambert usando el color del agua, más una turbidez que dispersa parte de la luz en la superficie (el azul característico). Con *Agua reflectiva* desactivada se trata como lámina teñida |
| Emisivos | Por nombre de bloque (`src/scene/BlockMaterials.cpp`). **Bloque completo**: glowstone, lava, sea lantern, shroomlight, froglights, redstone lamp `lit=true`. **Solo los texels brillantes**: linterna, antorchas, jack o'lantern, fogata `lit=true`, end rod, velas encendidas, glow lichen, magma… Emiten luz real: se muestrean como luces (NEE, CDF por potencia) y se combinan con MIS |
| Tintes de bioma | Si el GLB trae color (`baseColorFactor`, como el pasto y las hojas en mcschemora 0.3.1) se usa ese. Si trae `tint_index` sin color (mcschemora avisa *"tint colors are not evaluated"*, p. ej. `short_grass`, `fern`), se aplica el color por defecto del bioma *plains*: pasto `#91BD59`, follaje `#77AB2F`, abeto, abedul, agua `#3F76E4`… |

---

## Problemas conocidos y limitaciones

- **DLSS-RR y OptiX no se ejecutaron nunca** (ver la tabla de arriba). Riesgos concretos al probarlos en una RTX:
  - *DLSS-RR*: el signo del jitter (si la imagen "tiembla", prueba `set MCRT_DLSS_JITTER_SIGN=-1`).
  - *DLSS-RR*: las normales van en espacio mundo; si RR las espera en espacio vista, la calidad baja.
  - *DLSS-RR*: el ID de aplicación es el de pruebas.
  - *OptiX*: la sincronización espera a que la cola Vulkan quede ociosa en cada denoise (correcto, pero no óptimo).
- **El path tracer es difuso** (Lambert) salvo el agua y el cristal: no hay metales ni texturas PBR de resource packs (LabPBR).
- **Sin animaciones**: agua y lava usan el primer fotograma del atlas.
- **Entidades y block entities**: dependen de mcschemora (cofres, carteles, etc. salen como los modele mcschemora). La fase 2 no lee block entities del mundo.
- **Fase 2**: probada solo con el mundo sintético `samples/demo_world.zip`.
  - Mundos anteriores a 1.13 no se soportan (avisa del error).
  - Los chunks comprimidos con LZ4 (opción de servidor 1.20.5+) no se leen.
  - La conversión de zonas grandes es Python puro: radio 256 con mucha altura puede tardar minutos.
- **Proxy TLS corporativo**: mcschemora descarga sus catálogos desde GitHub con un cliente Rust que solo confía en sus CA internas (ignora `SSL_CERT_FILE`). Detrás de un proxy que re-firma TLS falla con `UnknownIssuer`. Fue el caso del entorno de pruebas. `python tools/prefetch_mcschemora_cache.py --schem archivo.schem` llena la caché con `curl`/`git`, y luego se convierte con *mcschemora --offline* (casilla en la UI). En una red normal no hace falta.
- Un solo frame en vuelo y una sola cola: sencillo y correcto, pero no exprime la GPU al máximo.

## Siguientes pasos
1. Probar en RTX (Windows/MSVC) y ajustar DLSS-RR: jitter, espacio de normales, preset de RR, `InPerfQualityValue` con `NGX_DLSSD_GET_OPTIMAL_SETTINGS`.
2. Semáforos externos Vulkan↔CUDA para OptiX (quitar las esperas de cola) y modo temporal de OptiX.
3. Materiales PBR (LabPBR: normal, specular, emisivo por textura) y metales.
4. Animación de agua y lava, normales de olas en el agua.
5. Fase 2: lector de región en C++ o multihilo, block entities, LZ4, verificación con mundos reales de 1.13 a 1.21.
6. Compactar el BLAS por chunk e instancias para mundos grandes (hoy es un BLAS aplanado).
7. Muestreo de luces con *light tree* o ReSTIR: hoy se eligen por potencia global, así que una piscina de lava "roba" muestras a las linternas y queda ruido cerca de luces pequeñas.

## Licencias
Código de mcrt: MIT. Dependencias:
- mcschemora: MIT, más assets con licencias propias que descarga mcschemora.
- GLFW: zlib · Dear ImGui: MIT · tinygltf: MIT · GLM: MIT.
- DLSS SDK y OptiX: licencias de NVIDIA, no incluidos en el repo; se descargan con `tools/fetch_sdks.*`.

El diseño de las integraciones de DLSS-RR y OptiX sigue a `nvpro-samples/vk_gltf_renderer` (Apache-2.0).
