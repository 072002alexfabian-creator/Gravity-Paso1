#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>
#include <juce_core/juce_core.h>

#include <array>
#include <functional>

#include "Common.h"
#include "../engine/fulltrack.h"

// Analisis de la CANCION COMPLETA, de principio a fin:
//   decode        -> 44.1 kHz estereo (el original estereo no se toca nunca: de el salen el recorte y la exportacion)
//   tileOrder     -> bloques con mas percusion primero (el primero da candidatos en menos de 1 s)
//   analyzeClassic-> todos los bloques con la separacion percusiva clasica, repartidos en un ThreadPool
//   analyzeAi     -> (opcional) HT-Demucs bloque a bloque, solo el stem de bateria; cada bloque reemplaza al clasico
// Ninguna de estas funciones toca el hilo de audio. Todas son cancelables.
class AudioAnalyzer
{
public:
    using Cancel = std::function<bool()>;                                  // true = cancelar
    using Progress = std::function<void (float, const juce::String&)>;     // 0..1 de la fase en curso + rotulo

    // Lo que se ve en pantalla en un momento dado: los 5 mejores golpes de cada tipo de TODA la cancion analizada hasta ahora.
    struct Snapshot
    {
        std::array<gravity::Slot, 3> slots;
        int tiles = 0, tilesDone = 0, tilesAi = 0;
        bool complete() const { return tilesDone >= tiles && tiles > 0; }
    };
    using OnSnapshot = std::function<void (const Snapshot&)>;   // puede llamarse desde varios hilos, pero nunca a la vez

    // WAV / MP3 / FLAC -> estereo a 44.1 kHz.
    static bool decode (const juce::File&, gravity::AudioBuf& out, const Cancel&, const Progress&, juce::String& err);

    // Instala juce::dsp::FFT como unica FFT de la deteccion y la clasificacion del motor.
    static void installFft();

    // Orden de los bloques: mas actividad de bombo + caja a la vez primero. Flujo espectral con juce::dsp::FFT
    // (orden 10, ventana Hann) sobre un downmix mono dedicado; el buffer estereo no se modifica.
    // Si se pasa 'tempo', tambien devuelve el pulso (BPM) de toda la cancion con la misma envolvente.
    static std::vector<int> tileOrder (const gravity::AudioBuf& song, const std::vector<gravity::Tile>& tiles, gravity::TempoInfo* tempo = nullptr);

    // Fase 1: cancion completa con separacion percusiva clasica. El primer bloque se hace en el hilo que llama
    // (candidatos en < 1 s); el resto va a un ThreadPool. false = cancelado.
    static bool analyzeClassic (const gravity::AudioBuf& song, const std::vector<gravity::Tile>& tiles, const std::vector<int>& order,
                                gravity::HitPool& pool, const Cancel&, const Progress&, const OnSnapshot&);

    // Fase 2: HT-Demucs (solo el stem de bateria), un bloque cada vez. false = cancelado o fallo ('note' dice por que).
    static bool analyzeAi (const gravity::AudioBuf& song, const std::vector<gravity::Tile>& tiles, const std::vector<int>& order,
                           gravity::HitPool& pool, const Cancel&, const Progress&, const OnSnapshot&, juce::String& note,
                           int maxTiles = 1 << 20, int* tilesDone = nullptr, bool deep = false);   // deep: toda la cancion, sin tope de tiempo ni parada temprana

    // consolidate=false: vista previa rapida durante el analisis (sin promedio coherente); true = resultado final
    static Snapshot snapshot (const gravity::HitPool&, bool consolidate = true);

    // Cache en disco por hash del archivo + modo del motor (IA si/no + version del analisis).
    static juce::String cacheKey (const juce::File&, bool ai);
    static bool loadCache (const juce::String& key, std::array<gravity::Slot, 3>& out, double* bpm = nullptr);
    static void saveCache (const juce::String& key, const std::array<gravity::Slot, 3>& slots, double bpm = 0.0);
};
