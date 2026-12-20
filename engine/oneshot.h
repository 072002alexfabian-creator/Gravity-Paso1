// Gravity engine - golpes sueltos de una bateria aislada: deteccion, clasificacion por espectro,
// puntuacion de limpieza y seleccion de los mejores. C++17 puro, sin JUCE.
#pragma once
#include <utility>
#include <vector>

#include "gravity_engine.h"

namespace gravity {

// Backend de FFT. Por defecto el motor usa su propia FFT (dsp.h). El plugin instala juce::dsp::FFT aqui
// (AudioAnalyzer::installFft), de modo que toda la deteccion y la clasificacion usan una sola FFT de JUCE.
// 'in' son n muestras reales ya ventaneadas (n potencia de 2); 'mag' recibe n/2+1 magnitudes |X[k]|.
using FftMagFn = void (*)(const float* in, int n, float* mag);
void setFftBackend(FftMagFn fn);

// Golpes con limpieza por debajo de este umbral se descartan antes de armar GOLPE < n / N >.
constexpr float kMinCleanliness = 0.30f;

struct DrumHit {
    double timeSec = 0;        // segundo de la cancion donde empieza el golpe
    int type = -1;             // SoundType (0 kick, 1 snare, 2 clap) o -1 si no se reconoce
    float fit[3] = {0, 0, 0};  // parecido espectral a kick / snare / clap (0..1)
    float clean = 0;           // limpieza global (0..1)
    float pre = 0, free = 0, tail = 0, level = 0;   // componentes de la limpieza (0..1)
    double freeMs = 0;         // ventana libre hasta el siguiente golpe
    float sbody = 0, snoise = 0, skick = 0;   // fracciones espectrales (diagnostico)
    float purity = 1;          // 0..1: cuanto del audio de la MEZCLA original en ese instante es el golpe (1 = suena casi solo)
    float heft = 0;            // solo kicks: peso (subgrave 30-90 Hz tras el clic) y poco ruido de agudos tras el clic (0..1)
    int bursts = 0;            // rafagas de energia en la banda media (aplauso)
    int merged = 1;            // de cuantos golpes iguales sale este one-shot (1 = un solo golpe, sin consolidar)
    AudioBuf shot;             // audio cortado (estereo); solo se rellena en golpes reconocidos
};

// Tramos de la cancion (inicio, duracion en segundos) donde conviene aislar la bateria: los que
// tienen mas actividad a la vez en graves y agudos. No se solapan.
std::vector<std::pair<double, double>> chooseDrumWindows(const AudioBuf& song, int count, double windowSec);

// Detecta, clasifica y puntua todos los golpes de un tramo de bateria aislada (o de su residuo percusivo).
// offsetSec es el segundo de la cancion donde empieza 'stem'. Los golpes a menos de 80 ms de los bordes se ignoran.
std::vector<DrumHit> analyzeDrumHits(const AudioBuf& stem, double offsetSec);

// Los n golpes mas limpios de un tipo (mejor primero), separados al menos 0.45 s entre si.
// 'found' recibe cuantos golpes de ese tipo se detectaron.
std::vector<DrumHit> pickBest(const std::vector<DrumHit>& all, SoundType type, int n, int* found = nullptr);

}  // namespace gravity
