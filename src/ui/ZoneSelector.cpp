#include "ui/ZoneSelector.h"

#include "convert/Process.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mcrt {

namespace {

void help(const char* text) {
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  if (ImGui::BeginItemTooltip()) {
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
  }
}

void copyableText(const std::string& text, bool isError, const char* id) {
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextColored(isError ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s%s",
                     isError ? "ERROR: " : "AVISO: ", text.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PushID(id);
  if (ImGui::SmallButton(isError ? "Copiar error" : "Copiar aviso"))
    ImGui::SetClipboardText((std::string(isError ? "ERROR: " : "AVISO: ") + text).c_str());
  ImGui::PopID();
}

BlockRect ordered(int ax, int az, int bx, int bz) {
  return {std::min(ax, bx), std::min(az, bz), std::max(ax, bx), std::max(az, bz)};
}

// Bloques que cubre todo el archivo (para "Todo" y para encajar la vista). Mundos: las columnas con bloques
// de las regiones ya pintadas; hasta entonces, las regiones enteras (suelen estar casi vacías).
BlockRect fileBounds(const ZoneSelector& z) {
  if (z.kind == ZoneSelector::Kind::World) {
    if (!z.status.world.painted.empty()) return z.status.world.painted;
    if (!z.status.world.bounds.empty()) return z.status.world.bounds;
    if (z.info.ok && z.info.regionCount > 0)
      return {z.info.minRegionX * 512, z.info.minRegionZ * 512, z.info.maxRegionX * 512 + 511,
              z.info.maxRegionZ * 512 + 511};
    return {};
  }
  return z.status.schematic.occupied;
}

void fitView(ZoneSelector& z, const BlockRect& r, ImVec2 size) {
  z.viewX = r.x0 + r.width() * 0.5;
  z.viewZ = r.z0 + r.length() * 0.5;
  z.zoom = std::max(0.01, std::min(size.x / double(r.width()), size.y / double(r.length())) * 0.92);
}

void drawCanvas(ZoneSelector& z, ImVec2 size) {
  size.x = std::max(size.x, 64.0f);
  size.y = std::max(size.y, 64.0f);
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + size.x, p0.y + size.y);
  const ImVec2 c((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
  ImGui::InvisibleButton("##mapa", size,
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                             ImGuiButtonFlags_MouseButtonMiddle);
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();

  const BlockRect bounds = fileBounds(z);
  if (z.zoom <= 0.0) {
    const bool world = z.kind == ZoneSelector::Kind::World;
    const BlockRect& painted = z.status.world.painted;
    if (world && painted.empty() && z.status.running) {
      // esperar a la primera región pintada: las regiones enteras dejan el mapa diminuto
    } else if (world && z.fitSelection && !z.rect.empty()) {
      // la zona y lo pintado a su alrededor, sin pasar de 3 veces la zona (mundos grandes)
      const int m = std::max(z.rect.width(), z.rect.length());
      BlockRect t = z.rect;
      if (!painted.empty())
        t = intersect(BlockRect{std::min(t.x0, painted.x0), std::min(t.z0, painted.z0), std::max(t.x1, painted.x1),
                                std::max(t.z1, painted.z1)},
                      BlockRect{z.rect.x0 - m, z.rect.z0 - m, z.rect.x1 + m, z.rect.z1 + m});
      fitView(z, t, size);
      z.fitSelection = false;
    } else if (!bounds.empty()) {
      fitView(z, bounds, size);
    } else if (!z.rect.empty()) {
      fitView(z, z.rect, size);
    }
  }
  const double zoom = z.zoom > 0.0 ? z.zoom : 1.0;
  auto toScreen = [&](double bx, double bz) {
    return ImVec2(float(c.x + (bx - z.viewX) * zoom), float(c.y + (bz - z.viewZ) * zoom));
  };
  ImGuiIO& io = ImGui::GetIO();
  const double mx = z.viewX + (io.MousePos.x - c.x) / zoom, mz = z.viewZ + (io.MousePos.y - c.y) / zoom;

  // Entrada: rueda = zoom sobre el cursor; derecho/central = mover; izquierdo = rectángulo
  if (hovered && io.MouseWheel != 0.0f) {
    const double nz = std::clamp(zoom * std::pow(1.2, double(io.MouseWheel)), 0.01, 64.0);
    z.viewX = mx - (io.MousePos.x - c.x) / nz;
    z.viewZ = mz - (io.MousePos.y - c.y) / nz;
    z.zoom = nz;
  }
  if (active && (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle))) {
    z.viewX -= io.MouseDelta.x / zoom;
    z.viewZ -= io.MouseDelta.y / zoom;
  }
  if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
    z.selecting = true;
    z.anchorX = int(std::floor(mx));
    z.anchorZ = int(std::floor(mz));
  }
  if (z.selecting) {
    z.rect = ordered(z.anchorX, z.anchorZ, int(std::floor(mx)), int(std::floor(mz)));
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) z.selecting = false;
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(p0, p1, true);
  dl->AddRectFilled(p0, p1, IM_COL32(18, 18, 22, 255));
  if (!bounds.empty())  // lo que cubre el archivo, aunque el mapa aún no haya llegado
    dl->AddRectFilled(toScreen(bounds.x0, bounds.z0), toScreen(bounds.x1 + 1.0, bounds.z1 + 1.0),
                      IM_COL32(30, 30, 36, 255));
  if (z.texture)
    dl->AddImage(z.texture, toScreen(z.mapX, z.mapZ),
                 toScreen(z.mapX + z.mapW / z.mapScale, z.mapZ + z.mapH / z.mapScale));
  if (!z.rect.empty()) {
    const ImVec2 s0 = toScreen(z.rect.x0, z.rect.z0), s1 = toScreen(z.rect.x1 + 1.0, z.rect.z1 + 1.0);
    const float x0 = std::clamp(s0.x, p0.x, p1.x), x1 = std::clamp(s1.x, p0.x, p1.x);
    const float y0 = std::clamp(s0.y, p0.y, p1.y), y1 = std::clamp(s1.y, p0.y, p1.y);
    const ImU32 shade = IM_COL32(0, 0, 0, 120);
    dl->AddRectFilled(p0, ImVec2(p1.x, y0), shade);
    dl->AddRectFilled(ImVec2(p0.x, y1), p1, shade);
    dl->AddRectFilled(ImVec2(p0.x, y0), ImVec2(x0, y1), shade);
    dl->AddRectFilled(ImVec2(x1, y0), ImVec2(p1.x, y1), shade);
    dl->AddRect(s0, s1, IM_COL32(255, 210, 60, 255), 0.0f, 0, 2.0f);
    char dims[64];
    std::snprintf(dims, sizeof(dims), "%d x %d", z.rect.width(), z.rect.length());
    dl->AddText(ImVec2(s0.x + 4.0f, s0.y + 3.0f), IM_COL32(255, 210, 60, 255), dims);
  }
  if (z.kind == ZoneSelector::Kind::World && z.info.ok) {  // spawn
    const ImVec2 sp = toScreen(z.info.spawnX + 0.5, z.info.spawnZ + 0.5);
    dl->AddCircle(sp, 6.0f, IM_COL32(255, 80, 80, 255), 16, 2.0f);
    dl->AddText(ImVec2(sp.x + 8.0f, sp.y - 8.0f), IM_COL32(255, 120, 120, 255), "spawn");
  }
  // Estado del mapa y coordenadas bajo el cursor
  std::string overlay;
  if (z.status.running) overlay = z.status.stage.empty() ? "Cargando el mapa..." : z.status.stage;
  else if (!z.status.error.empty()) overlay = "Sin mapa (ver el error a la derecha)";
  if (!overlay.empty()) {
    dl->AddRectFilled(ImVec2(p0.x + 6, p0.y + 6), ImVec2(p0.x + 14 + ImGui::CalcTextSize(overlay.c_str()).x, p0.y + 28),
                      IM_COL32(0, 0, 0, 170), 3.0f);
    dl->AddText(ImVec2(p0.x + 10, p0.y + 9), IM_COL32(230, 230, 230, 255), overlay.c_str());
  }
  if (hovered) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "X %d   Z %d", int(std::floor(mx)), int(std::floor(mz)));
    const ImVec2 t(p0.x + 10, p1.y - 26);
    dl->AddRectFilled(ImVec2(t.x - 4, t.y - 3), ImVec2(t.x + ImGui::CalcTextSize(buf).x + 4, t.y + 19),
                      IM_COL32(0, 0, 0, 170), 3.0f);
    dl->AddText(t, IM_COL32(230, 230, 230, 255), buf);
  }
  dl->PopClipRect();
}

}  // namespace

