#include "app/UiSounds.h"

// PARA CLAUDE: reproducción con PlaySound de winmm (SND_MEMORY | SND_ASYNC) sobre los WAV
// CC0 incrustados en UiSoundsData.h. Sin dependencias nuevas y sin bloquear el frame.
// PlaySound solo suena un sonido a la vez: uno nuevo corta el anterior, que para clicks de
// UI es lo deseado. Si algún día se quieren varios a la vez o volumen, tocaría XAudio2 o
// miniaudio; para dos sonidos no vale la pena. Revisar: que el volumen de los WAV elegidos
// por Bryan (obturador 0.25 s, escritura 1.18 s) no resulte molesto en uso real.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

#include "app/UiSoundsData.h"
#endif

namespace mcrt {

void playUiSound(UiSound sound) {
#ifdef _WIN32
  // PARA CLAUDE (2026-12-21): RenderDone/AllRendersDone elegidos por Bryan entre
  // candidatos sintetizados (pluck y nivel-up); ver UiSoundsData.h.
  const void* data = sound == UiSound::Shutter         ? static_cast<const void*>(kShutterWav)
                     : sound == UiSound::Writing       ? static_cast<const void*>(kWritingWav)
                     : sound == UiSound::RenderDone    ? static_cast<const void*>(kRenderDoneWav)
                                                       : static_cast<const void*>(kAllRendersDoneWav);
  // SND_NODEFAULT: si algo falla, silencio en vez del ding del sistema.
  PlaySoundW(static_cast<LPCWSTR>(data), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
#else
  (void)sound;
#endif
}

void stopUiSounds() {
#ifdef _WIN32
  PlaySoundW(nullptr, nullptr, 0);
#endif
}

}  // namespace mcrt
