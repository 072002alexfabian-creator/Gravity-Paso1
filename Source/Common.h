#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <memory>
#include <vector>

// Tipos y utilidades compartidas (sin estado global, sin hilos).
namespace gravity
{
constexpr double kRate = 44100.0;                 // frecuencia interna y de exportacion
constexpr int kPeakBin = 256;                     // muestras por bloque de picos
constexpr juce::int64 kMinHitSamples = 88;        // 2 ms
constexpr juce::int64 kMaxHitSamples = 441000;    // 10 s

// Audio decodificado (estereo, 44.1 kHz). Inmutable una vez publicado.
struct Source
{
    juce::AudioBuffer<float> audio;
    std::vector<float> pkMin, pkMax;              // minimo / maximo por bloque
    std::vector<juce::int64> onsets;              // candidatos por transitorio
    juce::String name;
    juce::int64 length() const noexcept { return (juce::int64) audio.getNumSamples(); }
};

// Un golpe: inicio, comienzo del fade-out y fin (muestras de la fuente).
struct Hit
{
    juce::int64 start = 0, fadeStart = 0, end = 0;
};

struct Slot
{
    std::vector<Hit> hits;
    int cur = 0;
    float clean = 1.0f;                           // 0 = fade lineal, 1 = exponencial fuerte
};

// Audio listo para el hilo de audio (se crea en el hilo de mensajes).
struct Clip
{
    juce::AudioBuffer<float> audio;
};

juce::int64 snapToZeroCrossing (const juce::AudioBuffer<float>& b, juce::int64 pos, int radius);
std::vector<juce::int64> detectOnsets (const juce::AudioBuffer<float>& b, int maxCount);
juce::AudioBuffer<float> renderHit (const Source& s, const Hit& h, float clean, double outRate);
bool writeWav24 (const juce::File& file, const juce::AudioBuffer<float>& b, double rate);
} // namespace gravity
