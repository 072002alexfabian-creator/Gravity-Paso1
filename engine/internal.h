// Gravity engine - declaraciones internas entre archivos del motor.
#pragma once
#include "gravity_engine.h"

namespace gravity {

// separate.cpp
SeparatedSong separateHPSS(const AudioBuf& mix, const Progress& progress);

// extract.cpp
int estimateBarPhase(const SeparatedSong& sep, const SongInfo& info);

// analysis.cpp
struct TempoResult {
    double bpm = 0, gridOffset = 0, confidence = 0;
    int barPhase = 0;
};
std::vector<float> onsetEnvelope(const std::vector<float>& mono, int sr, int& hop, int& fftSize);
TempoResult estimateTempo(const std::vector<float>& env, int sr, int hop, int fftSize);
void estimateKey(const std::vector<float>& mono, int sr, SongInfo& info);

}  // namespace gravity
