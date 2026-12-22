// Gravity engine - golpes sueltos de una bateria aislada: deteccion, clasificacion, limpieza y seleccion.
#include "oneshot.h"

#include <atomic>
#include <memory>

#include <algorithm>
#include <cmath>
#include <numeric>

#include "dsp.h"

namespace gravity {
namespace {

inline float sat(float x) { return x < 0.f ? 0.f : (x > 1.f ? 1.f : x); }

std::atomic<FftMagFn> g_fft{nullptr};

// magnitudes |X[k]| (k = 0..n/2) de n muestras reales; usa el backend instalado o la FFT propia del motor
void fftMag(const float* in, int n, float* mag) {
    if (FftMagFn fn = g_fft.load()) { fn(in, n, mag); return; }
    static thread_local std::vector<dsp::cpx> buf;
    static thread_local int bn = 0;
    static thread_local std::unique_ptr<dsp::FFT> fft;
    if (bn != n || !fft) { fft = std::make_unique<dsp::FFT>(n); bn = n; }
    buf.assign((size_t)n, dsp::cpx(0.f, 0.f));
    for (int i = 0; i < n; ++i) buf[(size_t)i] = dsp::cpx(in[i], 0.f);
    fft->forward(buf.data());
    for (int k = 0; k <= n / 2; ++k) mag[k] = std::abs(buf[(size_t)k]);
}

// ------------------------------------------------------------------ flujo espectral
// Devuelve el flujo (subida de energia por cuadro) en las bandas [loHz, hiHz).
std::vector<float> fluxBand(const std::vector<float>& m, int sr, int N, int hop, double loHz, double hiHz) {
    if (m.size() < (size_t)N * 2) return {};
    const int nFr = (int)((m.size() - N) / hop) + 1;
    const auto win = dsp::hannWindow(N);
    const int k0 = std::max(1, (int)std::round(loHz * N / sr));
    const int k1 = std::min(N / 2, std::max(k0 + 1, (int)std::round(hiHz * N / sr)));
    std::vector<float> frame((size_t)N), mag((size_t)N / 2 + 1);
    std::vector<float> prev((size_t)(k1 - k0), 0.f), cur((size_t)(k1 - k0));
    std::vector<float> flux((size_t)nFr, 0.f);
    for (int i = 0; i < nFr; ++i) {
        const float* x = &m[(size_t)i * hop];
        for (int n = 0; n < N; ++n) frame[(size_t)n] = x[n] * win[(size_t)n];
        fftMag(frame.data(), N, mag.data());
        float f = 0.f;
        for (int k = k0; k < k1; ++k) {
            cur[(size_t)(k - k0)] = std::log1p(200.f * mag[(size_t)k] / (float)N);
            if (i > 0) f += std::max(0.f, cur[(size_t)(k - k0)] - prev[(size_t)(k - k0)]);
        }
        flux[(size_t)i] = f;
        prev = cur;
    }
    return flux;
}

// Onsets (muestra aproximada) de la bateria: flujo en banda ancha + umbral adaptativo.
std::vector<long> onsetsOf(const std::vector<float>& m, int sr) {
    const int N = 1024, hop = 256;
    const auto flux = fluxBand(m, sr, N, hop, 30.0, 16000.0);
    const int nFr = (int)flux.size();
    if (nFr < 16) return {};
    std::vector<double> cs((size_t)nFr + 1, 0.0);
    for (int i = 0; i < nFr; ++i) cs[(size_t)i + 1] = cs[(size_t)i] + flux[(size_t)i];
    const float p98 = dsp::percentile(flux, 0.98);
    const int W = 43;
    std::vector<int> peaks;
    for (int i = 3; i < nFr - 3; ++i) {
        const int a = std::max(0, i - W), b = std::min(nFr, i + W + 1);
        const double mean = (cs[(size_t)b] - cs[(size_t)a]) / (b - a);
        const float thr = (float)(1.3 * mean) + 0.12f * p98;
        const float v = flux[(size_t)i];
        if (v < thr) continue;
        bool isMax = true;
        for (int d = -3; d <= 3 && isMax; ++d)
            if (d != 0 && flux[(size_t)(i + d)] > v) isMax = false;
        if (!isMax) continue;
        const int minSep = (int)(0.045 * sr / hop);
        if (!peaks.empty() && i - peaks.back() < minSep) {
            if (v > flux[(size_t)peaks.back()]) peaks.back() = i;
            continue;
        }
        peaks.push_back(i);
    }
    std::vector<long> out;
    for (int p : peaks) out.push_back((long)p * hop + N / 4);
    return out;
}

// Inicio del golpe a nivel de muestra: sube desde el pico hacia atras hasta el 10 % y se ajusta al cruce por cero.
long refineStart(const std::vector<float>& m, long approx, int sr) {
    const long n = (long)m.size();
    const long a = std::max(0L, approx - 768), b = std::min(n, approx + 1792);
    if (b - a < 64) return std::min(std::max(0L, approx), n - 1);
    const int sm = 32;
    long pk = a;
    float pv = 0.f;
    for (long i = a; i < b; ++i) {
        float e = 0.f;
        for (int k = 0; k < sm && i + k < n; k += 4) e = std::max(e, std::fabs(m[(size_t)(i + k)]));
        if (e > pv) { pv = e; pk = i; }
    }
    long s = pk;
    const long lim = std::max(0L, pk - (long)(0.012 * sr));
    while (s > lim) {
        float e = 0.f;
        for (int k = 0; k < sm && s + k < n; k += 4) e = std::max(e, std::fabs(m[(size_t)(s + k)]));
        if (e < 0.10f * pv) break;
        --s;
    }
    // cruce por cero mas cercano (+-1.5 ms) sin pasarse del pico
    long best = s;
    for (int d = 0; d <= 64; ++d) {
        bool found = false;
        for (int sg = -1; sg <= 1; sg += 2) {
            const long i = s + sg * d;
            if (i < 0 || i + 1 >= n || i > pk) continue;
            const float x0 = m[(size_t)i], x1 = m[(size_t)(i + 1)];
            if (x0 == 0.f || ((x0 < 0.f) != (x1 < 0.f))) { best = (std::fabs(x0) <= std::fabs(x1)) ? i : i + 1; found = true; break; }
        }
        if (found) break;
    }
    return best;
}

struct Spec {
    float band[6] = {0, 0, 0, 0, 0, 0};   // fracciones de potencia: 30-90, 90-180, 180-400, 400-1500, 1500-5000, 5000-16000 Hz
    float kick = 0.f;                      // fraccion 40-120 Hz
    float body = 0.f;                      // fraccion 150-260 Hz (cuerpo de caja)
    float noise = 0.f;                     // fraccion > 3 kHz (bordona)
    float flat = 0.f;                      // planitud espectral 1-8 kHz (1 = ruido blanco)
    float centroid = 0.f;
};

Spec spectrumOf(const std::vector<float>& m, long start, int sr) {
    Spec sp;
    const int len = 3072, NF = 4096;
    if (start + len >= (long)m.size()) return sp;
    static const double edges[7] = {30, 90, 180, 400, 1500, 5000, 16000};
    std::vector<float> frame((size_t)NF, 0.f), mg((size_t)NF / 2 + 1);
    for (int i = 0; i < len; ++i) {
        float w = 1.f;
        if (i > len * 3 / 4) w = 0.5f + 0.5f * std::cos((float)dsp::kPi * (float)(i - len * 3 / 4) / (float)(len / 4));
        frame[(size_t)i] = m[(size_t)(start + i)] * w;
    }
    fftMag(frame.data(), NF, mg.data());
    double tot = 1e-18, cen = 0.0, logSum = 0.0, linSum = 0.0;
    int nFlat = 0;
    double bp[6] = {0, 0, 0, 0, 0, 0}, pk = 0, pb = 0, pn = 0;
    for (int k = 1; k < NF / 2; ++k) {
        const double f = (double)k * sr / NF;
        if (f < 30.0 || f >= 16000.0) continue;
        const double p = (double)mg[(size_t)k] * (double)mg[(size_t)k];
        tot += p;
        cen += p * f;
        if (f >= 40.0 && f < 120.0) pk += p;
        if (f >= 150.0 && f < 260.0) pb += p;
        if (f >= 3000.0) pn += p;
        for (int b = 0; b < 6; ++b)
            if (f >= edges[b] && f < edges[b + 1]) { bp[b] += p; break; }
        if (f >= 1000.0 && f < 8000.0) { logSum += std::log(p + 1e-12); linSum += p; ++nFlat; }
    }
    for (int b = 0; b < 6; ++b) sp.band[b] = (float)(bp[b] / tot);
    sp.centroid = (float)(cen / tot);
    sp.kick = (float)(pk / tot); sp.body = (float)(pb / tot); sp.noise = (float)(pn / tot);
    if (nFlat > 0) sp.flat = (float)(std::exp(logSum / nFlat) / (linSum / nFlat + 1e-12));
    return sp;
}

// Rafagas de energia en la banda media (700-4000 Hz) durante los primeros 50 ms: un aplauso tiene varias.
int burstsOf(const std::vector<float>& m, long start, int sr) {
    const long n = (long)m.size();
    const long len = (long)(0.075 * sr);
    if (start + len >= n) return 0;
    std::vector<float> x(m.begin() + start, m.begin() + start + len);
    dsp::filterZeroPhase(x, dsp::Biquad::design(dsp::Biquad::HighPass, sr, 700.0, 0.0, 0.707));
    dsp::filterZeroPhase(x, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 4000.0, 0.0, 0.707));
    const int w = std::max(8, (int)(0.0015 * sr));
    std::vector<float> e((size_t)len, 0.f);
    double acc = 0.0;
    for (long i = 0; i < len; ++i) {
        acc += std::fabs(x[(size_t)i]);
        if (i >= w) acc -= std::fabs(x[(size_t)(i - w)]);
        e[(size_t)i] = (float)(acc / w);
    }
    const long lim = (long)(0.050 * sr);
    float mx = 0.f;
    for (long i = 0; i < lim; ++i) mx = std::max(mx, e[(size_t)i]);
    if (mx <= 1e-6f) return 0;
    const int half = (int)(0.0025 * sr);
    std::vector<long> pk;
    for (long i = half; i < lim - half; ++i) {
        if (e[(size_t)i] < 0.3f * mx) continue;
        bool isMax = true;
        for (int d = -half; d <= half; d += 4)
            if (e[(size_t)(i + d)] > e[(size_t)i]) { isMax = false; break; }
        if (isMax && (pk.empty() || i - pk.back() > (long)(0.004 * sr))) pk.push_back(i);
    }
    int count = pk.empty() ? 0 : 1;
    for (size_t j = 1; j < pk.size(); ++j) {
        float valley = 1e9f;
        for (long i = pk[j - 1]; i <= pk[j]; ++i) valley = std::min(valley, e[(size_t)i]);
        if (valley < 0.75f * std::min(e[(size_t)pk[j - 1]], e[(size_t)pk[j]])) ++count;
    }
    return count;
}

float typeFit(const Spec& s, int bursts, int type) {
    const float low = s.band[0] + s.band[1];
    if (type == 0) {   // bombo: energia dominante 40-120 Hz, casi nada arriba
        return sat((std::max(s.kick, 0.8f * low) - 0.40f) / 0.25f) * sat((0.30f - s.noise) / 0.25f);
    }
    if (type == 1) {   // caja: cuerpo 150-260 Hz Y ruido de bordona > 3 kHz, sin subgrave dominante
        const float tonal = s.flat < 0.05f ? 0.75f : 1.0f;   // armonicos sostenidos (melodia encima) penalizan
        const float A = sat((s.body - 0.12f) / 0.15f) * sat((s.noise - 0.04f) / 0.08f);   // caja con cuerpo dominante
        const float B = sat((s.noise - 0.25f) / 0.15f) * sat((s.body - 0.07f) / 0.05f);   // caja con bordona dominante
        return std::max(A, B) * sat((0.40f - s.kick) / 0.25f) * (bursts <= 3 ? 1.0f : 0.8f) * tonal;
    }
    // aplauso: 1-5 kHz, poco subgrave, microrafagas en los primeros 30 ms
    const float mid = s.band[3] + s.band[4];
    return sat((mid - 0.50f) / 0.25f) * sat((0.12f - s.kick) / 0.10f) * sat((0.10f - s.body) / 0.08f) * (bursts >= 2 ? 1.0f : 0.5f);
}

}  // namespace

