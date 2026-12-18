#pragma once
// Diálogo "Elegir zona": mapa 2D desde arriba del archivo arrastrado (schematic o mundo .zip) sobre el
// que se arrastra un rectángulo con el ratón. Solo ImGui: la textura del mapa la crea la app.
#include "convert/AnvilWorld.h"
#include "convert/TopDownMap.h"

#include <imgui.h>

#include <string>

namespace mcrt {

struct ZoneSelector {
  enum class Kind { Schematic, World };

  // Lo rellena la app al abrir
  bool           open = false;     // true = abrir el diálogo en este frame
  Kind           kind = Kind::Schematic;
  std::string    path;
  WorldInfo      info;             // mundos
  WorldSelection world;            // mundos: Y y dimensión (el rectángulo va en 'rect')
  BlockRect      rect;             // zona elegida: mundo = coordenadas de mundo; schematic = locales

  // Lo actualiza la app cada frame
  MapBuilder::Status status;
  ImTextureID    texture = 0;      // 0 = aún sin mapa
  int            mapW = 0, mapH = 0;
  double         mapScale = 1.0;   // px de textura por bloque
  int            mapX = 0, mapZ = 0;  // bloque en el píxel (0,0) de la textura

  // Vista del mapa (bloques en el centro del lienzo y píxeles de pantalla por bloque)
  double viewX = 0, viewZ = 0, zoom = 0;  // zoom 0 = encajar en cuanto haya mapa
  bool   fitSelection = false;  // al encajar: la zona elegida con margen (mundos al abrir), no todo el archivo
  bool   selecting = false;
  int    anchorX = 0, anchorZ = 0;

  // Resultado (la app los lee y los pone a false)
  bool confirmed = false;          // convertir 'rect'
  bool wholeFile = false;          // schematic sin mapa: convertir el archivo entero
  bool closed = false;             // cerrado (aceptado o cancelado): liberar el mapa
  bool dimensionChanged = false;   // mundo: rehacer el mapa de world.dimension
};

void drawZoneSelector(ZoneSelector& z);

}  // namespace mcrt
