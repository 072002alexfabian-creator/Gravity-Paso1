// Prueba del selector de golpes con una cancion real: tramos -> residuo percusivo (HPSS) -> golpes -> 5 mejores por tipo.
#include <cstdio>
#include <cstdlib>
#include <string>
#include "../engine/gravity_engine.h"
#include "../engine/internal.h"
#include "../engine/oneshot.h"
using namespace gravity;

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("uso: oneshot_test cancion.wav carpeta_salida\n"); return 2; }
    AudioBuf song;
    if (!readWav(argv[1], song)) { std::printf("no pude leer %s\n", argv[1]); return 2; }
    std::string out = argv[2];
    const auto wins = chooseDrumWindows(song, 3, 8.0);
    std::printf("cancion %.1f s, %zu tramos:", song.seconds(), wins.size());
    for (auto& w : wins) std::printf(" [%.1f..%.1f]", w.first, w.first + w.second);
    std::printf("\n");

    std::vector<DrumHit> all;
    for (auto& w : wins) {
        AudioBuf seg; seg.sr = song.sr;
        const size_t a = (size_t)(w.first * song.sr), n = (size_t)(w.second * song.sr);
        seg.l.assign(song.l.begin() + a, song.l.begin() + a + n);
        seg.r.assign(song.r.begin() + a, song.r.begin() + a + n);
        SeparatedSong sep = separateHPSS(seg, nullptr);
        auto hits = analyzeDrumHits(sep.perc, w.first);
        std::printf("  tramo %.1f s: %zu golpes\n", w.first, hits.size());
        for (auto& h : hits) all.push_back(std::move(h));
    }
    if (getenv("DUMP")) for (auto& h : all) std::printf("  t=%.2f type=%d fit %.2f %.2f %.2f  kick %.2f body %.2f noise %.2f bursts %d\n", h.timeSec, h.type, h.fit[0], h.fit[1], h.fit[2], h.skick, h.sbody, h.snoise, h.bursts);
    int typed[4] = {0, 0, 0, 0};
    for (auto& h : all) typed[h.type < 0 ? 3 : h.type]++;
    std::printf("total %zu golpes: kick %d, snare %d, clap %d, sin tipo %d\n", all.size(), typed[0], typed[1], typed[2], typed[3]);

    static const char* names[3] = {"KICK", "SNARE", "CLAP"};
    int problems = 0;
    for (int t = 0; t < 3; ++t) {
        int found = 0;
        auto best = pickBest(all, (SoundType)t, 5, &found);
        std::printf("\n%s: %d detectados, %zu elegidos\n", names[t], found, best.size());
        if (best.size() < 3) { std::printf("  PROBLEMA: menos de 3 candidatos\n"); ++problems; }
        int i = 0;
        for (auto& h : best) {
            ++i;
            ShotParams sp; sp.soundType = t; sp.clean = 1.0f; sp.normalize = true; sp.normDb = -1.0f;
            sp.fadeIn = 0.f; sp.fadeOut = 0.15f;
            AudioBuf r = renderShot(h.shot, sp);
            ShotDiag dg = diagnoseShot(r);
            std::printf("  #%d t=%6.2fs clean=%.2f (fit %.2f pre %.2f free %.2f tail %.2f lvl %.2f) bursts=%d free=%4.0fms dur=%4.0fms peak=%.1fdB low=%.1f mid=%.1f ini0=%d fin0=%d nan=%ld\n",
                        i, h.timeSec, h.clean, h.fit[t], h.pre, h.free, h.tail, h.level, h.bursts, h.freeMs, dg.durMs, dg.peakDb,
                        dg.rmsLowDb, dg.rmsMidDb, dg.startsAtZero, dg.endsAtZero, dg.nonFinite);
            if (dg.nonFinite > 0 || dg.overOne > 0) ++problems;
            writeWav24(out + "/" + names[t] + "_0" + std::to_string(i) + ".wav", r);
        }
    }
    std::printf("\nRESULTADO: %d problema(s)\n", problems);
    return problems ? 1 : 0;
}
