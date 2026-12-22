// Gravity engine - analisis de la cancion COMPLETA por bloques con contexto (C++17 puro, sin JUCE).
//
//  planTiles     divide la cancion en bloques: cada uno tiene un nucleo propio de ~6.6 s y 0.6 s de contexto a cada lado.
//  analyzeTile   detecta / clasifica / puntua los golpes de la bateria aislada de UN bloque y se queda solo con los
//                que empiezan dentro de su nucleo. Asi ningun golpe se cuenta dos veces y los de las costuras se
//                miden con audio real a ambos lados (el contexto), sin sumar stems en las uniones.
//  HitPool       reune los resultados de todos los bloques (clasicos y/o de IA), en cualquier orden y desde varios
//                hilos, y devuelve en cualquier momento los mejores golpes de toda la cancion.
#pragma once
#include <mutex>
#include <vector>

#include "oneshot.h"

namespace gravity {

constexpr double kTileCoreSec = 6.6;      // 6.6 + 2 x 0.6 = 7.8 s: justo un segmento de HT-Demucs
constexpr double kTileOverlapSec = 0.6;
constexpr int kAiPreferMinTiles = 4;      // con 4 bloques de IA o mas, los candidatos salen SOLO de bloques de IA
constexpr int kAiPreferMinHits = 8;       // ... o en cuanto hay 8 candidatos de IA de ese tipo (con menos bloques por el tope de tiempo)
constexpr int kKeepShotsPerType = 32;     // audio de los 16 mejores por tipo y capa; del resto solo se guardan los datos

struct Tile {
    int index = 0;
    double t0 = 0, t1 = 0;        // audio con contexto que se separa / analiza (segundos de la cancion)
    double own0 = 0, own1 = 0;    // golpes propios del bloque: own0 <= tiempo < own1
};

std::vector<Tile> planTiles(double totalSec, double coreSec = kTileCoreSec, double overlapSec = kTileOverlapSec);

// Copia estereo del tramo [t0, t1) de la cancion (el original no se toca).
AudioBuf sliceTile(const AudioBuf& song, const Tile& tile);

// 'stem' es la bateria aislada (o el residuo percusivo) del tramo sliceTile(song, tile).
// Devuelve solo golpes propios del bloque, de tipo reconocido y con limpieza >= kMinCleanliness.
// 'mix' (opcional): la mezcla original del mismo bloque. Con ella cada golpe recibe una pureza = parte de la energia de la mezcla
// (en los primeros 80 ms, y en el grave para el kick) que pertenece al golpe aislado. Solo se eligen golpes donde la bateria suena
// casi sola: ahi el golpe aislado es practicamente el sonido original.
std::vector<DrumHit> analyzeTile(const AudioBuf& stem, const Tile& tile, const AudioBuf* mix = nullptr);

// Rescate de graves para el modo clasico: el HPSS manda al canal armonico el cuerpo tonal del bombo (y el de cualquier 808), asi que en
// muchas canciones el stem percusivo se queda sin kicks. Devuelve 'perc' + la banda < 150 Hz de la mezcla SOLO alrededor de cada ataque
// de grave (subida brusca de energia, p. ej. el bombo que corta el bajo): ~60 ms sostenido y cola de ~160 ms. El bajo sostenido entre ataques no entra.
AudioBuf rescueLowEnd(const AudioBuf& perc, const AudioBuf& mix);

// Modo clasico completo para un bloque: snares y claps salen del stem percusivo tal cual; los kicks, ademas, del stem con el grave rescatado
// (solo se aceptan los que no coinciden con un snare/clap del stem normal, y si un kick sale en ambos gana el mas limpio).
std::vector<DrumHit> analyzeTileClassic(const AudioBuf& perc, const Tile& tile, const AudioBuf& mix);

// Fidelidad: el stem de la IA solo decide QUE es bateria; el sonido sale de la mezcla ORIGINAL.
// Mascara suave por bin (|stem| / |mezcla|, 0..1) aplicada a la mezcla: conserva el grave, el ataque y la fase reales del tema.
AudioBuf maskFromMix(const AudioBuf& mix, const AudioBuf& stem);

// ---- tempo -----------------------------------------------------------------
struct TempoInfo {
    double bpm = 0;          // 0 = no hay pulso claro
    double confidence = 0;   // 0..1: cuanto destaca el pulso sobre el resto de periodos
};
// 'env' es la fuerza de ataque por cuadro (flujo espectral grave + agudo, de toda la cancion) y 'fps' los cuadros por segundo.
// Autocorrelacion con peine de armonicos y plegado al rango 70-160 BPM.
TempoInfo estimateTempo(const std::vector<float>& env, double fps);

class HitPool {
public:
    explicit HitPool(int tileCount);

    // Guarda (o reemplaza) el resultado de un bloque. ai = true: lo aislo la red neuronal.
    void setTile(int tile, std::vector<DrumHit> hits, bool ai);
    // Descarta todo lo que vino de la IA (si falla a mitad): vuelve a ser puramente clasico.
    void dropAi();

    int tileCount() const { return (int)tiles_.size(); }
    int tilesDone() const;      // bloques con algun resultado (clasico o IA)
    int tilesAi() const;        // bloques cuyo resultado es de la IA
    bool complete() const { return tilesDone() == tileCount(); }
    bool fullyAi() const { return tilesAi() == tileCount(); }
    int found(int type) const;  // golpes de ese tipo que pasan el umbral de limpieza, en todos los bloques hechos

    // Los n mejores de toda la cancion (mejor primero, separados al menos 0.45 s). Por bloque se usa el
    // resultado de la IA si lo hay y, si no, el clasico.
    std::vector<DrumHit> best(int type, int n, bool consolidate = true) const;

private:
    struct Layer {
        bool done = false;
        std::vector<DrumHit> hits;
    };
    struct TileSlot {
        Layer classic, ai;
    };
    // con suficientes bloques de IA se usan solo esos (sus golpes son mas limpios y no son comparables con los clasicos)
    const Layer* active(const TileSlot& s, bool aiOnly) const { return s.ai.done ? &s.ai : ((s.classic.done && !aiOnly) ? &s.classic : nullptr); }
    bool aiOnlyLocked(int type) const {   // el modo clasico solo rellena si la IA no ha dado candidatos suficientes de ese tipo
        int n = 0, hits = 0;
        for (const auto& t : tiles_) if (t.ai.done) { ++n; for (const auto& h : t.ai.hits) if (h.type == type && !h.shot.empty()) ++hits; }
        return n >= kAiPreferMinTiles || hits >= kAiPreferMinHits;
    }
    void trim(bool ai);   // quita el audio de los que no estan entre los mejores de su tipo (ahorra memoria)

    mutable std::mutex mu_;
    std::vector<TileSlot> tiles_;
};

}  // namespace gravity
