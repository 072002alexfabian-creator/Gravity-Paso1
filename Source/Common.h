#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <memory>
#include <vector>

#include "../engine/gravity_engine.h"

#ifndef GRAVITY_LITE
 #define GRAVITY_LITE 0   // 1 = version ligera sin IA (la define CMake con -DGRAVITY_LITE=ON)
#endif

namespace gravity
{
constexpr int kKickCount = 20;                  // este plugin: los 20 mejores kicks de toda la cancion
constexpr int kPeakBin = 32;                     // muestras por bloque de picos
constexpr juce::int64 kMinHitSamples = 88;        // 2 ms

// Audio de un golpe (estereo, 44.1 kHz) con picos precalculados para dibujar.
struct Wave
{
    AudioBuf buf;
    std::vector<float> pkMin, pkMax;
    void build();
    juce::int64 length() const noexcept { return (juce::int64) buf.size(); }
};

// Marcadores sobre el audio crudo del candidato (en muestras).
struct Marks
{
    juce::int64 start = 0, fadeStart = 0, end = 0;
};

struct Cand
{
    std::shared_ptr<Wave> raw;   // golpe real cortado de la bateria aislada
    double timeSec = 0;          // donde esta en la cancion
    float score = 0;             // limpieza (0..1)
    Marks m;
};

struct Slot
{
    std::vector<Cand> c;
    int cur = 0;
    int found = 0;               // golpes de este tipo detectados en los tramos analizados
};

// Audio listo para el hilo de audio.
struct Clip
{
    juce::AudioBuffer<float> audio;
};

juce::int64 snapZero (const AudioBuf& b, juce::int64 pos, int radius);
Marks defaultMarks (const Wave& w);
// Recorte con los marcadores + limpieza del motor (filtro del sonido, caida, gate, fades, normalizacion a -1 dB).
AudioBuf finishShot (const Wave& raw, const Marks& m, float clean, int soundType);
std::unique_ptr<Clip> makeClip (const AudioBuf& out, double hostRate);
} // namespace gravity
