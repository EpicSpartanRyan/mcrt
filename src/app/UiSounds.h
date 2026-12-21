#pragma once
// Sonidos cortos de la UI (pedidos por Bryan): obturador al guardar una toma y escritura
// al guardar un preset a mano. Nunca en el autoguardado. El botón de altavoz arriba a la
// izquierda los silencia (App::uiSounds_, persistido en %APPDATA%/mcrt/ui_sounds.txt).
namespace mcrt {

// RenderDone: pluck al terminar cada render. AllRendersDone: nivel-up al terminar
// todas las renders del lote (en la ultima se omite el pluck individual).
enum class UiSound { Shutter, Writing, RenderDone, AllRendersDone };

// Reproduce sin bloquear (asíncrono). En no-Windows es un no-op.
void playUiSound(UiSound sound);
// Corta el sonido que esté sonando (al silenciar desde el botón).
void stopUiSounds();

}  // namespace mcrt
