#pragma once
// Carga un GLB (exportado por mcschemora) con tinygltf y lo aplana en SceneData.
#include "scene/SceneData.h"

#include <string>
#include <vector>

namespace mcrt {

bool loadGlbScene(const std::string& path, SceneData& out, std::string& error);
// Varios GLB (baldosas de un mundo) en una sola escena; atlas idénticos se comparten.
bool loadGlbScenes(const std::vector<std::string>& paths, SceneData& out, std::string& error);

// Recalcula la lista de luces (CDF por potencia) con la escala emisiva dada.
void buildLightList(SceneData& scene);

}  // namespace mcrt
