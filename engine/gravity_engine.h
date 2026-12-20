// Gravity engine - API publica. C++17 puro: no depende de JUCE.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace gravity {

// ------------------------------------------------------------------ Audio
// Metricas objetivas de un golpe ya renderizado (diagnostico de exportacion)
struct ShotDiag {
    double durMs = 0, peakDb = -200, rmsLowDb = -200, rmsMidDb = -200;   // graves 20-120 Hz, medios 300-3000 Hz (dB relativos a 1.0)
    float first = 0, last = 0;                                          // primera y ultima muestra (canal izquierdo)
    long nonFinite = 0, overOne = 0;                                    // NaN/Inf y muestras con |x| >= 1.0
    bool startsAtZero = false, endsAtZero = false;                      // |muestra| < 0.002
};
struct AudioBuf;
ShotDiag diagnoseShot(const AudioBuf& b);

struct AudioBuf {
    int sr = 44100;
    std::vector<float> l, r;
    size_t size() const { return l.size(); }
    bool empty() const { return l.empty(); }
    double seconds() const { return sr > 0 ? (double)l.size() / sr : 0.0; }
    std::vector<float> mono() const {
        std::vector<float> m(l.size());
        for (size_t i = 0; i < l.size(); ++i) m[i] = 0.5f * (l[i] + (i < r.size() ? r[i] : l[i]));
        return m;
    }
    void resize(size_t n) { l.assign(n, 0.f); r.assign(n, 0.f); }
};

enum class SoundType { Kick = 0, Snare, Clap, HiHat, Bass };
enum class Quality { Fast = 0, Max };

// Devuelve false para cancelar. progress en 0..1.
using Progress = std::function<bool(float)>;

// ------------------------------------------------------------- Cancion
struct SongInfo {
    double bpm = 0;
    double gridOffset = 0;      // segundos hasta el primer pulso (dentro de la region analizada)
    int barPhase = 0;           // pulso (0..3) que se toma como inicio de compas
    int keyRoot = 0;            // 0 = C ... 11 = B
    bool minor = false;
    double tempoConfidence = 0; // 0..1
    double keyConfidence = 0;   // -1..1 (correlacion)
};

std::string keyName(const SongInfo& s);   // p. ej. "F# MENOR"
std::string noteName(int midi);           // p. ej. "F#1"

// Bandas de energia (potencia) del residuo percusivo, una por cuadro.
struct BandEnv {
    std::vector<float> kick, snareLow, snareHigh, clap, hat;
};

struct SeparatedSong {
    int sr = 44100;
    int hop = 512;
    int nFrames = 0;
    AudioBuf perc, harm;   // separacion armonico/percusivo, banda completa, estereo
    BandEnv env;
};

struct Song {
    AudioBuf mix;          // region analizada (puede ser un trozo de la cancion)
    double regionStart = 0;  // segundos de la cancion original donde empieza mix
    SongInfo info;
    SeparatedSong sep;
    bool drumsOnly = false;        // true: la mezcla ya es solo la bateria aislada por IA (no hay fondo que restar)
    std::vector<float> fullMono;   // la cancion completa (mono, mismo sr) para ubicar golpes en todo el tema
    bool ready = false;
};

// Analiza tempo, tonalidad y separa en percusivo/armonico (HPSS).
// Fast: region de 45 s. Max: region de 120 s.
bool analyzeSong(const AudioBuf& input, Quality q, Song& out, Progress cb, std::string& error);

// ------------------------------------------------------------- One-shot
struct Note {
    int step = 0;   // posicion en semicorcheas desde el inicio del patron
    int len = 1;    // duracion en semicorcheas
    int pitch = 60; // MIDI (relativo al one-shot: 60 = tono original del sample)
    int vel = 100;
};

struct CloneResult {
    bool ok = false;
    std::string message;        // explicacion en espanol si ok == false o hay avisos
    AudioBuf shot;              // one-shot limpio, estereo, sin normalizar efectos
    std::vector<Note> pattern;
    int bars = 1;               // compases del patron
    int rootMidi = -1;          // solo bajo: nota detectada del one-shot
    float confidence = 0.f;     // 0..1
    int hitsFound = 0, hitsUsed = 0;
    bool single = false;        // true: golpe real suelto de la cancion; false: apilado de varios
    double timeSec = -1;        // segundo de la cancion donde esta el golpe (solo si single)
    std::vector<double> seedStart;  // segundos (en la cancion) donde empiezan los golpes del mismo grupo; sirven de semilla para el MIDI completo
};

// Devuelve hasta maxCand candidatos ordenados por probabilidad (el primero es el mas probable).
// Cuando la mezcla es densa el tipo puede confundirse: la interfaz deja elegir entre candidatos.
std::vector<CloneResult> cloneCandidates(const Song& song, SoundType type, Quality q, int maxCand = 10, Progress cb = nullptr);
// MIDI de TODA la cancion: ubica en la cancion completa cada golpe que se parece al one-shot elegido.
// Los pasos son semicorcheas desde el inicio del compas que contiene el segundo 0; todos los tipos comparten ese origen.
struct SongMidi {
    std::vector<Note> notes;
    int bars = 0;
    int hits = 0;
    std::vector<Note> loop;   // patron que se repite (1, 2 o 4 compases) sacado de esos mismos golpes
    int loopBars = 1;
};
bool songMidi(const Song& song, const CloneResult& cand, SoundType type, SongMidi& out);
CloneResult cloneOneShot(const Song& song, SoundType type, Quality q, Progress cb = nullptr);  // = el primer candidato

