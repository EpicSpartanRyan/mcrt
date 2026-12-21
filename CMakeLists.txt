cmake_minimum_required(VERSION 3.24)
project(mcrt VERSION 0.3.0 LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# mcrt - Minecraft path tracer (Vulkan ray query, DLSS-RR / OptiX opcionales)
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
# CRT estático en MSVC (/MT): el .exe portable no necesita el redistribuible de Visual C++.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(USE_MSVC_RUNTIME_LIBRARY_DLL OFF CACHE BOOL "" FORCE)  # GLFW

option(MCRT_WITH_DLSS  "Compilar la integración DLSS Ray Reconstruction (requiere DLSS SDK)" OFF)
option(MCRT_WITH_OPTIX "Compilar el denoiser OptiX (requiere headers OptiX + cuda.h)"       OFF)
set(MCRT_DLSS_SDK_DIR  "${CMAKE_SOURCE_DIR}/external/DLSS"      CACHE PATH "Raíz del DLSS SDK (github.com/NVIDIA/DLSS)")
set(MCRT_OPTIX_DIR     "${CMAKE_SOURCE_DIR}/external/optix-dev" CACHE PATH "Raíz de github.com/NVIDIA/optix-dev")
set(MCRT_CUDA_INCLUDE  ""                                        CACHE PATH "Carpeta que contiene cuda.h (CUDA Toolkit /include)")
set(MCRT_NGX_APP_ID    "0x12345678ABCDEF01" CACHE STRING "Application ID de NGX (el de pruebas de NVIDIA por defecto)")
# mcschemora (conversión .schem -> GLB) se compila desde su código Rust: CLI nativo, sin Python.
set(MCRT_MCSCHEMORA_TAG "v0.3.1" CACHE STRING "Versión (tag git) de mcschemora a compilar")
set(MCRT_MCSCHEMORA_EXE ""       CACHE FILEPATH "mcschemora ya compilado (si se indica, no se usa cargo)")
set(MCRT_RUST_TOOLCHAIN "stable" CACHE STRING "Toolchain de rustup para mcschemora (vacío = el fijado por mcschemora, 1.88)")

find_package(Vulkan REQUIRED)
find_program(GLSLANG_VALIDATOR NAMES glslangValidator HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" REQUIRED)

include(cmake/Dependencies.cmake)

# ---------------------------------------------------------------------------
# Shaders GLSL -> SPIR-V (se copian junto al ejecutable, carpeta shaders/)
# ---------------------------------------------------------------------------
set(SHADER_SRC_DIR ${CMAKE_SOURCE_DIR}/shaders)
set(SHADER_OUT_DIR ${CMAKE_BINARY_DIR}/shaders)
file(GLOB SHADER_INCLUDES ${SHADER_SRC_DIR}/*.glsl)
set(SHADER_SOURCES ${SHADER_SRC_DIR}/pathtrace.comp ${SHADER_SRC_DIR}/post.comp ${SHADER_SRC_DIR}/bloom.comp ${SHADER_SRC_DIR}/optix_pack.comp
  ${SHADER_SRC_DIR}/restir_initial.comp ${SHADER_SRC_DIR}/restir_temporal.comp ${SHADER_SRC_DIR}/restir_spatial.comp
  ${SHADER_SRC_DIR}/probe.comp)
set(SHADER_INCLUDE_FLAGS -I${SHADER_SRC_DIR})
if(MCRT_WITH_SHARC)
  # Variantes con la caché SHaRC (la app las usa solo si la GPU tiene atomics de 64 bits y float16)
  list(APPEND SHADER_SOURCES ${SHADER_SRC_DIR}/pathtrace_sharc.comp ${SHADER_SRC_DIR}/sharc_update.comp
       ${SHADER_SRC_DIR}/sharc_resolve.comp)
  list(APPEND SHADER_INCLUDE_FLAGS -I${sharc_SOURCE_DIR}/include)
  file(GLOB SHARC_HEADERS ${sharc_SOURCE_DIR}/include/*.h)
  list(APPEND SHADER_INCLUDES ${SHARC_HEADERS})
endif()
set(SPIRV_OUTPUTS)
foreach(SRC ${SHADER_SOURCES})
  get_filename_component(NAME ${SRC} NAME)
  set(OUT ${SHADER_OUT_DIR}/${NAME}.spv)
  add_custom_command(
    OUTPUT ${OUT}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_OUT_DIR}
    COMMAND ${GLSLANG_VALIDATOR} --target-env vulkan1.3 ${SHADER_INCLUDE_FLAGS} -o ${OUT} ${SRC}
    DEPENDS ${SRC} ${SHADER_INCLUDES} ${SHADER_SRC_DIR}/shared.h
    COMMENT "GLSL -> SPIR-V ${NAME}")
  list(APPEND SPIRV_OUTPUTS ${OUT})
endforeach()
add_custom_target(mcrt_shaders ALL DEPENDS ${SPIRV_OUTPUTS})

# ---------------------------------------------------------------------------
# Ejecutable
# ---------------------------------------------------------------------------
set(MCRT_SOURCES
  src/main.cpp
  src/app/App.cpp
  src/app/FileDialog.cpp
  src/app/Headless.cpp
  src/app/FrameSetup.cpp
  src/renderer/VulkanContext.cpp
  src/renderer/Resources.cpp
  src/renderer/AccelStructure.cpp
  src/renderer/PathTracer.cpp
  src/renderer/DlssRR.cpp
  src/renderer/OptixDenoiser.cpp
  src/renderer/ImageExport.cpp
  src/scene/GltfLoader.cpp
  src/scene/Environment.cpp
  src/scene/GreedyMesh.cpp
  src/scene/Collision.cpp
  src/scene/ResourcePack.cpp
  src/mcp/McpServer.cpp
  src/app/AppMcp.cpp
  src/app/AppShots.cpp
  src/app/UiSounds.cpp
  src/app/AppFocus.cpp
  src/app/AppExport.cpp
  src/app/ExportExtras.cpp
  src/app/PngMeta.cpp
  src/app/PassExport.cpp
  src/app/PsdWriter.cpp
  src/app/ExrWriter.cpp
  src/app/LookLut.cpp
  src/app/ExrRead.cpp
  src/app/LookBake.cpp
  src/app/CaptureGuides.cpp
  src/scene/BlockMaterials.cpp
  src/scene/Camera.cpp
  src/ui/Settings.cpp
  src/ui/Shots.cpp
  src/ui/SettingsPanel.cpp
  src/ui/ZoneSelector.cpp
  src/convert/Converter.cpp
  src/convert/Process.cpp
  src/convert/Nbt.cpp
  src/convert/AnvilWorld.cpp
  src/convert/TopDownMap.cpp
  src/third_party_impl.cpp
)
add_executable(mcrt ${MCRT_SOURCES})
add_dependencies(mcrt mcrt_shaders)
target_include_directories(mcrt PRIVATE src ${httplib_SOURCE_DIR} ${tinyexr_SOURCE_DIR})
target_link_libraries(mcrt PRIVATE Vulkan::Vulkan glfw imgui_vk tinygltf_headers glm::glm miniz)
target_compile_definitions(mcrt PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_ENABLE_EXPERIMENTAL
  MCRT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(WIN32)
  # Tipos Win32 de Vulkan (vkGetMemoryWin32HandleKHR para el interop con CUDA/OptiX)
  target_compile_definitions(mcrt PRIVATE VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
  target_link_libraries(mcrt PRIVATE ws2_32)   # servidor MCP (cpp-httplib)
  target_link_libraries(mcrt PRIVATE winmm)    # sonidos de UI (PlaySound)
endif()
if(MSVC)
  target_compile_options(mcrt PRIVATE /W3 /utf-8 /permissive-)
  target_compile_definitions(mcrt PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  set_property(TARGET mcrt PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:mcrt>")
  target_link_libraries(mcrt PRIVATE comdlg32)
else()
  target_compile_options(mcrt PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

# --- DLSS Ray Reconstruction (NGX) -----------------------------------------
if(MCRT_WITH_DLSS)
  if(NOT EXISTS ${MCRT_DLSS_SDK_DIR}/include/nvsdk_ngx_helpers_dlssd_vk.h)
    message(FATAL_ERROR "MCRT_WITH_DLSS=ON pero no encuentro el DLSS SDK en ${MCRT_DLSS_SDK_DIR}. "
                        "Ejecuta tools/fetch_sdks.ps1 (o .sh) o ajusta MCRT_DLSS_SDK_DIR.")
  endif()
  target_include_directories(mcrt PRIVATE ${MCRT_DLSS_SDK_DIR}/include)
  target_compile_definitions(mcrt PRIVATE MCRT_HAS_DLSS=1 MCRT_NGX_APP_ID=${MCRT_NGX_APP_ID}ULL)
  if(WIN32)
    # nvsdk_ngx_s.lib = variante con CRT estático (/MT), igual que el resto del proyecto.
    target_link_libraries(mcrt PRIVATE
      $<$<CONFIG:Debug>:${MCRT_DLSS_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_s_dbg.lib>
      $<$<NOT:$<CONFIG:Debug>>:${MCRT_DLSS_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_s.lib>)
    set(DLSSD_RUNTIME ${MCRT_DLSS_SDK_DIR}/lib/Windows_x86_64/rel/nvngx_dlssd.dll)
  else()
    target_link_libraries(mcrt PRIVATE ${MCRT_DLSS_SDK_DIR}/lib/Linux_x86_64/libnvsdk_ngx.a ${CMAKE_DL_LIBS} stdc++fs)
    file(GLOB DLSSD_RUNTIME ${MCRT_DLSS_SDK_DIR}/lib/Linux_x86_64/rel/libnvidia-ngx-dlssd.so.*)
  endif()
  if(DLSSD_RUNTIME)
    # NGX busca el snippet de Ray Reconstruction junto al ejecutable.
    add_custom_command(TARGET mcrt POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DLSSD_RUNTIME} $<TARGET_FILE_DIR:mcrt>)
  else()
    message(WARNING "No encontré el runtime nvngx_dlssd en el SDK; DLSS-RR fallará al crear la feature.")
  endif()
endif()

# --- OptiX denoiser ---------------------------------------------------------
if(MCRT_WITH_OPTIX)
  if(NOT EXISTS ${MCRT_OPTIX_DIR}/include/optix.h)
    message(FATAL_ERROR "MCRT_WITH_OPTIX=ON pero no encuentro optix.h en ${MCRT_OPTIX_DIR}/include")
  endif()
  if(NOT MCRT_CUDA_INCLUDE)
    find_package(CUDAToolkit QUIET)
    if(CUDAToolkit_FOUND)
      set(MCRT_CUDA_INCLUDE ${CUDAToolkit_INCLUDE_DIRS})
    endif()
  endif()
  if(NOT EXISTS ${MCRT_CUDA_INCLUDE}/cuda.h)
    message(FATAL_ERROR "MCRT_WITH_OPTIX=ON necesita cuda.h: instala el CUDA Toolkit o fija MCRT_CUDA_INCLUDE")
  endif()
  # Solo headers: el driver CUDA (nvcuda.dll / libcuda.so.1) y OptiX (nvoptix) se cargan en runtime.
  target_include_directories(mcrt PRIVATE ${MCRT_OPTIX_DIR}/include ${MCRT_CUDA_INCLUDE})
  target_compile_definitions(mcrt PRIVATE MCRT_HAS_OPTIX=1)
  if(WIN32)
    target_link_libraries(mcrt PRIVATE Cfgmgr32)   # optix_stubs.h localiza nvoptix.dll vía CfgMgr
  else()
    target_link_libraries(mcrt PRIVATE ${CMAKE_DL_LIBS})
  endif()
endif()

# --- mcschemora: CLI nativo (Rust) -------------------------------------------
set(MCSCHEMORA_NAME mcschemora${CMAKE_EXECUTABLE_SUFFIX})
# El código fuente se descarga siempre: además de compilarlo, de él salen los avisos de licencia
# de los datos que mcschemora embebe (ver cmake/McschemoraNotices.cmake).
FetchContent_Declare(mcschemora GIT_REPOSITORY https://github.com/tiltedlabs-ai/mcschemora.git
                     GIT_TAG ${MCRT_MCSCHEMORA_TAG} GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(mcschemora)   # sin CMakeLists: solo descarga el código
if(MCRT_MCSCHEMORA_EXE)
  set(MCSCHEMORA_BIN ${MCRT_MCSCHEMORA_EXE})
  add_custom_target(mcschemora_cli)
else()
  find_program(CARGO_EXECUTABLE cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin")
  if(NOT CARGO_EXECUTABLE)
    message(FATAL_ERROR "No encuentro 'cargo' (Rust). Instálalo con 'winget install Rustlang.Rustup' "
                        "(o ejecuta la tarea Initial setup), o pasa un mcschemora ya compilado con -DMCRT_MCSCHEMORA_EXE=...")
  endif()
  set(CARGO_TARGET_DIR ${CMAKE_BINARY_DIR}/cargo)
  set(MCSCHEMORA_BIN ${CARGO_TARGET_DIR}/release/${MCSCHEMORA_NAME})
  set(CARGO_ENV)
  if(MSVC)
    list(APPEND CARGO_ENV "RUSTFLAGS=-C target-feature=+crt-static")  # tampoco necesita el redistribuible
  endif()
  if(MCRT_RUST_TOOLCHAIN)
    list(APPEND CARGO_ENV "RUSTUP_TOOLCHAIN=${MCRT_RUST_TOOLCHAIN}")
  endif()
  add_custom_command(
    OUTPUT ${MCSCHEMORA_BIN}
    COMMAND ${CMAKE_COMMAND} -E env ${CARGO_ENV}
            ${CARGO_EXECUTABLE} build --release --locked -p mcschemora-cli --target-dir ${CARGO_TARGET_DIR}
    WORKING_DIRECTORY ${mcschemora_SOURCE_DIR}
    COMMENT "Compilando mcschemora ${MCRT_MCSCHEMORA_TAG} (Rust, la primera vez tarda unos minutos)"
    VERBATIM)
  add_custom_target(mcschemora_cli ALL DEPENDS ${MCSCHEMORA_BIN})
endif()

# Shaders, mcschemora, ejemplos y presets junto al ejecutable (se copian en cada build)
add_custom_target(mcrt_assets ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${SHADER_OUT_DIR} $<TARGET_FILE_DIR:mcrt>/shaders
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${MCSCHEMORA_BIN} $<TARGET_FILE_DIR:mcrt>/${MCSCHEMORA_NAME}
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/samples $<TARGET_FILE_DIR:mcrt>/samples
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/presets $<TARGET_FILE_DIR:mcrt>/presets
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/hdri $<TARGET_FILE_DIR:mcrt>/hdri
  DEPENDS mcrt_shaders mcrt mcschemora_cli
  COMMENT "Copiando shaders/mcschemora/samples/presets/hdri junto al ejecutable")

# ---------------------------------------------------------------------------
# Instalación y paquetes (cpack): ZIP portable + instalador NSIS en Windows
# ---------------------------------------------------------------------------
install(TARGETS mcrt RUNTIME DESTINATION .)
install(PROGRAMS ${MCSCHEMORA_BIN} DESTINATION .)
install(DIRECTORY ${SHADER_OUT_DIR}/ DESTINATION shaders FILES_MATCHING PATTERN "*.spv")
install(DIRECTORY ${CMAKE_SOURCE_DIR}/presets/ DESTINATION presets)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/hdri/ DESTINATION hdri)
install(FILES ${CMAKE_SOURCE_DIR}/samples/demo_house.schem ${CMAKE_SOURCE_DIR}/samples/demo_world.zip DESTINATION samples)
install(FILES ${CMAKE_SOURCE_DIR}/README.md ${CMAKE_SOURCE_DIR}/LICENSE ${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
        DESTINATION .)
if(MCRT_WITH_DLSS AND DLSSD_RUNTIME)
  install(FILES ${DLSSD_RUNTIME} DESTINATION .)
endif()

# --- Licencias de terceros (carpeta licenses/ del paquete) ------------------------------
# Lo que va dentro de mcrt.exe o junto a él; resumen en THIRD_PARTY_NOTICES.md.
set(MCRT_LICENSES_DIR ${CMAKE_BINARY_DIR}/licenses)
include(cmake/McschemoraNotices.cmake)
mcrt_generate_mcschemora_notices("${mcschemora_SOURCE_DIR}" "${MCRT_LICENSES_DIR}/mcschemora")
install(DIRECTORY ${MCRT_LICENSES_DIR}/mcschemora DESTINATION licenses)
# Crates Rust de mcschemora: archivo generado con cargo-about y versionado en el repo
set(RUST_CRATES_LICENSES ${CMAKE_SOURCE_DIR}/third_party/licenses/mcschemora-rust-crates.txt)
file(STRINGS ${RUST_CRATES_LICENSES} _rust_licenses_header LIMIT_COUNT 1)
if(NOT _rust_licenses_header MATCHES "^mcschemora ${MCRT_MCSCHEMORA_TAG}:")
  message(WARNING "third_party/licenses/mcschemora-rust-crates.txt no corresponde a mcschemora ${MCRT_MCSCHEMORA_TAG}. "
                  "Regenéralo con tools/update_rust_licenses.ps1 (o .sh) antes de publicar paquetes.")
endif()
macro(mcrt_install_license file name)
  if(EXISTS "${file}")
    install(FILES "${file}" DESTINATION licenses RENAME "${name}")
  else()
    message(WARNING "Falta el archivo de licencia ${file} (${name})")
  endif()
endmacro()
mcrt_install_license("${RUST_CRATES_LICENSES}" "mcschemora-rust-crates.txt")
mcrt_install_license("${glfw_SOURCE_DIR}/LICENSE.md" "glfw-zlib.txt")
mcrt_install_license("${imgui_SOURCE_DIR}/LICENSE.txt" "dear-imgui-MIT.txt")
mcrt_install_license("${httplib_SOURCE_DIR}/LICENSE" "cpp-httplib-MIT.txt")
mcrt_install_license("${tinygltf_SOURCE_DIR}/LICENSE" "tinygltf-MIT.txt")
mcrt_install_license("${tinyexr_SOURCE_DIR}/LICENSE" "tinyexr-BSD-3-Clause.txt")
mcrt_install_license("${CMAKE_SOURCE_DIR}/third_party/licenses/stb.txt" "stb.txt")
mcrt_install_license("${CMAKE_SOURCE_DIR}/third_party/licenses/nlohmann-json.txt" "nlohmann-json.txt")
mcrt_install_license("${CMAKE_SOURCE_DIR}/third_party/licenses/hdri-CC0.txt" "hdri-CC0.txt")
mcrt_install_license("${CMAKE_SOURCE_DIR}/third_party/licenses/sounds-CC0.txt" "sounds-CC0.txt")
mcrt_install_license("${glm_SOURCE_DIR}/copying.txt" "glm-MIT.txt")
mcrt_install_license("${miniz_SOURCE_DIR}/LICENSE" "miniz-MIT.txt")
if(MCRT_WITH_SHARC)
  mcrt_install_license("${sharc_SOURCE_DIR}/License.md" "nvidia-rtx-sdk-sharc.txt")
endif()
if(MCRT_WITH_DLSS)
  mcrt_install_license("${MCRT_DLSS_SDK_DIR}/LICENSE.txt" "nvidia-dlss-sdk.txt")
endif()
if(MCRT_WITH_OPTIX)
  mcrt_install_license("${MCRT_OPTIX_DIR}/LICENSE.txt" "nvidia-optix.txt")
endif()

set(CPACK_PACKAGE_NAME "mcrt")
set(CPACK_PACKAGE_VENDOR "mcrt")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Real-time path tracing for Minecraft schematics and worlds")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "mcrt")
set(MCRT_PACKAGE_VERSION "${PROJECT_VERSION}" CACHE STRING "Versión de los paquetes (el workflow la toma del tag)")
set(CPACK_PACKAGE_VERSION "${MCRT_PACKAGE_VERSION}")
target_compile_definitions(mcrt PRIVATE MCRT_VERSION="${MCRT_PACKAGE_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "mcrt-${MCRT_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}-x64")
set(CPACK_PACKAGE_EXECUTABLES "mcrt" "mcrt")
set(CPACK_CREATE_DESKTOP_LINKS "mcrt")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
if(EXISTS "${CMAKE_SOURCE_DIR}/LICENSE")
  set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
endif()
if(WIN32)
  set(CPACK_GENERATOR "ZIP")
  find_program(MAKENSIS_EXECUTABLE makensis HINTS "$ENV{ProgramFiles\(x86\)}/NSIS" "$ENV{ProgramFiles}/NSIS")
  if(MAKENSIS_EXECUTABLE)
    list(APPEND CPACK_GENERATOR "NSIS")
  else()
    message(STATUS "NSIS no encontrado: cpack solo generará el ZIP portable (instala NSIS para el instalador)")
  endif()
  set(CPACK_NSIS_EXECUTABLES_DIRECTORY ".")
  set(CPACK_NSIS_INSTALLED_ICON_NAME "mcrt.exe")
  set(CPACK_NSIS_DISPLAY_NAME "mcrt")
  set(CPACK_NSIS_PACKAGE_NAME "mcrt")
  set(CPACK_NSIS_MUI_FINISHPAGE_RUN "mcrt.exe")
  set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
  set(CPACK_NSIS_MANIFEST_DPI_AWARE ON)
  set(CPACK_NSIS_URL_INFO_ABOUT "https://github.com/EpicSpartanRyan/mcrt")
else()
  set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)