void setFftBackend(FftMagFn fn) { g_fft.store(fn); }

// ============================================================================ ventanas
std::vector<std::pair<double, double>> chooseDrumWindows(const AudioBuf& song, int count, double windowSec) {
    std::vector<std::pair<double, double>> out;
    const double total = song.seconds();
    if (song.empty() || count < 1) return out;
    if (total <= windowSec * count * 1.15) {
        out.push_back({0.0, total});
        return out;
    }
    const auto m = song.mono();
    const int sr = song.sr, N = 1024, hop = 512;
    const auto fl = fluxBand(m, sr, N, hop, 30.0, 150.0);
    const auto fh = fluxBand(m, sr, N, hop, 2000.0, 9000.0);
    const int nFr = (int)std::min(fl.size(), fh.size());
    if (nFr < 8) { out.push_back({0.0, std::min(total, windowSec * count)}); return out; }
    const double fps = (double)sr / hop;
    const int W = (int)(windowSec * fps);
    std::vector<double> cl((size_t)nFr + 1, 0.0), ch((size_t)nFr + 1, 0.0);
    for (int i = 0; i < nFr; ++i) {
        cl[(size_t)i + 1] = cl[(size_t)i] + fl[(size_t)i];
        ch[(size_t)i + 1] = ch[(size_t)i] + fh[(size_t)i];
    }
    struct Cand { int i; double s; };
    std::vector<Cand> c;
    const int step = (int)fps;                       // cada segundo
    const int margin = (int)(1.0 * fps);
    for (int i = margin; i + W + margin <= nFr; i += std::max(1, step))
        c.push_back({i, std::sqrt((cl[(size_t)i + W] - cl[(size_t)i]) * (ch[(size_t)i + W] - ch[(size_t)i]))});
    std::sort(c.begin(), c.end(), [](const Cand& a, const Cand& b) { return a.s > b.s; });
    std::vector<int> chosen;
    for (const auto& k : c) {
        bool ok = true;
        for (int j : chosen)
            if (std::abs(j - k.i) < W) { ok = false; break; }
        if (!ok) continue;
        chosen.push_back(k.i);
        if ((int)chosen.size() >= count) break;
    }
    std::sort(chosen.begin(), chosen.end());
    for (int i : chosen) out.push_back({(double)i / fps, windowSec});
    if (out.empty()) out.push_back({0.0, std::min(total, windowSec * count)});
    return out;
}

