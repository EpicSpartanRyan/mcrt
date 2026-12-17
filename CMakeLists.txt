cmake_minimum_required(VERSION 3.24)
project(mcrt VERSION 0.1.0 LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# mcrt - Minecraft path tracer (Vulkan ray query, DLSS-RR / OptiX opcionales)
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(MCRT_WITH_DLSS  "Compilar la integración DLSS Ray Reconstruction (requiere DLSS SDK)" OFF)
option(MCRT_WITH_OPTIX "Compilar el denoiser OptiX (requiere headers OptiX + cuda.h)"       OFF)
set(MCRT_DLSS_SDK_DIR  "${CMAKE_SOURCE_DIR}/external/DLSS"      CACHE PATH "Raíz del DLSS SDK (github.com/NVIDIA/DLSS)")
set(MCRT_OPTIX_DIR     "${CMAKE_SOURCE_DIR}/external/optix-dev" CACHE PATH "Raíz de github.com/NVIDIA/optix-dev")
set(MCRT_CUDA_INCLUDE  ""                                        CACHE PATH "Carpeta que contiene cuda.h (CUDA Toolkit /include)")
set(MCRT_NGX_APP_ID    "0x12345678ABCDEF01" CACHE STRING "Application ID de NGX (el de pruebas de NVIDIA por defecto)")

find_package(Vulkan REQUIRED)
find_program(GLSLANG_VALIDATOR NAMES glslangValidator HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" REQUIRED)

include(cmake/Dependencies.cmake)

# ---------------------------------------------------------------------------
# Shaders GLSL -> SPIR-V (se copian junto al ejecutable, carpeta shaders/)
# ---------------------------------------------------------------------------
set(SHADER_SRC_DIR ${CMAKE_SOURCE_DIR}/shaders)
set(SHADER_OUT_DIR ${CMAKE_BINARY_DIR}/shaders)
file(GLOB SHADER_INCLUDES ${SHADER_SRC_DIR}/*.glsl)
set(SHADER_SOURCES ${SHADER_SRC_DIR}/pathtrace.comp ${SHADER_SRC_DIR}/post.comp ${SHADER_SRC_DIR}/optix_pack.comp)
set(SPIRV_OUTPUTS)
foreach(SRC ${SHADER_SOURCES})
  get_filename_component(NAME ${SRC} NAME)
  set(OUT ${SHADER_OUT_DIR}/${NAME}.spv)
  add_custom_command(
    OUTPUT ${OUT}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_OUT_DIR}
    COMMAND ${GLSLANG_VALIDATOR} --target-env vulkan1.3 -I${SHADER_SRC_DIR} -o ${OUT} ${SRC}
    DEPENDS ${SRC} ${SHADER_INCLUDES}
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
  src/scene/BlockMaterials.cpp
  src/scene/Camera.cpp
  src/ui/Settings.cpp
  src/ui/SettingsPanel.cpp
  src/convert/Converter.cpp
  src/convert/Process.cpp
  src/third_party_impl.cpp
)
add_executable(mcrt ${MCRT_SOURCES})
add_dependencies(mcrt mcrt_shaders)
target_include_directories(mcrt PRIVATE src)
target_link_libraries(mcrt PRIVATE Vulkan::Vulkan glfw imgui_vk tinygltf_headers glm::glm)
target_compile_definitions(mcrt PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_ENABLE_EXPERIMENTAL
  MCRT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(WIN32)
  # Tipos Win32 de Vulkan (vkGetMemoryWin32HandleKHR para el interop con CUDA/OptiX)
  target_compile_definitions(mcrt PRIVATE VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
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
    # nvsdk_ngx_d.lib = CRT dinámico (/MD), el default de CMake.
    target_link_libraries(mcrt PRIVATE
      $<$<CONFIG:Debug>:${MCRT_DLSS_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d_dbg.lib>
      $<$<NOT:$<CONFIG:Debug>>:${MCRT_DLSS_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib>)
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

# Shaders, herramientas Python, ejemplos y presets junto al ejecutable (se copian en cada build)
add_custom_target(mcrt_assets ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${SHADER_OUT_DIR} $<TARGET_FILE_DIR:mcrt>/shaders
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/tools $<TARGET_FILE_DIR:mcrt>/tools
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/samples $<TARGET_FILE_DIR:mcrt>/samples
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/presets $<TARGET_FILE_DIR:mcrt>/presets
  DEPENDS mcrt_shaders mcrt
  COMMENT "Copiando shaders/tools/samples/presets junto al ejecutable")