void drawZoneSelector(ZoneSelector& z) {
  const char* title = "Elegir zona";
  if (z.open) {
    ImGui::OpenPopup(title);
    z.open = false;
  }
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.88f, vp->WorkSize.y * 0.88f), ImGuiCond_Appearing);
  ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    return;
  const bool isWorld = z.kind == ZoneSelector::Kind::World;
  const SchematicMap& sm = z.status.schematic;
  if (!isWorld && !sm.occupied.empty()) {  // schematic: por defecto todo; nunca fuera del archivo
    if (z.rect.empty()) z.rect = sm.occupied;
    z.rect = intersect(z.rect, BlockRect{0, 0, sm.width - 1, sm.length - 1});
  }

  bool close = false;
  const float panelW = ImGui::GetFontSize() * 23.0f;
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  ImGui::BeginChild("##lienzo", ImVec2(std::max(64.0f, avail.x - panelW - ImGui::GetStyle().ItemSpacing.x), avail.y),
                    ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  drawCanvas(z, ImGui::GetContentRegionAvail());
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("##panel", ImVec2(0, avail.y));

  // --- Archivo
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextUnformatted(pathToUtf8(u8path(z.path).filename()).c_str());
  ImGui::PopTextWrapPos();
  if (isWorld) {
    if (z.info.ok) {
      ImGui::Text("%s  (versión %s)", z.info.name.c_str(), z.info.version.c_str());
      ImGui::Text("Spawn %d %d %d, %d regiones", z.info.spawnX, z.info.spawnY, z.info.spawnZ, z.info.regionCount);
    } else {
      copyableText(z.info.error, true, "info");
    }
  } else if (!sm.occupied.empty()) {
    ImGui::Text("%d x %d x %d bloques (ancho x alto x largo)", sm.width, sm.height, sm.length);
    if (sm.lossy)
      copyableText("mcschemora solo pudo leerlo perdiendo datos (--allow-loss). Si eliges todo se convierte el "
                   "archivo original; un recorte sale de la copia leída.",
                   false, "lossy");
  }

  // --- Estado del mapa
  ImGui::Separator();
  if (z.status.running) {
    ImGui::TextUnformatted(z.status.stage.empty() ? "Cargando el mapa..." : z.status.stage.c_str());
    if (isWorld && z.status.world.total > 0)
      ImGui::ProgressBar(float(z.status.world.done) / float(z.status.world.total), ImVec2(-1, 0));
  } else if (z.status.error.empty()) {
    ImGui::TextDisabled("Mapa listo");
  }
  if (!z.status.error.empty()) copyableText(z.status.error, true, "maperr");
  if (isWorld && z.status.world.failed > 0)
    copyableText(std::to_string(z.status.world.failed) + " región(es) sin pintar: " + z.status.world.warning, false,
                 "mapwarn");

  // --- Zona
  ImGui::Separator();
  ImGui::TextUnformatted(isWorld ? "Zona (coordenadas del mundo)" : "Zona (coordenadas del schematic)");
  int from[2] = {z.rect.x0, z.rect.z0}, to[2] = {z.rect.x1, z.rect.z1};
  bool edited = ImGui::InputInt2("Desde X, Z", from);
  edited |= ImGui::InputInt2("Hasta X, Z", to);
  if (edited) z.rect = ordered(from[0], from[1], to[0], to[1]);
  const BlockRect all = fileBounds(z);
  ImGui::BeginDisabled(all.empty());
  if (ImGui::Button(isWorld ? "Todo el mundo" : "Todo")) z.rect = all;
  ImGui::EndDisabled();
  if (isWorld) {
    ImGui::SameLine();
    ImGui::BeginDisabled(!z.info.ok);
    if (ImGui::Button("Alrededor del spawn")) z.rect = ordered(z.info.spawnX - 48, z.info.spawnZ - 48, z.info.spawnX + 48, z.info.spawnZ + 48);
    ImGui::EndDisabled();
  }
  if (ImGui::Button("Encajar vista")) {
    z.zoom = 0.0;
    z.fitSelection = false;
  }
  help("Botón izquierdo: arrastra un rectángulo sobre el mapa.\nRueda: zoom. Botón derecho o central: mover el mapa.");

  if (isWorld) {
    ImGui::DragIntRange2("Altura Y", &z.world.minY, &z.world.maxY, 1.0f, -64, 320);
    ImGui::SameLine();
    if (ImGui::SmallButton("Toda")) {
      z.world.minY = -64;
      z.world.maxY = 320;
    }
    const char* dims[] = {"overworld", "nether", "end"};
    int d = z.world.dimension == "nether" ? 1 : z.world.dimension == "end" ? 2 : 0;
    if (ImGui::Combo("Dimensión", &d, dims, 3) && z.world.dimension != dims[d]) {
      z.world.dimension = dims[d];
      z.dimensionChanged = true;
      z.zoom = 0.0;
    }
    help("El mapa enseña la superficie (el bloque más alto de cada columna; en el Nether, bajo el techo). "
         "La altura Y solo decide qué se convierte.\nSin límite de tamaño: las zonas grandes se parten en baldosas "
         "que se convierten en paralelo. El límite real es la RAM y la VRAM: cientos de miles de bloques van bien; "
         "decenas de millones tardan y ocupan mucho.");
    const long long w = z.rect.width(), l = z.rect.length();
    const int height = std::abs(z.world.maxY - z.world.minY) + 1;
    const int tileSide = worldTileSide(height);
    const long long tiles = ((w + tileSide - 1) / tileSide) * ((l + tileSide - 1) / tileSide);
    ImGui::Text("Zona: %lld x %lld bloques, %d de alto", w, l, height);
    ImGui::Text("%lld baldosa%s de %d", tiles, tiles == 1 ? "" : "s", tileSide);
    if (w * l * height > 400LL * 1000 * 1000)
      ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "Zona enorme: puede tardar mucho y necesitar mucha RAM/VRAM.");
  } else if (!sm.occupied.empty()) {
    ImGui::Text("Zona: %d x %d de %d x %d columnas", z.rect.width(), z.rect.length(), sm.width, sm.length);
    if (z.rect.contains(sm.occupied)) ImGui::TextDisabled("Todo el schematic: se convierte el archivo original");
  }

  // --- Acciones
  ImGui::Separator();
  const bool ready = !z.rect.empty() && (isWorld ? z.info.ok : !sm.normalized.empty());
  ImGui::BeginDisabled(!ready);
  if (ImGui::Button("Renderizar zona")) {
    z.confirmed = true;
    close = true;
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Cancelar")) close = true;
  if (!isWorld && !z.status.running && !z.status.error.empty()) {
    if (ImGui::Button("Convertir entero (sin mapa)")) {
      z.wholeFile = true;
      close = true;
    }
  }
  ImGui::EndChild();

  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) close = true;
  if (close) {
    z.closed = true;
    z.selecting = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

}  // namespace mcrt
