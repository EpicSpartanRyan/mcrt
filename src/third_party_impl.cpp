// Implementaciones de bibliotecas header-only (una sola unidad de compilación).
#define TINYGLTF_IMPLEMENTATION
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define TINYGLTF_NO_EXTERNAL_IMAGE
#ifdef _WIN32
#define STBIW_WINDOWS_UTF8  // stbi_write_png acepta rutas UTF-8 (usa _wfopen)
#endif
#include <tiny_gltf.h>
