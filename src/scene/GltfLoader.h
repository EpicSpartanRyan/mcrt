#pragma once
// Carga un GLB (exportado por mcschemora) con tinygltf y lo aplana en SceneData.
#include "scene/SceneData.h"

#include <string>

namespace mcrt {

bool loadGlbScene(const std::string& path, SceneData& out, std::string& error);

// Recalcula la lista de luces (CDF por potencia) con la escala emisiva dada.
void buildLightList(SceneData& scene);

}  // namespace mcrt