// =========================================================================== analisis
std::vector<DrumHit> analyzeDrumHits(const AudioBuf& stem, double offsetSec) {
    std::vector<DrumHit> hits;
    const int sr = stem.sr;
    const auto m = stem.mono();
    const long n = (long)m.size();
    if (n < (long)(0.5 * sr)) return hits;

    // 1) onsets + inicio exacto
    const auto ons = onsetsOf(m, sr);
    std::vector<long> starts;
    for (long o : ons) {
        const long s = refineStart(m, o, sr);
        if (!starts.empty() && s - starts.back() < (long)(0.020 * sr)) continue;
        starts.push_back(s);
    }

    const long edge = (long)(0.080 * sr);
    static const double nominal[3] = {300.0, 250.0, 300.0};   // ms que debe durar libre un golpe limpio
    static const double maxMs[3] = {900.0, 700.0, 800.0};
    std::vector<float> peaks;

    for (size_t h = 0; h < starts.size(); ++h) {
        const long s = starts[h];
        if (s < edge || s + (long)(0.12 * sr) >= n) continue;
        DrumHit d;
        d.timeSec = offsetSec + (double)s / sr;

        // espectro y rafagas
        const Spec sp = spectrumOf(m, s, sr);
        d.bursts = burstsOf(m, s, sr);
        for (int t = 0; t < 3; ++t) d.fit[t] = typeFit(sp, d.bursts, t);
        int bt = 0;
        for (int t = 1; t < 3; ++t) if (d.fit[t] > d.fit[bt]) bt = t;
        d.type = d.fit[bt] >= 0.30f ? bt : -1;
        d.sbody = sp.body; d.snoise = sp.noise; d.skick = sp.kick;
        const float fitBest = d.fit[bt];

        // nivel y silencio previo
        const long pkLen = (long)(0.020 * sr);
        const float rmsPk = dsp::rms(&m[(size_t)s], (size_t)std::min(pkLen, n - s));
        float pkAbs = 0.f;
        for (long i = s; i < std::min(n, s + (long)(0.030 * sr)); ++i) pkAbs = std::max(pkAbs, std::fabs(m[(size_t)i]));
        const long p0 = std::max(0L, s - (long)(0.030 * sr)), p1 = std::max(0L, s - (long)(0.004 * sr));
        const float rmsPre = (p1 > p0) ? dsp::rms(&m[(size_t)p0], (size_t)(p1 - p0)) : 0.f;
        const float preDb = dsp::linToDb(rmsPre / (rmsPk + 1e-9f));
        d.pre = sat((-10.f - preDb) / 30.f);
        peaks.push_back(pkAbs);

        // ventana libre hasta el siguiente golpe
        double freeMs;
        if (h + 1 < starts.size()) freeMs = (double)(starts[h + 1] - s) * 1000.0 / sr - 3.0;
        else freeMs = (double)(n - s) * 1000.0 / sr;
        freeMs = std::min(freeMs, 1500.0);
        d.freeMs = freeMs;
        const double need = nominal[d.type >= 0 ? d.type : bt];
        d.free = sat((float)((freeMs - 100.0) / (need - 100.0)));

        // caida: bloques de 10 ms
        const int blk = (int)(0.010 * sr);
        const int nb = (int)std::min<long>((long)(freeMs / 10.0), (n - s) / blk);
        std::vector<float> db((size_t)std::max(nb, 1), -120.f);
        float peakDb = -120.f;
        for (int b = 0; b < nb; ++b) {
            const float r = dsp::rms(&m[(size_t)(s + (long)b * blk)], (size_t)blk);
            db[(size_t)b] = dsp::linToDb(r);
            if (b < 3) peakDb = std::max(peakDb, db[(size_t)b]);
        }
        const int needBlocks = std::min(nb - 1, (int)(need / 10.0) - 1);
        float tail = 0.f;
        if (needBlocks >= 6) {
            const float rel = db[(size_t)needBlocks] - peakDb;
            tail = sat((-12.f - rel) / 28.f);
            int bumps = 0;
            for (int b = 4; b <= needBlocks; ++b)
                if (db[(size_t)b] - db[(size_t)b - 1] > 4.f && db[(size_t)b] - peakDb > -45.f) ++bumps;
            tail *= 1.f - 0.6f * std::min(1.f, 0.3f * (float)bumps);
        }
        d.tail = tail;
        d.clean = 0.30f * fitBest + 0.20f * d.pre + 0.20f * d.free + 0.20f * d.tail;   // el nivel se suma al final

        // bombo: peso y limpieza del cuerpo medidos DESPUES del clic (15 ms), donde ya solo deberia haber grave
        if (d.type == 0) {
            const Spec post = spectrumOf(m, s + (long)(0.015 * sr), sr);
            const float sub = post.band[0];                                   // 30-90 Hz
            const float hi = post.band[3] + post.band[4] + post.band[5];      // > 400 Hz: platillos, restos de otros instrumentos
            const float weight = sat((sub - 0.30f) / 0.40f);
            const float bleed = sat((hi - 0.10f) / 0.30f);
            d.heft = 0.6f * weight + 0.4f * (1.f - bleed);
        }

        // corte
        if (d.type >= 0) {
            long L = (long)(std::min(freeMs, maxMs[d.type]) * sr / 1000.0);
            for (int b = 3; b + 1 < nb; ++b)
                if (db[(size_t)b] - peakDb < -55.f && db[(size_t)b + 1] - peakDb < -55.f) {
                    L = std::min(L, (long)(b + 1) * blk);
                    break;
                }
            L = std::min(std::max(L, (long)(0.060 * sr)), n - s);
            d.shot.sr = sr;
            d.shot.l.assign(stem.l.begin() + s, stem.l.begin() + s + L);
            d.shot.r.assign(stem.r.begin() + s, stem.r.begin() + s + L);
        }
        hits.push_back(std::move(d));
    }

    // nivel relativo: los golpes fuertes tienen mejor relacion con el residuo
    if (!peaks.empty()) {
        const float p95 = std::max(1e-6f, dsp::percentile(peaks, 0.95));
        size_t k = 0;
        for (auto& d : hits) {
            const float dbRel = dsp::linToDb(peaks[k++] / p95);
            d.level = sat(1.f + dbRel / 12.f);
            if (d.type == 0)   // bombo: el peso y la ausencia de ruido de agudos cuentan 20 % (se quita un poco a cada otro termino)
                d.clean = 0.25f * d.fit[0] + 0.15f * d.pre + 0.15f * d.free + 0.15f * d.tail + 0.10f * d.level + 0.20f * d.heft;
            else
                d.clean += 0.10f * d.level;
            d.clean = sat(d.clean);
        }
    }
    return hits;
}