// Reconstruye un bombo limpio (barrido de tono + caida + click) a partir del golpe extraido.
// Devuelve false si el golpe no se parece a un bombo; en ese caso se usa el original.
bool resynthKick(const AudioBuf& in, AudioBuf& out);
// Perfil de diagnostico: 8 bandas (dB relativos) y envolvente cada 10 ms de los primeros 120 ms.
void shotProfile(const AudioBuf& shot, std::vector<float>& bandsDb, std::vector<float>& envDb);
// Snare, clap y hi-hat: ruido regenerado con el mismo espectro y envolvente, sin tonos de fondo.
bool resynthNoise(const AudioBuf& in, AudioBuf& out, SoundType type);
// Bajo: suma de armonicos de la nota detectada (f0 en Hz).
bool resynthBass(const AudioBuf& in, double f0, AudioBuf& out);

// ---------------------------------------------------------------- Render
struct EqBand {
    int type = 0;   // 0 campana, 1 shelf graves, 2 shelf agudos, 3 pasa altos, 4 pasa bajos, 5 notch
    float freq = 1000.f, gainDb = 0.f, q = 1.f;
};

// Modulos de graves (Sub Layer, refuerzo de 40 Hz, clipper). Con los valores por defecto no hacen nada.
struct LowEndParams {
    float subFreq = 48.f;       // Hz, 30..120
    float subDecayMs = 320.f;   // ms hasta -60 dB, 60..1500
    float subMix = 0.f;         // 0 = apagado .. 1 (el pico del sub llega al pico del golpe)
    float wtPos = 0.f;          // 0 = seno puro .. 1 = armonicos impares (morfing)
    bool phaseAuto = true;      // pasa-altos del original + fase del sub alineada a la polaridad del golpe
    bool boostOn = false;       // campana a 40 Hz
    float boostGainDb = 3.5f;   // 0..12
    float boostQ = 1.2f;        // 0.3..4
    float boostFreq = 40.f;
    float clip = 0.f;           // 0 = apagado .. 1
    float ceilingDb = -0.3f;    // -12..0 (nivel de pico final)
    bool drumMode = true;       // el ataque (primeros 3 ms) se recorta menos
    bool any() const { return subMix > 0.001f || boostOn || clip > 0.001f; }
};
void applyLowEnd(AudioBuf& a, const LowEndParams& p);

struct ShotParams {
    LowEndParams low;
    float clean = 0.f;     // 0..1
    float pan = 0.5f;      // 0 = izquierda, 0.5 = centro, 1 = derecha
    float attack = 0.f;    // 0..1
    float fadeIn = 0.f;    // fraccion de la duracion, 0..0.5
    float fadeOut = 0.12f; // fraccion de la duracion, 0..1
    std::vector<EqBand> eq;  // hasta 8
    bool normalize = true;   // pico a normDb
    float normDb = -0.5f;    // nivel de normalizacion por pico (dBFS)
    float fadeCurve = 0.5f;  // 0 = lineal, 0.5 = seno (por defecto), 1 = muy curvo (exponencial)
    bool tailClean = true;
    int soundType = -1;              // 0 kick, 1 snare, 2 clap, 3 hi-hat: aplica el filtrado propio de cada sonido (-1 = ninguno)
    float maxDecayDbPerMs = 0.15f;   // el golpe no puede decaer mas lento que esto (0.15 dB/ms = -60 dB en 400 ms)   // recorta restos (melodias, platos, ambiente) que aparecen despues de que el golpe decae
    bool zeroCross = true;   // el inicio se ajusta al cruce por cero mas cercano (sin clic)
};

AudioBuf renderShot(const AudioBuf& base, const ShotParams& p);
// Fidelidad con CLEAN alto: la banda del cuerpo del sonido (kick < 160 Hz, snare 120-450 Hz) se toma otra vez del corte original,
// asi la limpieza quita ruido y cola pero no adelgaza el golpe. Clap: banda 700-3500 Hz al 60 %.
void restoreBody(AudioBuf& proc, const AudioBuf& dry, int soundType);

// --------------------------------------------------------------- Archivos
bool writeWav24(const std::string& path, const AudioBuf& a);
bool readWav(const std::string& path, AudioBuf& out);  // PCM 16/24/32 y float (usado en pruebas)

// Cancion con solo la bateria: reemplaza la mezcla analizada por la bateria aislada (misma region), recalcula la
// separacion percusiva y el inicio de compas. Tempo y tonalidad se conservan de la cancion original.
// 'drumsSeg' es la bateria aislada de un tramo de la cancion que empieza en segStart (segundos). La mezcla de 'out' pasa a ser ese tramo
// (desde regionStart); fullMono se conserva de la cancion original para el MIDI de toda la cancion.
bool makeDrumsSong(const Song& base, const AudioBuf& drumsSeg, double segStart, Song& out, Progress cb);

// MIDI de varias pistas (formato 1): una pista y un canal MIDI por sonido.
struct MidiTrack {
    std::string name;
    int channel = 0;          // 0..15
    std::vector<Note> notes;
};
bool writeMidiMulti(const std::string& path, const std::vector<MidiTrack>& tracks, int bars, double bpm);

// MIDI: formato 0, 480 ppq. drumsPitch/bajo ya vienen en Note::pitch.
bool writeMidi(const std::string& path, const std::vector<Note>& notes, int bars, double bpm,
               const std::string& trackName);

}  // namespace gravity
