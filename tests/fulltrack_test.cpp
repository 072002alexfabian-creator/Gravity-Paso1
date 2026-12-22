// Prueba del analisis de cancion completa: bloques con contexto, varios hilos, resultados parciales y mejores golpes globales.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include "../engine/fulltrack.h"
#include "../engine/gravity_engine.h"
#include "../engine/internal.h"
#include "../engine/dsp.h"
#include <cmath>
using namespace gravity;
using Clock = std::chrono::steady_clock;
static double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("uso: fulltrack_test cancion.wav carpeta_salida [hilos]\n"); return 2; }
    AudioBuf song;
    if (!readWav(argv[1], song)) { std::printf("no pude leer %s\n", argv[1]); return 2; }
    const int threads = argc > 3 ? std::atoi(argv[3]) : 2;
    const auto tiles = planTiles(song.seconds());
    std::printf("cancion %.1f s -> %zu bloques (nucleo %.1f s + %.1f s de contexto a cada lado), %d hilos\n", song.seconds(), tiles.size(), kTileCoreSec, kTileOverlapSec, threads);
    // tempo: flujo espectral grave + agudo de toda la cancion (misma formula que AudioAnalyzer::tileOrder)
    {
        const auto t1 = Clock::now();
        const std::vector<float> mono = song.mono();
        constexpr int N = 1024, hop = 512, bins = N / 2;
        dsp::FFT fft(N);
        const std::vector<float> win = dsp::hannWindow(N);
        std::vector<dsp::cpx> buf((size_t)N);
        std::vector<float> prev((size_t)bins, 0.f), fl, fh;
        const double fs = song.sr;
        const int lo0 = std::max(1, (int)std::floor(30.0 * N / fs)), lo1 = (int)std::ceil(150.0 * N / fs);
        const int hi0 = (int)std::floor(2000.0 * N / fs), hi1 = std::min(bins - 1, (int)std::ceil(9000.0 * N / fs));
        for (size_t pos = 0; pos + N <= mono.size(); pos += hop) {
            for (int i = 0; i < N; ++i) buf[(size_t)i] = dsp::cpx(mono[pos + (size_t)i] * win[(size_t)i], 0.f);
            fft.forward(buf.data());
            float a = 0, b = 0;
            std::vector<float> mag((size_t)bins);
            for (int k = 0; k < bins; ++k) mag[(size_t)k] = std::abs(buf[(size_t)k]);
            for (int k = lo0; k <= lo1; ++k) a += std::max(0.f, mag[(size_t)k] - prev[(size_t)k]);
            for (int k = hi0; k <= hi1; ++k) b += std::max(0.f, mag[(size_t)k] - prev[(size_t)k]);
            prev = mag; fl.push_back(a); fh.push_back(b);
        }
        double sl = 0, sh = 0; for (float x : fl) sl += x; for (float x : fh) sh += x;
        sl = sl / fl.size() + 1e-9; sh = sh / fh.size() + 1e-9;
        std::vector<float> env(fl.size());
        for (size_t i = 0; i < env.size(); ++i) env[i] = (float)(fl[i] / sl + fh[i] / sh);
        const TempoInfo ti = estimateTempo(env, fs / hop);
        std::printf("tempo: %.1f BPM (confianza %.2f) en %.2f s\n", ti.bpm, ti.confidence, since(t1));
    }
    HitPool pool((int)tiles.size());

    auto doTile = [&](const Tile& t) {
        AudioBuf seg = sliceTile(song, t);
        AudioBuf stem = separateHPSS(seg, nullptr).perc;
        pool.setTile(t.index, analyzeTileClassic(stem, t, seg), false);
    };

    const auto t0 = Clock::now();
    doTile(tiles[0]);
    std::printf("primer bloque listo en %.2f s: kick %d snare %d clap %d\n", since(t0), pool.found(0), pool.found(1), pool.found(2));

    std::atomic<size_t> next{1};
    std::vector<std::thread> th;
    for (int i = 0; i < threads; ++i)
        th.emplace_back([&] { for (size_t k; (k = next++) < tiles.size();) doTile(tiles[k]); });
    for (auto& t : th) t.join();
    std::printf("cancion completa en %.2f s (%.1fx tiempo real): kick %d snare %d clap %d\n", since(t0), song.seconds() / since(t0), pool.found(0), pool.found(1), pool.found(2));

    static const char* names[3] = {"KICK", "SNARE", "CLAP"};
    int problems = 0;
    for (int t = 0; t < 3; ++t) {
        auto best = pool.best(t, t == 0 ? 20 : 5);
        std::printf("\n%s: %d detectados, %zu elegidos\n", names[t], pool.found(t), best.size());
        if (best.size() < 5) { std::printf("  PROBLEMA: menos de 5 candidatos\n"); ++problems; }
        int i = 0;
        for (auto& h : best) {
            ++i;
            std::printf("  #%d t=%6.2fs clean=%.2f pureza=%.2f fit=%.2f dur=%.0f ms  de %d golpes\n", i, h.timeSec, h.clean, h.purity, h.fit[t], 1000.0 * h.shot.seconds(), h.merged);
            writeWav24(std::string(argv[2]) + "/F_" + names[t] + "_0" + std::to_string(i) + ".wav", h.shot);
        }
    }
    // cada golpe pertenece a un solo bloque: no puede haber dos del mismo tipo a menos de 45 ms
    std::printf("\nRESULTADO: %d problema(s)\n", problems);
    return problems ? 1 : 0;
}