// ============================================================================ seleccion
std::vector<DrumHit> pickBest(const std::vector<DrumHit>& all, SoundType type, int n, int* found) {
    const int t = (int)type;
    std::vector<const DrumHit*> v;
    for (const auto& h : all)
        if (h.type == t && !h.shot.empty() && h.clean >= kMinCleanliness) v.push_back(&h);
    if (found) *found = (int)v.size();   // solo cuentan los golpes que pasan el umbral de limpieza
    // A igual limpieza gana el kick que suena COMPLETO: un golpe cortado a ~170 ms por el siguiente pierde el cuerpo grave de la cola
    // (en las pruebas, el kick que mejor sonaba era justo uno con cola larga). Solo para kicks; empuje de hasta un 15 %.
    const auto score = [t](const DrumHit* h) {
        if (t != 0) return h->clean;
        const float full = std::min(1.f, (float)h->shot.seconds() / 0.35f);
        return h->clean * (0.85f + 0.15f * full);
    };
    std::sort(v.begin(), v.end(), [&](const DrumHit* a, const DrumHit* b) { return score(a) > score(b); });
    std::vector<DrumHit> out;
    for (const auto* h : v) {
        bool ok = true;
        for (const auto& o : out)
            if (std::fabs(o.timeSec - h->timeSec) < 0.45) { ok = false; break; }
        if (!ok) continue;
        out.push_back(*h);
        if ((int)out.size() >= n) break;
    }
    return out;
}

}  // namespace gravity
