#pragma once
// Sonidos cortos de la UI (pedidos por Bryan): obturador al guardar una toma y escritura
// al guardar un preset a mano. Nunca en el autoguardado. El botón de altavoz arriba a la
// izquierda los silencia (App::uiSounds_, persistido en %APPDATA%/mcrt/ui_sounds.txt).
namespace mcrt {

enum class UiSound { Shutter, Writing };

// Reproduce sin bloquear (asíncrono). En no-Windows es un no-op.
void playUiSound(UiSound sound);
// Corta el sonido que esté sonando (al silenciar desde el botón).
void stopUiSounds();

}  // namespace mcrt
