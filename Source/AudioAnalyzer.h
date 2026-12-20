#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>
#include <juce_core/juce_core.h>

#include <array>
#include <functional>

#include "Common.h"
#include "../engine/oneshot.h"

// Analisis de la cancion: decodificacion, via rapida (percusion clasica), aislamiento por IA en bloques
// cancelables y cache en disco. No toca el hilo de audio.
class AudioAnalyzer
{
public:
    using Cancel = std::function<bool()>;                                  // true = cancelar
    using Progress = std::function<void (float, const juce::String&)>;

    // WAV / MP3 / FLAC -> estereo a 44.1 kHz. El audio original estereo queda intacto para recortar y exportar.
    static bool decode (const juce::File&, gravity::AudioBuf& out, const Cancel&, const Progress&, juce::String& err);

    // Via rapida: un tramo inicial (20 s por defecto) con la separacion percusiva clasica.
    // startSec < 0: el mejor tramo; startSec >= 0: ese rango (ventana inicial o seleccion).
    static std::array<gravity::Slot, 3> fastPass (const gravity::AudioBuf& song, double seconds = 20.0, double startSec = -1.0);

    // Instala juce::dsp::FFT como unica FFT de la deteccion y la clasificacion del motor.
    static void installFft();

    // Aislamiento con IA (HT-Demucs) de 3 tramos, en bloques; devuelve false si se cancela o no hay IA.
    static bool refine (const gravity::AudioBuf& song, std::array<gravity::Slot, 3>& out, const Cancel&, const Progress&, juce::String& note);

    // Cache por hash del archivo + parametros (IA si/no + version del analisis).
    static juce::String cacheKey (const juce::File&, bool ai);
    static bool loadCache (const juce::String& key, std::array<gravity::Slot, 3>& out);
    static void saveCache (const juce::String& key, const std::array<gravity::Slot, 3>& slots);

    // Tramos con mas bateria: flujo espectral con juce::dsp::FFT (orden 10, ventana Hann) sobre un downmix mono.
    // El buffer estereo original no se toca (se usa para recortar y exportar).
    static std::vector<std::pair<double, double>> chooseWindows (const gravity::AudioBuf& song, int count, double windowSec);

    static std::array<gravity::Slot, 3> pick (const std::vector<gravity::DrumHit>& hits);
};
