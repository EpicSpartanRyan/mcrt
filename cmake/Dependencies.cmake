# Dependencias descargadas en el configure (FetchContent, todas desde GitHub).
include(FetchContent)
set(FETCHCONTENT_QUIET ON)

# GLFW 3.4: ventana, input, drag & drop
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
if(UNIX AND NOT APPLE)
  set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(glfw GIT_REPOSITORY https://github.com/glfw/glfw.git GIT_TAG 3.4 GIT_SHALLOW TRUE)

# GLM 1.0.1: matemáticas
FetchContent_Declare(glm GIT_REPOSITORY https://github.com/g-truc/glm.git GIT_TAG 1.0.1 GIT_SHALLOW TRUE)

# Dear ImGui 1.91.9 (sin docking): UI
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.91.9 GIT_SHALLOW TRUE)

# miniz 3.0.2: lectura de .zip y zlib/gzip (mundos Java y escritura de .schem)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
set(AMALGAMATE_SOURCES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(miniz GIT_REPOSITORY https://github.com/richgel999/miniz.git GIT_TAG 3.0.2 GIT_SHALLOW TRUE)

# cpp-httplib 0.71.0 (MIT, solo cabecera): servidor MCP local. SOURCE_SUBDIR inexistente = solo descargar.
FetchContent_Declare(httplib GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git GIT_TAG v0.71.0 GIT_SHALLOW TRUE
                     SOURCE_SUBDIR _sin_cmake)

# tinyexr 1.0.13 (BSD-3-Clause, una cabecera): leer los EXR que guarda Krita (ZIP, PIZ, RLE...) para hornear
# el look de mcrt. Se compila en src/app/ExrRead.cpp con el miniz de arriba.
FetchContent_Declare(tinyexr GIT_REPOSITORY https://github.com/syoyo/tinyexr.git GIT_TAG v1.0.13 GIT_SHALLOW TRUE
                     SOURCE_SUBDIR _sin_cmake)

# SHaRC 1.6.5.0 (NVIDIA RTX Global Illumination SDK, licencia NVIDIA RTX SDKs): cabeceras de shader
# de la caché de radiancia. Solo se compilan dentro de los SPIR-V; no se guardan en el repo.
option(MCRT_WITH_SHARC "Descargar SHaRC y compilar la caché de radiancia" ON)
if(MCRT_WITH_SHARC)
  FetchContent_Declare(sharc GIT_REPOSITORY https://github.com/NVIDIA-RTX/SHARC.git GIT_TAG v1.6.5.0 GIT_SHALLOW TRUE
                       SOURCE_SUBDIR _sin_cmake)
  FetchContent_MakeAvailable(sharc)
endif()

# tinygltf 2.9.6: GLB + stb_image + stb_image_write + nlohmann/json
FetchContent_Declare(tinygltf GIT_REPOSITORY https://github.com/syoyo/tinygltf.git GIT_TAG v2.9.6 GIT_SHALLOW TRUE)

set(TINYGLTF_HEADER_ONLY ON CACHE BOOL "" FORCE)
set(TINYGLTF_INSTALL OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_LOADER_EXAMPLE OFF CACHE BOOL "" FORCE)
# miniz, glm y tinygltf declaran cmake_minimum_required < 3.5/3.10: CMake 4 rechaza < 3.5
# y avisa por < 3.10. Esta variable fija el mínimo efectivo solo para esas dependencias.
set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
# imgui no trae CMakeLists: MakeAvailable solo lo descarga.
FetchContent_MakeAvailable(glfw glm imgui tinygltf miniz httplib tinyexr)
unset(CMAKE_POLICY_VERSION_MINIMUM)

add_library(imgui_vk STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
target_include_directories(imgui_vk PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui_vk PUBLIC glfw Vulkan::Vulkan)

add_library(tinygltf_headers INTERFACE)
target_include_directories(tinygltf_headers INTERFACE ${tinygltf_SOURCE_DIR})
