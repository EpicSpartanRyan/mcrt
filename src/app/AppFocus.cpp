// Enfoque en un punto del mundo (clic, set_focus) y guías de composición del visor
#include "app/App.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>

namespace mcrt {

std::string App::blockNameAt(const PathTracer::ProbeHit& h) const {
  switch (h.type) {
    case 0: return "cielo";
    case 2: return "nube";
    case 3: return "océano";
    case 4: return "más allá del clip end";
    default: break;
  }
  const SceneData& si = tracer_.sceneInfo();
  std::string n = tileNameAt(si, h.texture, h.uv);
  if (!n.empty()) return n;
  // Casilla sin identificar (sin caché de texturas vanilla): el nombre del material, marcado con *
  if (h.material >= 0 && size_t(h.material) < si.materialNames.size()) return si.materialNames[size_t(h.material)] + "*";
  return "?";
}

bool App::focusAtImagePoint(float u, float v, PathTracer::ProbeHit& hit, std::string& error) {
  if (!tracer_.hasScene() || !view_.valid()) {
    error = "no hay escena cargada";
    return false;
  }
  if (!(u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f)) {
    error = "el punto queda fuera de la imagen";
    return false;
  }
  const glm::vec2 px(u * float(view_.renderSize.width), v * float(view_.renderSize.height));
  std::vector<PathTracer::ProbeHit> hits;
  if (!tracer_.probe(view_, {px}, hits, error)) return false;
  hit = hits[0];
  if (hit.type == 0 || hit.type == 4) {
    error = hit.type == 0 ? "el rayo no toca nada (cielo)" : "lo que hay está más allá del clip end";
    return false;
  }
  settings_.focusMode = 1;
  settings_.focusPoint = hit.pos;
  settings_.focusDistance = std::max(hit.depth, 0.01f);
  focusBlock_ = blockNameAt(hit);
  focusBlockPoint_ = hit.pos;
  return true;
}

void App::updateFocusPoint() {
  stats_.focusStatus.clear();
  if (settings_.focusMode != 1) return;
  const bool curve = settings_.curvedWorld && tracer_.curvePipelinesReady();
  const float d = focusPointDepth(settings_, camera_, curve, walk_.active);
  char buf[192];
  if (d > 0.01f) {
    settings_.focusDistance = d;
    const bool named = !focusBlock_.empty() && focusBlockPoint_ == settings_.focusPoint;
    std::snprintf(buf, sizeof(buf), "%s%s a %.2f bloques (sigue al punto al mover la cámara)", named ? "Bloque: " : "",
                  named ? focusBlock_.c_str() : "Punto fijo", d);
  } else {
    std::snprintf(buf, sizeof(buf), "El punto de enfoque queda detrás de la cámara: se mantiene %.2f bloques",
                  settings_.focusDistance);
  }
  stats_.focusStatus = buf;
}

void App::drawCompositionOverlay() {
  // Detrás de los paneles y encima de la imagen; no entra en capturas ni PNG (son de la imagen de render)
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  const ImVec2 ds = ImGui::GetIO().DisplaySize;
  const float W = ds.x, H = ds.y;
  if (W < 8.0f || H < 8.0f) return;
  // Recorte 1:1 centrado: fuera, oscurecido
  const float c = std::min(W, H), x0 = (W - c) * 0.5f, y0 = (H - c) * 0.5f;
  const ImU32 dim = IM_COL32(0, 0, 0, 110);
  if (W > H) {
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(x0, H), dim);
    dl->AddRectFilled(ImVec2(x0 + c, 0), ImVec2(W, H), dim);
  } else if (H > W) {
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, y0), dim);
    dl->AddRectFilled(ImVec2(0, y0 + c), ImVec2(W, H), dim);
  }
  dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + c, y0 + c), IM_COL32(255, 255, 255, 200), 0.0f, 0, 1.5f);
  // Rejilla áurea (phi): 38,2 % y 61,8 % del encuadre
  const ImU32 orange = IM_COL32(255, 179, 90, 220);
  for (float f : {0.381966f, 0.618034f}) {
    dl->AddLine(ImVec2(W * f, 0), ImVec2(W * f, H), orange, 1.6f);
    dl->AddLine(ImVec2(0, H * f), ImVec2(W, H * f), orange, 1.6f);
  }
}

}  // namespace mcrt
