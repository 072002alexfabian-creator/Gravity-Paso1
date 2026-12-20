// Gravity engine - deteccion de golpes, agrupado, apilado y limpieza del one-shot + patron MIDI.
//
// Idea central (funciona porque en produccion electronica un golpe suele ser el MISMO sample repetido):
//   1) se detectan todos los golpes del tipo elegido en el residuo percusivo,
//   2) se agrupan por parecido espectral y se elige el grupo mas repetido,
//   3) se alinean al muestreo y se apilan con media recortada: lo que no se repite en
//      cada golpe (otros instrumentos, ruido, colas de otros sonidos) se cancela,
//   4) se recorta, filtra y se le da un final limpio.
#include <algorithm>
#include <cmath>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <numeric>

#include "dsp.h"
#include "internal.h"

namespace gravity {

namespace {

struct TypeCfg {
    double winSec, maxSec, prerollMs;
    int minSepFrames, featSamples;
    double hpHz, tailDb;
};

TypeCfg cfgFor(SoundType t) {
    switch (t) {
        case SoundType::Kick:  return {0.45, 0.90, 1.0, 6, 4096, 25.0, -58.0};
        case SoundType::Snare: return {0.35, 0.60, 0.5, 8, 4096, 140.0, -55.0};
        case SoundType::Clap:  return {0.35, 0.60, 0.5, 8, 6144, 220.0, -55.0};
        case SoundType::HiHat: return {0.18, 0.50, 0.3, 3, 2048, 1800.0, -50.0};
        default:               return {1.00, 1.20, 1.0, 6, 4096, 25.0, -58.0};
    }
}

struct Hit {
    int frame = 0;
    float strength = 0.f;
    long start = 0;    // muestra donde empieza el golpe (ya alineado)
    long avail = 0;    // muestras disponibles hasta el siguiente golpe
    std::vector<float> feat;
    int cluster = -1;
    float corr = 0.f;
    float purity = 1.f;  // 1 = golpe aislado, 0 = coincide con otro instrumento fuerte
    float typeness = 0.f;  // cuanto se parece su espectro al tipo pedido (0..1)
    double gain = 1.0;
    int pitch = -1;    // solo bajo
    long noteLen = 0;  // solo bajo
};

// ---------------------------------------------------------------- detection
std::vector<float> fluxOf(const std::vector<float>& E) {
    const size_t n = E.size();
    std::vector<float> f(n, 0.f), L(n);
    const float p95 = dsp::percentile(E, 0.95) + 1e-20f;
    for (size_t k = 0; k < n; ++k) L[k] = std::log1p(30.f * E[k] / p95);
    for (size_t k = 1; k < n; ++k) f[k] = std::max(0.f, L[k] - L[k - 1]);
    return f;
}

std::vector<float> detectionFn(const BandEnv& e, SoundType t);
std::vector<float> detectionFn(const BandEnv& e, SoundType t) {
    const auto fk = fluxOf(e.kick), fsl = fluxOf(e.snareLow), fsh = fluxOf(e.snareHigh), fc = fluxOf(e.clap),
               fh = fluxOf(e.hat);
    std::vector<float> d(fk.size(), 0.f);
    for (size_t k = 0; k < d.size(); ++k) {
        switch (t) {
            case SoundType::Kick:  d[k] = fk[k]; break;
            case SoundType::Snare: d[k] = std::sqrt(fsl[k] * fsh[k]); break;
            case SoundType::Clap:  d[k] = std::max(0.f, fc[k] - 0.6f * fsl[k] - 0.4f * fk[k]); break;
            case SoundType::HiHat: d[k] = std::max(0.f, fh[k] - 0.5f * fsl[k] - 0.8f * fk[k]); break;
            default: break;
        }
    }
    return d;
}

std::vector<int> pickPeaks(const std::vector<float>& d, int minSep) {
    std::vector<int> cand;
    const int n = (int)d.size();
    const float p99 = dsp::percentile(d, 0.99);
    if (p99 < 1e-4f) return {};
    const float thr = 0.30f * p99;
    for (int k = 2; k < n - 2; ++k) {
        if (d[k] < thr) continue;
        bool pk = true;
        for (int j = -2; j <= 2; ++j)
            if (d[k + j] > d[k]) { pk = false; break; }
        if (pk) cand.push_back(k);
    }
    std::sort(cand.begin(), cand.end(), [&](int a, int b) { return d[a] > d[b]; });
    std::vector<int> acc;
    for (int c : cand) {
        bool ok = true;
        for (int a : acc)
            if (std::abs(a - c) < minSep) { ok = false; break; }
        if (ok) acc.push_back(c);
    }
    std::sort(acc.begin(), acc.end());
    return acc;
}

// Senal de banda limitada de apoyo para ubicar el ataque y alinear.
std::vector<float> bandSignal(const AudioBuf& src, SoundType t) {
    std::vector<float> s = src.mono();
    const double fs = src.sr;
    switch (t) {
        case SoundType::Kick: dsp::filterZeroPhase(s, dsp::Biquad::design(dsp::Biquad::LowPass, fs, 220, 0, 0.707)); break;
        case SoundType::Snare: dsp::filterZeroPhase(s, dsp::Biquad::design(dsp::Biquad::HighPass, fs, 160, 0, 0.707)); break;
        case SoundType::Clap: dsp::filterZeroPhase(s, dsp::Biquad::design(dsp::Biquad::HighPass, fs, 700, 0, 0.707)); break;
        case SoundType::HiHat: dsp::filterZeroPhase(s, dsp::Biquad::design(dsp::Biquad::HighPass, fs, 6500, 0, 0.707)); break;
        default: break;
    }
    return s;
}

long refineOnset(const std::vector<double>& cs, long t, long n) {
    auto envAt = [&](long i) {
        i = std::min(n - 1, std::max(0L, i));
        const long lo = std::max(0L, i - 22), hi = std::min(n, i + 22);
        return (cs[(size_t)hi] - cs[(size_t)lo]) / std::max(1L, hi - lo);
    };
    const long a = std::max(0L, t - 1536), b = std::min(n - 1, t + 768);
    const long D = 64;
    double best = -1e30;
    long bi = t;
    for (long i = a; i <= b; i += 4) {                      // punto de subida mas empinada
        const double diff = envAt(i + D) - envAt(i - D);
        if (diff > best) { best = diff; bi = i; }
    }
    // comienzo del ataque: primer cruce del 10 % de la subida, medido sobre el suelo local
    const long w0 = std::max(0L, bi - 400);
    double base = 1e30, peak = 0;
    for (long i = w0; i <= bi; i += 4) base = std::min(base, envAt(i));
    for (long i = bi; i <= std::min(n - 1, bi + 800); i += 4) peak = std::max(peak, envAt(i));
    if (peak <= base) return bi;
    const double thr = base + 0.10 * (peak - base);
    for (long i = w0; i <= bi; ++i)
        if (envAt(i) > thr) return i;
    return bi;
}

double normCorr(const float* a, const float* b, long n) {
    double ab = 0, aa = 0, bb = 0;
    for (long i = 0; i < n; ++i) { ab += (double)a[i] * b[i]; aa += (double)a[i] * a[i]; bb += (double)b[i] * b[i]; }
    return ab / (std::sqrt(aa * bb) + 1e-12);
}

// desplazamiento (en muestras) de h respecto a ref que maximiza la correlacion
long bestLag(const std::vector<float>& sig, long refStart, long hStart, long len, long maxLag) {
    const long n = (long)sig.size();
    double best = -2;
    long bl = 0;
    for (long lag = -maxLag; lag <= maxLag; ++lag) {
        const long s = hStart + lag;
        if (s < 0 || s + len > n || refStart + len > n) continue;
        const double c = normCorr(&sig[(size_t)refStart], &sig[(size_t)s], len);
        if (c > best) { best = c; bl = lag; }
    }
    return bl;
}

std::vector<float> featureOf(const std::vector<float>& mono, long start, int len, int sr, float* frac) {
    const int Nf = 512, hop = 256, NB = Nf / 2 + 1, nBands = 16;
    static dsp::FFT fft(Nf);
    static const auto win = dsp::hannWindow(Nf);
    std::vector<float> feat(nBands * 3, 0.f);
    if (start < 0 || start + len > (long)mono.size()) return feat;
    std::vector<int> edge(nBands + 1);
    for (int b = 0; b <= nBands; ++b) {
        const double f = 40.0 * std::pow(std::min(16000.0, sr * 0.47) / 40.0, (double)b / nBands);
        edge[b] = std::min(NB - 1, std::max(1, (int)std::lround(f * Nf / sr)));
        if (b > 0 && edge[b] <= edge[b - 1]) edge[b] = std::min(NB - 1, edge[b - 1] + 1);
    }
    std::vector<dsp::cpx> buf(Nf);
    const int nFr = std::max(1, (len - Nf) / hop + 1);
    for (int f = 0; f < nFr; ++f) {
        const long p0 = start + (long)f * hop;
        for (int i = 0; i < Nf; ++i) buf[i] = dsp::cpx(p0 + i < (long)mono.size() ? mono[(size_t)(p0 + i)] * win[i] : 0.f, 0.f);
        fft.forward(buf.data());
        const int seg = std::min(2, f * 3 / nFr);
        for (int b = 0; b < nBands; ++b) {
            double e = 0;
            for (int k = edge[b]; k < std::max(edge[b + 1], edge[b] + 1); ++k) e += std::norm(buf[k]);
            feat[seg * nBands + b] += (float)e;
        }
    }
    if (frac) {  // fracciones de energia (primeros 2/3 del golpe) por zona de frecuencia
        double tot = 1e-30, z[5] = {0, 0, 0, 0, 0};
        for (int b = 0; b < nBands; ++b) {
            const double fc = 40.0 * std::pow(std::min(16000.0, sr * 0.47) / 40.0, (b + 0.5) / nBands);
            const double e = feat[b] + feat[nBands + b];
            tot += e;
            if (fc < 250) z[0] += e;
            if (fc > 150 && fc < 500) z[1] += e;
            if (fc > 500 && fc < 4000) z[2] += e;
            if (fc > 2000 && fc < 8000) z[3] += e;
            if (fc > 6000) z[4] += e;
        }
        for (int i = 0; i < 5; ++i) frac[i] = (float)(z[i] / tot);
    }
    double mean = 0;
    for (auto& v : feat) { v = std::log(1e-9f + v); mean += v; }
    mean /= feat.size();
    for (auto& v : feat) v -= (float)mean;
    return feat;
}

float cosine(const std::vector<float>& a, const std::vector<float>& b) {
    double ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < a.size(); ++i) { ab += (double)a[i] * b[i]; aa += (double)a[i] * a[i]; bb += (double)b[i] * b[i]; }
    return (float)(ab / (std::sqrt(aa * bb) + 1e-12));
}

float trimmedMean(std::vector<float>& v) {
    const size_t m = v.size();
    if (m == 1) return v[0];
    std::sort(v.begin(), v.end());
    size_t lo = m / 4, hi = m - m / 4;
    if (hi <= lo) { lo = m / 2; hi = lo + 1; }
    double s = 0;
    for (size_t i = lo; i < hi; ++i) s += v[i];
    return (float)(s / (hi - lo));
}

struct Member { long start; double gain; long avail; };

// Prediccion lineal (Burg) del pasado del golpe: lo que ya sonaba ANTES del golpe y sigue sonando durante el
// (pads, melodias sostenidas, bajos largos, voces) se extrapola y se resta; lo que nace con el golpe queda.
static bool burgLpc(const std::vector<float>& x, int P, std::vector<double>& a) {
    const int N = (int)x.size();
    if (N < 4 * P) return false;
    std::vector<double> f(x.begin(), x.end()), b(x.begin(), x.end());
    a.assign((size_t)P + 1, 0.0);
    a[0] = 1.0;
    std::vector<double> tmp((size_t)P + 1);
    for (int m = 1; m <= P; ++m) {
        double num = 0, den = 0;
        for (int n = m; n < N; ++n) {
            num += f[(size_t)n] * b[(size_t)n - 1];
            den += f[(size_t)n] * f[(size_t)n] + b[(size_t)n - 1] * b[(size_t)n - 1];
        }
        const double k = (den > 1e-20) ? -2.0 * num / den : 0.0;
        for (int i = 0; i <= m; ++i) tmp[(size_t)i] = a[(size_t)i] + k * a[(size_t)(m - i)];
        for (int i = 0; i <= m; ++i) a[(size_t)i] = tmp[(size_t)i];
        for (int n = N - 1; n >= m; --n) {
            const double fn = f[(size_t)n], bn = b[(size_t)n - 1];
            f[(size_t)n] = fn + k * bn;
            b[(size_t)n] = bn + k * fn;
        }
    }
    return true;
}

static std::vector<float> lpcSubtract(const std::vector<float>& ch, const std::vector<float>& hs, long start, long L, int sr) {
    std::vector<float> out((size_t)L, 0.f);
    const long n = (long)ch.size();
    for (long i = 0; i < L; ++i) { const long p = start + i; out[(size_t)i] = (p >= 0 && p < n) ? ch[(size_t)p] : 0.f; }
    const long gap = (long)(0.0015 * sr), H = std::min<long>(6144, start - gap);
    if (H < 1536) return out;
    const int P = 80;  // orden alto: cubre varias notas a la vez
    std::vector<float> hist(hs.begin() + (start - gap - H), hs.begin() + (start - gap));
    std::vector<double> a;
    if (!burgLpc(hist, P, a)) return out;
    for (int k = 1; k <= P; ++k) a[(size_t)k] *= std::pow(0.99997, k);  // ensancha polos: evita que la prediccion explote
    float hp = 0.f;
    for (float v : hist) hp = std::max(hp, std::fabs(v));
    const long M = gap + L;
    std::vector<double> y((size_t)(H + M));
    for (long i = 0; i < H; ++i) y[(size_t)i] = hist[(size_t)i];
    for (long i = H; i < H + M; ++i) {
        double s = 0;
        for (int k = 1; k <= P; ++k) s -= a[(size_t)k] * y[(size_t)(i - k)];
        y[(size_t)i] = std::max<double>(-1.2 * hp, std::min<double>(1.2 * hp, s));
    }
    const long fadeStart = (long)(0.30 * sr), fadeEnd = (long)(0.60 * sr);  // la prediccion pierde fiabilidad con el tiempo
    for (long i = 0; i < L; ++i) {
        const float w = i < fadeStart ? 1.f : (i > fadeEnd ? 0.f : 1.f - (float)(i - fadeStart) / (float)(fadeEnd - fadeStart));
        out[(size_t)i] -= w * (float)y[(size_t)(H + gap + i)];
    }
    return out;
}

// Sustraccion por "bucle donante": en la musica hecha en un DAW el fondo (acordes, melodia, bajo, cajas de otro
// instrumento) se repite igual cada compas. Se busca otro compas en el que NO suene este golpe, se alinea al
// muestreo con la ventana previa al golpe y se resta: queda practicamente solo el golpe.
static bool donorSubtract(const AudioBuf& src, long start, long L, double barLen, std::vector<float>& outL, std::vector<float>& outR) {
    const int sr = src.sr;
    const long N = (long)src.size();
    const long W = (long)(0.08 * sr);                 // ventana previa (solo fondo)
    if (barLen < 0.5 * sr || start - W < 0 || start + L > N) return false;
    std::vector<float> ref((size_t)(W + L));
    for (long i = 0; i < W + L; ++i) ref[(size_t)i] = 0.5f * (src.l[(size_t)(start - W + i)] + src.r[(size_t)(start - W + i)]);
    double refPre = 0;
    for (long i = 0; i < W; ++i) refPre += (double)ref[(size_t)i] * ref[(size_t)i];
    double refHit = 0;
    const long H30 = (long)(0.03 * sr);
    for (long i = W; i < W + H30 && i < W + L; ++i) refHit += (double)ref[(size_t)i] * ref[(size_t)i];
    struct Cand { double score; long pos; double g; };
    std::vector<Cand> cands;
    const long maxLag = std::max<long>(16, (long)(0.0006 * sr));   // 0.6 ms de tolerancia por error de tempo
    for (int k = -8; k <= 8; ++k) {
        if (k == 0) continue;
        const double nominal = (double)start + k * barLen;
        double bestC = -2, bestG = 0;
        long bestPos = -1;
        const long lagSpan = maxLag * std::max(1, std::abs(k)) ;
        for (long lag = -std::min<long>(lagSpan, (long)(0.004 * sr)); lag <= std::min<long>(lagSpan, (long)(0.004 * sr)); ++lag) {
            const long ds = (long)std::llround(nominal) + lag;
            if (ds - W < 0 || ds + L > N) continue;
            double ab = 0, bb = 0;
            for (long i = 0; i < W; i += 2) {
                const float d = 0.5f * (src.l[(size_t)(ds - W + i)] + src.r[(size_t)(ds - W + i)]);
                ab += (double)ref[(size_t)i] * d; bb += (double)d * d;
            }
            const double c = ab / (std::sqrt(refPre * bb * 0.5) + 1e-12);
            if (c > bestC) { bestC = c; bestPos = ds; bestG = ab / (bb + 1e-12); }
        }
        if (bestPos < 0 || bestC < 0.85) continue;
        // el donante no puede contener este mismo golpe: poca energia nueva en los primeros 30 ms
        double dh = 0;
        for (long i = 0; i < H30 && i < L; ++i) {
            const float d = 0.5f * (src.l[(size_t)(bestPos + i)] + src.r[(size_t)(bestPos + i)]);
            dh += (double)d * d * bestG * bestG;
        }
        if (dh > 0.25 * refHit) continue;
        cands.push_back({bestC, bestPos, bestG});
    }
    if (cands.empty()) return false;
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
    const size_t use = std::min<size_t>(cands.size(), 3);   // promediar donantes reduce su propio ruido (mp3)
    outL.assign((size_t)L, 0.f); outR.assign((size_t)L, 0.f);
    for (long i = 0; i < L; ++i) {
        double dl = 0, dr = 0;
        for (size_t c = 0; c < use; ++c) { dl += cands[c].g * src.l[(size_t)(cands[c].pos + i)]; dr += cands[c].g * src.r[(size_t)(cands[c].pos + i)]; }
        outL[(size_t)i] = src.l[(size_t)(start + i)] - (float)(dl / use);
        outR[(size_t)i] = src.r[(size_t)(start + i)] - (float)(dr / use);
    }
    return true;
}

AudioBuf stackMembers(const AudioBuf& src, const std::vector<Member>& mem, long L, const AudioBuf* histSrc = nullptr, double barLen = 0) {
    const bool lpc = histSrc != nullptr;
    AudioBuf out;
    out.sr = src.sr;
    out.resize((size_t)L);
    std::vector<std::vector<float>> cl, cr;
    if (lpc) {
        for (const auto& m : mem) {
            const long La = std::min(L, std::max(0L, m.avail));
            std::vector<float> dl, dr;
            if (barLen > 0 && donorSubtract(src, m.start, La, barLen, dl, dr)) { cl.push_back(std::move(dl)); cr.push_back(std::move(dr)); continue; }
            cl.push_back(lpcSubtract(src.l, histSrc->l, m.start, La, src.sr));
            cr.push_back(lpcSubtract(src.r, histSrc->r, m.start, La, src.sr));
        }
    }
#ifdef GRAVITY_DEBUG
    if (lpc && !mem.empty()) {
        double e0 = 0, e1 = 0;
        const long k0 = (long)(0.2 * src.sr), k1 = std::min<long>(L, (long)(0.4 * src.sr));
        for (long i = k0; i < k1 && i < (long)cl[0].size(); ++i) { const long p = mem[0].start + i; e0 += (double)src.l[(size_t)p] * src.l[(size_t)p]; e1 += (double)cl[0][(size_t)i] * cl[0][(size_t)i]; }
        std::fprintf(stderr, "  [lpc] tail energy before %.4g after %.4g (start=%ld)\n", e0, e1, mem[0].start);
    }
#endif
    std::vector<float> vl, vr;
    for (long i = 0; i < L; ++i) {
        vl.clear(); vr.clear();
        for (size_t mi = 0; mi < mem.size(); ++mi) {
            const auto& m = mem[mi];
            if (i >= m.avail) continue;
            const float g = (float)(1.0 / m.gain);
            if (lpc) {
                if (i >= (long)cl[mi].size()) continue;
                vl.push_back(cl[mi][(size_t)i] * g);
                vr.push_back(cr[mi][(size_t)i] * g);
            } else {
                const long p = m.start + i;
                if (p < 0 || p >= (long)src.size()) continue;
                vl.push_back(src.l[(size_t)p] * g);
                vr.push_back(src.r[(size_t)p] * g);
            }
        }
        if (vl.empty()) continue;
        out.l[(size_t)i] = trimmedMean(vl);
        out.r[(size_t)i] = trimmedMean(vr);
    }
    return out;
}
void finalizeShot(AudioBuf& s, const TypeCfg& cfg, bool trimTail) {
    const long n = (long)s.size();
    if (n < 64) return;
    const int sr = s.sr;
    // envolvente RMS (2 ms)
    const int W = std::max(8, (int)(0.002 * sr));
    std::vector<float> m = s.mono(), env((size_t)n, 0.f);
    {
        std::vector<double> cs((size_t)n + 1, 0.0);
        for (long i = 0; i < n; ++i) cs[(size_t)i + 1] = cs[(size_t)i] + (double)m[(size_t)i] * m[(size_t)i];
        for (long i = 0; i < n; ++i) {
            const long a = std::max(0L, i - W / 2), b = std::min(n, i + W / 2);
            env[(size_t)i] = (float)std::sqrt((cs[(size_t)b] - cs[(size_t)a]) / std::max(1L, b - a));
        }
    }
    const float pk = *std::max_element(env.begin(), env.end());
    if (pk < 1e-7f) return;
    long a = 0;
    while (a < n && env[(size_t)a] < 0.04f * pk) ++a;
    a = std::max(0L, a - (long)(0.0004 * sr));
    long b = n;
    if (trimTail) {
        const float thr = pk * dsp::dbToLin((float)cfg.tailDb);
        b = n - 1;
        while (b > a && env[(size_t)b] < thr) --b;
        b = std::min(n, b + (long)(0.005 * sr));
    }
    b = std::min(b, a + (long)(cfg.maxSec * sr));
    AudioBuf o;
    o.sr = sr;
    o.l.assign(s.l.begin() + a, s.l.begin() + b);
    o.r.assign(s.r.begin() + a, s.r.begin() + b);
    // filtro de paso alto de fase cero (limpia graves/continua ajenos)
    const dsp::Biquad hp = dsp::Biquad::design(dsp::Biquad::HighPass, sr, cfg.hpHz, 0, 0.707);
    dsp::filterZeroPhase(o.l, hp);
    dsp::filterZeroPhase(o.r, hp);
    // cierre suave
    const long len = (long)o.size();
    const long fo = std::min(len / 3, std::max((long)(0.02 * sr), len / 8));
    for (long i = 0; i < fo; ++i) {
        const float g = (float)(0.5 + 0.5 * std::cos(dsp::kPi * (double)i / fo));
        const size_t idx = (size_t)(len - fo + i);
        o.l[idx] *= g; o.r[idx] *= g;
    }
    float p2 = 1e-9f;
    for (long i = 0; i < len; ++i) p2 = std::max(p2, std::max(std::fabs(o.l[(size_t)i]), std::fabs(o.r[(size_t)i])));
    const float gn = 0.9f / p2;
    for (long i = 0; i < len; ++i) { o.l[(size_t)i] *= gn; o.r[(size_t)i] *= gn; }
    s = std::move(o);
}

// --------------------------------------------------------------------- patron
struct PatHit { double t; float strength; int pitch; double dur; };

void buildPattern(const std::vector<PatHit>& hitsIn, const SongInfo& info, bool isBass, int rootMidi, CloneResult& R) {
    R.pattern.clear();
    R.bars = 1;
    if (hitsIn.empty() || info.bpm <= 0) return;
    const double stepDur = 60.0 / info.bpm / 4.0;
    std::vector<PatHit> hits = hitsIn;
    // la rejilla gruesa viene del tempo; se corrige con la mediana del desfase real
    std::vector<double> res;
    for (const auto& h : hits) {
        const double s = (h.t - info.gridOffset) / stepDur;
        res.push_back(s - std::round(s));
    }
    std::nth_element(res.begin(), res.begin() + res.size() / 2, res.end());
    double shift = res[res.size() / 2];
    if (std::fabs(shift) > 0.4) shift = 0;
    struct Q { long bar; int pos; float strength; int pitch; double dur; };
    std::vector<Q> q;
    long minBar = 1L << 40, maxBar = -(1L << 40);
    for (const auto& h : hits) {
        const long step = std::lround((h.t - info.gridOffset) / stepDur - shift);
        const long rel = step - 4L * info.barPhase;
        const long bar = dsp::fdiv(rel, 16);
        const int pos = (int)(rel - bar * 16);
        q.push_back({bar, pos, h.strength, h.pitch, h.dur});
        minBar = std::min(minBar, bar);
        maxBar = std::max(maxBar, bar);
    }
    const long nBars = maxBar - minBar + 1;
    for (auto& e : q) e.bar -= minBar;

    float maxS = 1e-9f;
    for (auto& e : q) maxS = std::max(maxS, e.strength);

    double bestScore = -1;
    int bestL = 1;
    std::map<int, std::vector<int>> consByL;
    for (int L : {1, 2, 4}) {
        const long C = nBars / L;
        if (C < 1) continue;
        const int P = 16 * L;
        std::vector<std::vector<char>> pres((size_t)C, std::vector<char>((size_t)P, 0));
        long total = 0;
        for (auto& e : q) {
            const long chunk = e.bar / L;
            if (chunk >= C) continue;
            const int p = (int)(e.bar % L) * 16 + e.pos;
            if (!pres[(size_t)chunk][(size_t)p]) { pres[(size_t)chunk][(size_t)p] = 1; ++total; }
        }
        std::vector<int> cons;
        double explained = 0, prec = 0;
        for (int p = 0; p < P; ++p) {
            int c = 0;
            for (long k = 0; k < C; ++k) c += pres[(size_t)k][(size_t)p];
            const double occ = (double)c / C;
            if (occ >= 0.5) { cons.push_back(p); explained += c; prec += occ; }
        }
        if (cons.empty() || total == 0) continue;
        explained /= total;
        prec /= cons.size();
        const double score = explained * prec - 0.08 * L;
        consByL[L] = cons;
        if (score > bestScore) { bestScore = score; bestL = L; }
    }
    if (!consByL.count(bestL)) return;
    R.bars = bestL;
    for (int p : consByL[bestL]) {
        float vs = 0; int cnt = 0; double dur = 0;
        std::map<int, int> pitchVotes;
        for (auto& e : q) {
            if ((int)(e.bar % bestL) * 16 + e.pos != p) continue;
            vs += e.strength; ++cnt; dur += e.dur;
            pitchVotes[e.pitch]++;
        }
        if (!cnt) continue;
        Note n;
        n.step = p;
        n.vel = 70 + (int)std::lround(57.0 * std::min(1.0f, (vs / cnt) / maxS));
        if (isBass) {
            int bp = -1, bc = 0;
            for (auto& kv : pitchVotes) if (kv.second > bc) { bc = kv.second; bp = kv.first; }
            n.pitch = std::min(127, std::max(0, 60 + (bp - rootMidi)));
            n.len = std::min(8, std::max(1, (int)std::lround(dur / cnt / stepDur)));
        } else {
            n.pitch = 60;
            n.len = 1;
        }
        R.pattern.push_back(n);
    }
    std::sort(R.pattern.begin(), R.pattern.end(), [](const Note& a, const Note& b) { return a.step < b.step; });
}

// ----------------------------------------------------------------------- bajo
struct BassNote { long start; long end; int pitch; float rms; };

std::vector<BassNote> trackBass(const AudioBuf& harm, double& decimatedSr) {
    std::vector<float> m = harm.mono();
    const double fs = harm.sr;
    dsp::filterZeroPhase(m, dsp::Biquad::design(dsp::Biquad::LowPass, fs, 300, 0, 0.707));
    dsp::filterZeroPhase(m, dsp::Biquad::design(dsp::Biquad::LowPass, fs, 300, 0, 0.707));
    const int D = 8;
    std::vector<float> x;
    for (size_t i = 0; i < m.size(); i += D) x.push_back(m[i]);
    const double sd = fs / D;
    decimatedSr = sd;
    const int W = 512, hop = 128;
    const int tMin = std::max(2, (int)(sd / 260.0)), tMax = std::min(W - 1, (int)(sd / 30.0));
    std::vector<BassNote> notes;
    if ((long)x.size() < W + tMax + hop) return notes;
    const long nFr = ((long)x.size() - W - tMax) / hop;
    std::vector<int> pit((size_t)nFr, -1);
    std::vector<float> fr((size_t)nFr, 0.f);
    float maxR = 1e-9f;
    for (long i = 0; i < nFr; ++i) {
        fr[(size_t)i] = dsp::rms(&x[(size_t)(i * hop)], W);
        maxR = std::max(maxR, fr[(size_t)i]);
    }
    std::vector<float> d((size_t)tMax + 2), cm((size_t)tMax + 2);
    for (long i = 0; i < nFr; ++i) {
        if (fr[(size_t)i] < 0.05f * maxR) continue;
        const float* f = &x[(size_t)(i * hop)];
        for (int tau = 1; tau <= tMax; ++tau) {
            double s = 0;
            for (int j = 0; j < W; ++j) { const float df = f[j] - f[j + tau]; s += (double)df * df; }
            d[(size_t)tau] = (float)s;
        }
        double run = 0;
        for (int tau = 1; tau <= tMax; ++tau) { run += d[(size_t)tau]; cm[(size_t)tau] = (float)(d[(size_t)tau] * tau / std::max(run, 1e-12)); }
        int best = -1;
        for (int tau = tMin; tau < tMax; ++tau)
            if (cm[(size_t)tau] < 0.15f && cm[(size_t)tau] <= cm[(size_t)tau - 1] && cm[(size_t)tau] <= cm[(size_t)tau + 1]) { best = tau; break; }
        if (best < 0) {
            float mn = 1e9f;
            for (int tau = tMin; tau < tMax; ++tau) if (cm[(size_t)tau] < mn) { mn = cm[(size_t)tau]; best = tau; }
            if (mn > 0.3f) best = -1;
        }
        if (best < 2) continue;
        const float a = cm[(size_t)best - 1], b = cm[(size_t)best], c = cm[(size_t)best + 1];
        const float den = a - 2 * b + c;
        const double tau = best + (std::fabs(den) > 1e-9f ? 0.5 * (a - c) / den : 0.0);
        const double f0 = sd / tau;
        pit[(size_t)i] = (int)std::lround(69.0 + 12.0 * std::log2(f0 / 440.0));
    }
    // filtro de mediana (3) y segmentacion
    std::vector<int> sm = pit;
    for (long i = 1; i + 1 < nFr; ++i) {
        int v[3] = {pit[(size_t)i - 1], pit[(size_t)i], pit[(size_t)i + 1]};
        std::sort(v, v + 3);
        sm[(size_t)i] = v[1];
    }
    long i = 0;
    while (i < nFr) {
        if (sm[(size_t)i] < 0) { ++i; continue; }
        long j = i;
        while (j + 1 < nFr && sm[(size_t)j + 1] == sm[(size_t)i]) ++j;
        if (j - i + 1 >= 3) {
            const double c0 = ((double)i * hop + W / 2.0) * D;  // muestras a fs
            BassNote n;
            n.start = (long)c0;
            n.end = (long)(((double)j * hop + W) * D);
            n.pitch = sm[(size_t)i];
            n.rms = fr[(size_t)i];
            notes.push_back(n);
        }
        i = j + 1;
    }
    return notes;
}

long refineBassOnset(const std::vector<float>& lp, long approx) {
    const long n = (long)lp.size();
    const long a = std::max(0L, approx - 4800), b = std::min(n - 1, approx + 1200);
    const int D = 130;  // ~3 ms
    std::vector<double> cs((size_t)n + 1, 0.0);
    for (long k = 0; k < n; ++k) cs[(size_t)k + 1] = cs[(size_t)k] + std::fabs(lp[(size_t)k]);
    double best = -1;
    long bi = approx;
    for (long k = a; k <= b; k += 8) {
        const long l0 = std::max(0L, k - D), r1 = std::min(n, k + D);
        const double before = (cs[(size_t)k] - cs[(size_t)l0]) / std::max(1L, k - l0);
        const double after = (cs[(size_t)r1] - cs[(size_t)k]) / std::max(1L, r1 - k);
        const double diff = after - before;
        if (diff > best) { best = diff; bi = k; }
    }
    // retroceder por la subida hasta el valle: el comienzo del ataque, no su punto mas empinado
    auto envAt = [&](long i) {
        const long lo = std::max(0L, i - 22), hi = std::min(n, i + 22);
        return (cs[(size_t)hi] - cs[(size_t)lo]) / std::max(1L, hi - lo);
    };
    long pos = bi;
    for (int it = 0; it < 80 && pos - 8 > 0; ++it) {
        if (envAt(pos - 8) <= envAt(pos)) pos -= 8; else break;
    }
    return pos;
}

}  // namespace

// Fase de compas a partir de los pulsos: el pulso 1 es el que precede a un tiempo con caja/aplauso
// (tiempos 2 y 4) y lleva mas energia grave. Entre los pulsos 1 y 3 la ambiguedad es real; se
// decide por graves y se documenta como limitacion.
int estimateBarPhase(const SeparatedSong& sep, const SongInfo& info) {
    if (info.bpm <= 0 || sep.nFrames < 64) return info.barPhase;
    const auto fk = fluxOf(sep.env.kick), fsl = fluxOf(sep.env.snareLow), fsh = fluxOf(sep.env.snareHigh), fc = fluxOf(sep.env.clap);
    const double period = 60.0 / info.bpm, frameSec = (double)sep.hop / sep.sr;
    double S[4] = {0, 0, 0, 0}, K[4] = {0, 0, 0, 0};
    int cnt[4] = {0, 0, 0, 0};
    long j = 0;
    for (double t = info.gridOffset; t < (double)sep.nFrames * frameSec - 0.1; t += period, ++j) {
        const long f = std::lround(t / frameSec);
        float s = 0, k = 0;
        for (int d = -1; d <= 1; ++d) {
            const long ff = f + d;
            if (ff < 0 || ff >= (long)fk.size()) continue;
            s = std::max(s, std::sqrt(fsl[(size_t)ff] * fsh[(size_t)ff]) + fc[(size_t)ff]);
            k = std::max(k, fk[(size_t)ff]);
        }
        S[j % 4] += s; K[j % 4] += k; ++cnt[j % 4];
    }
    for (int c = 0; c < 4; ++c) if (cnt[c]) { S[c] /= cnt[c]; K[c] /= cnt[c]; }
    const double pairA = S[0] + S[2], pairB = S[1] + S[3];
    int cand[2];
    if (pairB > pairA * 1.1) { cand[0] = 0; cand[1] = 2; }       // tiempos 2 y 4 en las clases 1 y 3
    else if (pairA > pairB * 1.1) { cand[0] = 1; cand[1] = 3; }  // tiempos 2 y 4 en las clases 0 y 2
    else {
        int best = 0;
        for (int c = 1; c < 4; ++c) if (K[c] > K[best] * 1.05) best = c;
        return best;
    }
    return K[cand[1]] > K[cand[0]] * 1.05 ? cand[1] : cand[0];
}

// ============================================================ API

namespace {

// Construye un candidato de bajo para una nota (tono) concreta.
CloneResult bassCandidate(const Song& song, const std::vector<BassNote>& notes, const std::vector<float>& lp, int rootPitch,
                          const TypeCfg& cfg, size_t kMax) {
    CloneResult R;
    const int sr = song.mix.sr;
    R.hitsFound = (int)notes.size();
    std::vector<Hit> mem;
    for (size_t i = 0; i < notes.size(); ++i) {
        if (notes[i].pitch != rootPitch) continue;
        Hit h;
        h.start = notes[i].start;
        const long next = (i + 1 < notes.size()) ? notes[i + 1].start - (long)(0.004 * sr) : (long)song.mix.size();
        h.avail = std::min<long>(next, notes[i].end + (long)(0.04 * sr)) - h.start;
        h.strength = notes[i].rms;
        h.pitch = rootPitch;
        if (h.avail > (long)(0.08 * sr) && h.start >= 0 && h.start + 2048 < (long)song.mix.size()) mem.push_back(h);
    }
    if (mem.empty()) { R.message = "Las notas del bajo son demasiado cortas para clonar."; return R; }
    std::sort(mem.begin(), mem.end(), [](const Hit& a, const Hit& b) { return a.strength > b.strength; });
    if (mem.size() > kMax) mem.resize(kMax);
    const long G = 2048;
    for (size_t i = 1; i < mem.size(); ++i) mem[i].start += bestLag(lp, mem[0].start, mem[i].start, G, 240);
    std::vector<float> av;
    for (auto& h : mem) av.push_back((float)h.avail);
    long L = (long)dsp::percentile(av, 0.6);
    L = std::min<long>((long)(cfg.maxSec * sr), std::max<long>((long)(0.18 * sr), L));
    std::vector<Hit> keep;
    for (auto& h : mem) if (h.avail >= (long)(0.6 * L) || mem.size() < 3) keep.push_back(h);
    if (keep.empty()) keep = mem;
    std::vector<Member> members;
    double sumCorr = 0;
    for (auto& h : keep) {
        const long g = std::min<long>(G, (long)lp.size() - std::max(h.start, keep[0].start));
        if (g < 64) continue;
        const float* ref = &lp[(size_t)keep[0].start];
        const float* x = &lp[(size_t)h.start];
        const double c = normCorr(ref, x, g);
        double xr = 0, rr = 0;
        for (long k = 0; k < g; ++k) { xr += (double)x[k] * ref[k]; rr += (double)ref[k] * ref[k]; }
        if (keep.size() > 2 && c < 0.5) continue;
        members.push_back({h.start, std::min(5.0, std::max(0.2, xr / (rr + 1e-12))), std::min(h.avail, L)});
        sumCorr += c;
    }
    if (members.empty()) { R.message = "No se pudo alinear el bajo."; return R; }
    R.shot = stackMembers(song.sep.harm, members, L);
    finalizeShot(R.shot, cfg, false);
    R.rootMidi = rootPitch;
    R.hitsUsed = (int)members.size();
    R.confidence = (float)std::min(1.0, std::max(0.0, sumCorr / members.size())) * (0.5f + 0.5f * std::min(1.0f, members.size() / 4.0f));
    std::vector<PatHit> ph;
    float maxRms = 1e-9f;
    for (auto& n : notes) maxRms = std::max(maxRms, n.rms);
    for (auto& n : notes)   // solo notas reales: con fuerza y duracion suficientes (descarta restos y armonicos sueltos)
        if (n.rms >= 0.25f * maxRms && (double)(n.end - n.start) / sr >= 0.06) ph.push_back({(double)n.start / sr, n.rms, n.pitch, (double)(n.end - n.start) / sr});
    buildPattern(ph, song.info, true, rootPitch, R);
    R.ok = !R.shot.empty();
    return R;
}

}  // namespace

// ============================================================ API

// ---- Perfil espectral de un golpe (primeros 120 ms): sirve para comprobar que el sonido es del tipo pedido y para el
// informe de diagnostico. Bandas: 30-60, 60-120, 120-250, 250-500, 500-1k, 1k-2k, 2k-4k, 4k-12k (dB relativos al maximo).
void shotProfile(const AudioBuf& shot, std::vector<float>& bandsDb, std::vector<float>& envDb) {
    bandsDb.assign(8, -99.f);
    envDb.assign(12, -99.f);
    const int sr = shot.sr;
    const long n = (long)shot.size();
    if (n < 64 || sr <= 0) return;
    const std::vector<float> m = shot.mono();
    const long N = std::min<long>(n, (long)(0.12 * sr));
    int NF = 1;
    while (NF < N) NF <<= 1;
    NF = std::max(NF, 4096);
    dsp::FFT fft(NF);
    std::vector<dsp::cpx> b((size_t)NF, dsp::cpx(0, 0));
    for (long i = 0; i < N; ++i) b[(size_t)i] = dsp::cpx((float)(m[(size_t)i] * (0.5 - 0.5 * std::cos(2.0 * dsp::kPi * (i + 0.5) / N))), 0.f);
    fft.forward(b.data());
    const double edges[9] = {30, 60, 120, 250, 500, 1000, 2000, 4000, 12000};
    double e[8] = {0}, mx = 1e-20;
    for (int k = 1; k < NF / 2; ++k) {
        const double f = (double)k * sr / NF;
        for (int j = 0; j < 8; ++j)
            if (f >= edges[j] && f < edges[j + 1]) { e[j] += (double)std::norm(b[(size_t)k]); break; }
    }
    for (int j = 0; j < 8; ++j) mx = std::max(mx, e[j]);
    for (int j = 0; j < 8; ++j) bandsDb[(size_t)j] = (float)(10.0 * std::log10(e[j] / mx + 1e-10));
    const long w = (long)(0.010 * sr);
    double pk = 1e-12;
    std::vector<double> r(12, 0.0);
    for (int j = 0; j < 12; ++j) {
        double s = 0; long c = 0;
        for (long i = j * w; i < (j + 1) * w && i < n; ++i, ++c) s += (double)m[(size_t)i] * m[(size_t)i];
        r[(size_t)j] = c ? std::sqrt(s / c) : 0.0;
        pk = std::max(pk, r[(size_t)j]);
    }
    for (int j = 0; j < 12; ++j) envDb[(size_t)j] = (float)(20.0 * std::log10(r[(size_t)j] / pk + 1e-6));
}

// 1 = el golpe tiene el perfil esperado del tipo; 0 = claramente es otro sonido (p. ej. un "snare" que es un bombo)
static float typeFit(const AudioBuf& shot, SoundType t) {
    std::vector<float> bd, ev;
    shotProfile(shot, bd, ev);
    double e[8], tot = 1e-20;
    for (int j = 0; j < 8; ++j) { e[j] = std::pow(10.0, bd[(size_t)j] / 10.0); tot += e[j]; }
    const double lo = (e[0] + e[1]) / tot, hi = (e[6] + e[7]) / tot, mid = (e[2] + e[3] + e[4] + e[5]) / tot;
    switch (t) {
        case SoundType::Kick:   return lo > 0.45 ? 1.f : 0.f;
        case SoundType::Snare:  return (lo > 0.55 && hi < 0.05) ? 0.f : 1.f;
        case SoundType::Clap:   return lo > 0.40 ? 0.f : 1.f;
        case SoundType::HiHat:  return (hi < 0.35 || lo > 0.2) ? 0.f : 1.f;
        default: (void)mid; return 1.f;
    }
}

std::vector<CloneResult> cloneCandidates(const Song& song, SoundType type, Quality q, int maxCand, Progress cb) {
    std::vector<CloneResult> out;
    auto fail = [&](const std::string& msg) {
        CloneResult R;
        R.message = msg;
        out.assign(1, R);
        return out;
    };
    if (!song.ready) return fail("Primero suelta una cancion.");
    auto report = [&](float v) { if (cb) cb(v); };
    const int sr = song.mix.sr;
    const bool max = (q == Quality::Max);
    const size_t kMax = (max ? 96 : 24);
    const TypeCfg cfg = cfgFor(type);
    maxCand = std::max(1, std::min(50, maxCand));
    report(0.05f);

    // ================================================================ BAJO
    if (type == SoundType::Bass) {
        double sd = 0;
        auto notes = trackBass(song.sep.harm, sd);
        report(0.4f);
        if (notes.size() < 2) return fail("No se detecto una linea de bajo clara en esta cancion.");
        std::vector<float> lp = song.sep.harm.mono();
        dsp::filterZeroPhase(lp, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 500, 0, 0.707));
        std::vector<float> lpP = song.sep.perc.mono();
        dsp::filterZeroPhase(lpP, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 500, 0, 0.707));
        for (auto& n : notes) n.start = refineBassOnset(lp, n.start);
        {   // descarta "notas" que en realidad son el cuerpo de un bombo: al comienzo dominan los transitorios
            std::vector<BassNote> kept;
            for (auto& n : notes) {
                const long a = std::max(0L, n.start), b = std::min<long>((long)lp.size(), n.start + (long)(0.05 * sr));
                if (b - a < 64) continue;
                const float eh = dsp::rms(&lp[(size_t)a], (size_t)(b - a)), ep = dsp::rms(&lpP[(size_t)a], (size_t)(b - a));
                if (ep > 0.7f * eh) continue;
                kept.push_back(n);
            }
            if (kept.size() >= 2) notes = kept;
        }
        std::sort(notes.begin(), notes.end(), [](const BassNote& a, const BassNote& b) { return a.start < b.start; });
        std::map<int, double> score;
        for (auto& n : notes) score[n.pitch] += std::min(0.8, (double)(n.end - n.start) / sr);
        std::vector<std::pair<double, int>> ranked;
        for (auto& kv : score) ranked.push_back({kv.second, kv.first});
        std::sort(ranked.rbegin(), ranked.rend());
        for (size_t i = 0; i < ranked.size() && (int)out.size() < maxCand; ++i) {
            CloneResult R = bassCandidate(song, notes, lp, ranked[i].second, cfg, kMax);
            if (R.ok) out.push_back(std::move(R));
            report(0.4f + 0.5f * (float)(i + 1) / (float)ranked.size());
        }
        if (out.empty()) return fail("No se pudo clonar el bajo de esta cancion.");
        return out;
    }

    // ============================================================ BATERIA
    // Fuente: el residuo percusivo pierde el cuerpo tonal de bombos y cajas (el HPSS lo manda a la parte
    // armonica), asi que bombo, caja y aplauso se extraen de la mezcla; el apilado cancela lo que no se repite.
    // El hi-hat si se extrae del residuo percusivo (limpia notas sostenidas).
    const AudioBuf& src = (type == SoundType::HiHat) ? song.sep.perc : song.mix;
    const long n = (long)src.size();
    const auto det = detectionFn(song.sep.env, type);
    // detecciones de los demas tipos para medir cuanto "coincide" cada golpe con otro instrumento
    struct Other { std::vector<float> d; float p99; float w; };
    std::vector<Other> others;
    {
        const SoundType all[4] = {SoundType::Kick, SoundType::Snare, SoundType::Clap, SoundType::HiHat};
        for (SoundType o : all) {
            if (o == type) continue;
            float w = 1.0f;
            if (o == SoundType::HiHat) w = 0.3f;
            else if (type == SoundType::Clap && o == SoundType::Kick) w = 0.5f;
            else if (type == SoundType::HiHat) w = 0.4f;
            Other ot;
            ot.d = detectionFn(song.sep.env, o);
            ot.p99 = std::max(1e-6f, dsp::percentile(ot.d, 0.99));
            ot.w = w;
            others.push_back(std::move(ot));
        }
    }
    const auto peaks = pickPeaks(det, cfg.minSepFrames);
    if (peaks.size() < 3) return fail("No se detectaron suficientes golpes de ese tipo en la cancion.");
    report(0.15f);
    const auto sig = bandSignal(src, type);
    std::vector<double> cs((size_t)n + 1, 0.0);
    for (long i = 0; i < n; ++i) cs[(size_t)i + 1] = cs[(size_t)i] + std::fabs(sig[(size_t)i]);
    const auto mono = src.mono();
    const long pre = (long)(cfg.prerollMs * 0.001 * sr);

    std::vector<Hit> hits;
    for (int k : peaks) {
        Hit h;
        h.frame = k;
        h.strength = det[(size_t)k];
        const long t = (long)k * song.sep.hop;
        h.start = refineOnset(cs, t, n) - pre;
        if (h.start < 0 || h.start + cfg.featSamples + 64 >= n) continue;
        float fr[5] = {0, 0, 0, 0, 0};
        h.feat = featureOf(mono, h.start, cfg.featSamples, sr, fr);
        switch (type) {
            case SoundType::Kick:  h.typeness = fr[0]; break;
            case SoundType::Snare: h.typeness = std::min(1.f, 0.5f + 2.5f * std::sqrt(std::max(0.f, fr[1] * fr[3]))); break;
            case SoundType::Clap:  h.typeness = 0.5f + 0.5f * fr[2]; break;
            default:               h.typeness = 0.5f + 0.5f * fr[4]; break;
        }
        if (type == SoundType::HiHat) {  // los hi-hats son cortos: la caja y el aplauso tienen cola larga
            const long e1 = std::min<long>(n, h.start + (long)(0.04 * sr)), e2 = std::min<long>(n, h.start + (long)(0.20 * sr));
            double a1 = 0, a2 = 0;
            for (long i = h.start; i < e1; ++i) a1 += (double)mono[(size_t)i] * mono[(size_t)i];
            for (long i = h.start; i < e2; ++i) a2 += (double)mono[(size_t)i] * mono[(size_t)i];
            const float shortness = (float)(a1 / (a2 + 1e-20));
            h.typeness *= 0.4f + 0.6f * std::min(1.f, std::max(0.f, (shortness - 0.35f) / 0.35f));
        }
        float cont = 0.f;
        for (const auto& ot : others)
            for (int j = -1; j <= 1; ++j) {
                const long kk = (long)k + j;
                if (kk < 0 || kk >= (long)ot.d.size()) continue;
                cont = std::max(cont, ot.w * std::min(1.0f, ot.d[(size_t)kk] / ot.p99));
            }
        h.purity = 1.f - std::min(1.f, cont);
        hits.push_back(std::move(h));
    }
    if (hits.size() < 3) return fail("Golpes demasiado cerca del borde para clonar.");
    report(0.3f);

    // agrupado voraz por parecido espectral
    std::vector<size_t> order(hits.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return hits[a].strength > hits[b].strength; });
    std::vector<size_t> centers;
    for (size_t idx : order) {
        int best = -1;
        float bs = (type == SoundType::HiHat) ? 0.6f : 0.85f;   // los hi-hats (ruido) varian mas entre si
        for (size_t c = 0; c < centers.size(); ++c) {
            const float s = cosine(hits[idx].feat, hits[centers[c]].feat);
            if (s > bs) { bs = s; best = (int)c; }
        }
        if (best < 0) { centers.push_back(idx); best = (int)centers.size() - 1; }
        hits[idx].cluster = best;
    }
    float maxStr = 1e-9f;
    for (auto& h : hits) maxStr = std::max(maxStr, h.strength);
    // puntaje del grupo: fuerza (los golpes reales del tipo pegan mas fuerte que los restos de otros sonidos),
    // parecido con el tipo pedido y aislamiento (un golpe solo vale mas que uno en capa con otro instrumento)
    std::vector<double> csz(centers.size(), 0.0);
    std::vector<int> ccount(centers.size(), 0);
    for (auto& h : hits) {
        const double st = h.strength / maxStr;
        csz[(size_t)h.cluster] += st * st * h.typeness * h.typeness * (0.4 + 0.6 * h.purity);
        ccount[(size_t)h.cluster]++;
    }
    std::vector<int> rankC;
    for (size_t c = 0; c < centers.size(); ++c) if (ccount[c] >= 2) rankC.push_back((int)c);
    if (rankC.empty()) for (size_t c = 0; c < centers.size(); ++c) rankC.push_back((int)c);
    std::sort(rankC.begin(), rankC.end(), [&](int a, int b) { return csz[(size_t)a] > csz[(size_t)b]; });
#ifdef GRAVITY_DEBUG
    for (size_t c = 0; c < centers.size(); ++c) {
        int cntc = 0; double pur = 0, str = 0, tys = 0; std::string times;
        for (auto& h : hits) if (h.cluster == (int)c) { ++cntc; pur += h.purity; str += h.strength; tys += h.typeness; if (times.size() < 100) times += std::to_string((double)h.start / sr).substr(0, 5) + " "; }
        std::fprintf(stderr, "  cluster %zu: n=%d pureza=%.2f fuerza=%.2f tipo=%.2f score=%.2f %s\n", c, cntc, pur / std::max(1, cntc), str / std::max(1, cntc), tys / std::max(1, cntc), csz[c], times.c_str());
    }
#endif

    // disponibilidad hasta el siguiente golpe (de cualquier grupo)
    std::vector<size_t> byTime(hits.size());
    std::iota(byTime.begin(), byTime.end(), 0);
    std::sort(byTime.begin(), byTime.end(), [&](size_t a, size_t b) { return hits[a].start < hits[b].start; });
    for (size_t i = 0; i < byTime.size(); ++i) {
        Hit& h = hits[byTime[i]];
        long lim = (long)(cfg.winSec * sr);
        if (i + 1 < byTime.size()) lim = std::min(lim, hits[byTime[i + 1]].start - h.start - (long)(0.008 * sr));
        h.avail = std::max(0L, std::min(lim, n - h.start));
    }

    // ---- construye un candidato a partir de un grupo
    std::map<int, std::vector<PatHit>> patCache;
    auto fromCluster = [&](int mainC, int single = -1, int part = 0, int parts = 1) -> CloneResult {
        CloneResult R;
        R.hitsFound = (int)peaks.size();
        std::vector<size_t> mi;
        for (size_t idx : order) if (hits[idx].cluster == mainC) mi.push_back(idx);
        if (mi.empty()) { R.message = "Grupo vacio."; return R; }
        std::sort(mi.begin(), mi.end(), [&](size_t a, size_t b) {
            return hits[a].purity * hits[a].strength > hits[b].purity * hits[b].strength;
        });
        if (single >= 0) mi.assign(1, (size_t)single);
        else {   // si la mayoria son golpes aislados se usan solo esos
            std::vector<size_t> pure;
            for (size_t idx : mi) if (hits[idx].purity >= 0.5f) pure.push_back(idx);
            if (pure.size() >= 3 && pure.size() * 2 >= mi.size()) mi = pure;
        }
        if (parts > 1 && single < 0) {   // variante: apilado de una parte de los golpes (reparto alterno, todas de calidad similar)
            std::vector<size_t> sub;
            for (size_t j = 0; j < mi.size(); ++j) if ((int)(j % (size_t)parts) == part) sub.push_back(mi[j]);
            if (sub.size() >= 3) mi = sub;
        }
        // el patron usa todos los golpes parecidos, aunque vayan en capa con otro sonido
        std::vector<size_t> patIdx;
        for (size_t idx : order)
            if (hits[idx].cluster == mainC || cosine(hits[idx].feat, hits[centers[(size_t)mainC]].feat) >= 0.6f) patIdx.push_back(idx);

        // alineado fino contra el golpe de referencia (copia: no se altera el original)
        std::vector<long> st(mi.size());
        for (size_t j = 0; j < mi.size(); ++j) st[j] = hits[mi[j]].start;
        const long G = 1024, maxLag = max ? 160 : 96;
        for (size_t j = 1; j < mi.size(); ++j) st[j] += bestLag(sig, st[0], st[j], G, maxLag);
        if (mi.size() > kMax) { mi.resize(kMax); st.resize(kMax); }

        const size_t M = mi.size();
        long G2 = 2048;
        for (size_t j = 0; j < M; ++j) G2 = std::min(G2, std::max(256L, n - st[j] - 1));
        std::vector<double> mc(M, 0.0);
        for (size_t a = 0; a < M; ++a)
            for (size_t b = 0; b < M; ++b)
                if (a != b) mc[a] += normCorr(&sig[(size_t)st[a]], &sig[(size_t)st[b]], G2);
        const size_t med = (size_t)(std::max_element(mc.begin(), mc.end()) - mc.begin());

        std::vector<Member> members;
        double sumCorr = 0;
        long maxAvail = 0;
        for (size_t a = 0; a < M; ++a) {
            const double c = (a == med) ? 1.0 : normCorr(&sig[(size_t)st[med]], &sig[(size_t)st[a]], G2);
            if (M > 2 && c < (type == SoundType::HiHat ? 0.05 : 0.5)) continue;   // el hi-hat es ruido: sus golpes se parecen poco entre si
            double xr = 0, rr = 0;
            for (long k = 0; k < G2; ++k) {
                xr += (double)sig[(size_t)(st[a] + k)] * sig[(size_t)(st[med] + k)];
                rr += (double)sig[(size_t)(st[med] + k)] * sig[(size_t)(st[med] + k)];
            }
            const long av = hits[mi[a]].avail;
            members.push_back({st[a], std::min(5.0, std::max(0.2, xr / (rr + 1e-12))), av});
            sumCorr += c;
            maxAvail = std::max(maxAvail, av);
        }
        if (members.empty()) { R.message = "No se pudo alinear los golpes."; return R; }
        const long L = std::max<long>(256, std::min<long>((long)(cfg.winSec * sr), maxAvail));
        {   // golpes del mismo grupo (verificados en la region analizada): semillas para buscar el resto en toda la cancion
            for (size_t idx : order) {
                if (hits[idx].cluster != mainC) continue;
                R.seedStart.push_back(song.regionStart + (double)hits[idx].start / sr);
                if (R.seedStart.size() >= 64) break;
            }
        }
        R.shot = stackMembers(src, members, L, (type != SoundType::HiHat && !song.drumsOnly) ? &song.sep.harm : nullptr, 240.0 / std::max(40.0, song.info.bpm) * src.sr);
        finalizeShot(R.shot, cfg, true);
        R.hitsUsed = (int)members.size();
        R.confidence = (float)std::min(1.0, std::max(0.0, sumCorr / members.size())) * (0.5f + 0.5f * std::min(1.0f, members.size() / 6.0f));
        if (single >= 0) { R.single = true; R.timeSec = song.regionStart + (double)(hits[(size_t)single].start + pre) / sr; }
        else if (members.size() < 3) R.message = "Aviso: pocos golpes repetidos; el resultado puede traer restos de otros sonidos.";
        // el patron se verifica con el propio one-shot: un golpe cuenta solo si se parece de verdad a la plantilla
        // (asi no entran notas de bajo, restos de otros instrumentos ni golpes falsos)
        auto cached = patCache.find(mainC);
        if (cached == patCache.end() && single < 0) {
            const std::vector<float> tm = R.shot.mono();
            const long G3 = std::min<long>((long)tm.size(), 2048);
            auto nccAt = [&](long st) {
                double best = -1;
                for (long lag = -24; lag <= 24; lag += 2) {
                    const long s0 = st + lag;
                    if (s0 < 0 || s0 + G3 >= n) continue;
                    double ab = 0, aa = 0, bb = 0;
                    for (long i = 0; i < G3; ++i) { const double a = tm[(size_t)i], b = mono[(size_t)(s0 + i)]; ab += a * b; aa += a * a; bb += b * b; }
                    best = std::max(best, ab / (std::sqrt(aa * bb) + 1e-12));
                }
                return best;
            };
            std::vector<double> mn;
            for (auto& m : members) mn.push_back(nccAt(m.start));
            std::sort(mn.begin(), mn.end());
            const double med = mn.empty() ? 0.5 : mn[mn.size() / 2];
            const double thr = std::min(0.40, std::max(0.18, 0.40 * med));
            std::vector<PatHit> ph;
            for (size_t i = 0; i < hits.size(); ++i)
                if (hits[i].cluster == mainC || nccAt(hits[i].start) >= thr) ph.push_back({(double)(hits[i].start + pre) / sr, hits[i].strength, 60, 0.0});
            cached = patCache.emplace(mainC, std::move(ph)).first;
        }
        if (cached != patCache.end()) buildPattern(cached->second, song.info, false, 60, R);
        R.ok = !R.shot.empty();
        return R;
    };

    // 1) apilado de los grupos mas probables (promedio de todos sus golpes)
    // Con pocos candidatos (lo normal: 10) todos son variantes del MISMO sonido, el grupo dominante de la cancion:
    // primero el apilado de todos sus golpes, luego tres apilados parciales y despues golpes reales sueltos.
    const bool sameSound = maxCand <= 12;
    const size_t nStack = sameSound ? 1 : std::min<size_t>(rankC.size(), 3);
    for (size_t i = 0; i < nStack && (int)out.size() < maxCand; ++i) {
        CloneResult R = fromCluster(rankC[i]);
        if (R.ok) out.push_back(std::move(R));
        report(0.4f + 0.2f * (float)(i + 1) / (float)nStack);
    }
    if (sameSound && !out.empty()) {
        for (int part = 0; part < 3 && (int)out.size() < maxCand; ++part) {
            CloneResult R = fromCluster(rankC[0], -1, part, 3);
            if (R.ok) out.push_back(std::move(R));
        }
    }
    // 2) golpes sueltos reales de la cancion, los mas aislados primero (como un selector de "golpes encontrados")
    if (maxCand > 3) {
        std::vector<size_t> pool;
        for (size_t c = 0; c < std::min<size_t>(rankC.size(), sameSound ? 1 : (maxCand > 24 ? 4 : 2)); ++c)
            for (size_t idx = 0; idx < hits.size(); ++idx)
                if (hits[idx].cluster == rankC[c] && hits[idx].avail > (long)(0.06 * sr)) pool.push_back(idx);
        auto score = [&](size_t i) {
            const Hit& h = hits[i];
            const float cl = (h.cluster == rankC[0]) ? 1.0f : 0.8f;
            return cl * (0.55f * h.purity + 0.25f * std::min(1.f, h.strength / maxStr) + 0.20f * std::min(1.f, (float)h.avail / (float)(cfg.winSec * sr)));
        };
        std::sort(pool.begin(), pool.end(), [&](size_t a, size_t b) { return score(a) > score(b); });
        std::vector<double> chosen;
        for (size_t idx : pool) {
            if ((int)out.size() >= maxCand) break;
            const double ts = (double)hits[idx].start / sr;
            bool near = false;
            for (double c : chosen) if (std::fabs(c - ts) < 1.0) near = true;  // no repetir el mismo compas
            if (near) continue;
            chosen.push_back(ts);
            CloneResult R = fromCluster(hits[idx].cluster, (int)idx);
            if (R.ok) out.push_back(std::move(R));
        }
        // segunda pasada: si faltan, se acepta cualquier golpe suelto a mas de 0.3 s de los ya elegidos
        for (size_t idx : pool) {
            if ((int)out.size() >= maxCand) break;
            const double ts = (double)hits[idx].start / sr;
            bool near = false;
            for (double c : chosen) if (std::fabs(c - ts) < 0.3) near = true;
            if (near) continue;
            chosen.push_back(ts);
            CloneResult R = fromCluster(hits[idx].cluster, (int)idx);
            if (R.ok) out.push_back(std::move(R));
        }
        report(0.95f);
    }
    if (out.empty()) return fail("No se pudo clonar ese sonido de esta cancion.");
    // los candidatos con perfil de otro instrumento (p. ej. un bombo entre los snares) pasan al final
    std::stable_partition(out.begin(), out.end(), [&](const CloneResult& r) { return typeFit(r.shot, type) >= 0.5f; });
    return out;
}

struct MidiHit { double s; float g; };   // posicion en semicorcheas y ganancia relativa

// A partir de los golpes ya detectados (en pasos de semicorchea): quita lo que cae fuera de la rejilla, cuantiza y arma el MIDI.
static bool finishMidi(const Song& song, std::vector<MidiHit>& hs, SongMidi& out) {
    const double stepDur = 60.0 / song.info.bpm / 4.0;
    const double g0 = song.regionStart + song.info.gridOffset;
    if (hs.empty()) return false;
    // desfase tipico respecto de la rejilla; si la cancion esta cuantizada, lo que cae fuera de rejilla es casi seguro un falso positivo
    std::vector<double> res;
    for (auto& h : hs) res.push_back(h.s - std::round(h.s));
    std::nth_element(res.begin(), res.begin() + res.size() / 2, res.end());
    double shift = res[res.size() / 2];
    if (std::fabs(shift) > 0.4) shift = 0;
    size_t onGrid = 0;
    for (auto& h : hs) if (std::fabs(h.s - shift - std::round(h.s - shift)) <= 0.3) ++onGrid;
    if (onGrid * 10 >= hs.size() * 7) {
        std::vector<MidiHit> keep;
        for (auto& h : hs) if (std::fabs(h.s - shift - std::round(h.s - shift)) <= 0.3) keep.push_back(h);
        hs.swap(keep);
    }
    const double s0 = (0.0 - g0) / stepDur - 4.0 * song.info.barPhase;
    const long bar0 = (long)std::floor(s0 / 16.0);
    std::vector<float> gs;
    for (auto& h : hs) gs.push_back(h.g);
    std::sort(gs.begin(), gs.end());
    const float g95 = std::max(1e-9f, gs[(size_t)((gs.size() - 1) * 0.95)]);
    std::map<long, Note> byStep;
    for (auto& h : hs) {
        const long rel = std::lround(h.s - shift) - 4L * song.info.barPhase - 16L * bar0;
        if (rel < 0) continue;
        Note n;
        n.step = (int)rel; n.len = 1; n.pitch = 60;
        n.vel = 60 + (int)std::lround(67.0 * std::min(1.0f, h.g / g95));
        auto it = byStep.find(rel);
        if (it == byStep.end() || it->second.vel < n.vel) byStep[rel] = n;
    }
    {   // el patron de bucle sale de los mismos golpes (ya sin falsos positivos)
        std::vector<PatHit> ph;
        for (auto& h : hs) ph.push_back({song.info.gridOffset + h.s * stepDur, h.g, 60, 0.0});
        CloneResult tmp;
        buildPattern(ph, song.info, false, 60, tmp);
        out.loop = tmp.pattern;
        out.loopBars = tmp.bars;
    }
    long maxStep = 0;
    for (auto& kv : byStep) { out.notes.push_back(kv.second); maxStep = std::max(maxStep, kv.first); }
    out.hits = (int)out.notes.size();
    out.bars = (int)(maxStep / 16 + 1);
    return out.hits > 0;
}

// Hi-hat: es ruido, su plantilla casi no correlaciona con otros golpes; se detecta por la subida de energia de la banda aguda.
static bool hatMidi(const Song& song, const std::vector<float>& sig, SongMidi& out) {
    const int sr = song.mix.sr;
    const long N = (long)sig.size();
    const long W = std::max(1L, (long)(0.002 * sr));
    std::vector<float> env((size_t)N / (size_t)W + 1, 0.f);
    for (long i = 0; i < N; ++i) env[(size_t)(i / W)] += sig[(size_t)i] * sig[(size_t)i];
    for (auto& v : env) v = std::sqrt(v / (float)W);
    const size_t M = env.size();
    if (M < 64) return false;
    // flujo de energia en dB (solo subidas) frente a la media de los 30 ms anteriores
    std::vector<float> flux(M, 0.f);
    const size_t back = 15;
    for (size_t k = back; k < M; ++k) {
        float m = 0.f;
        for (size_t j = k - back; j < k; ++j) m += env[j];
        m /= (float)back;
        flux[k] = std::max(0.f, 20.f * std::log10((env[k] + 1e-7f) / (m + 1e-7f)));
    }
    std::vector<float> sorted(flux.begin(), flux.end());
    std::sort(sorted.begin(), sorted.end());
    const float medv = sorted[sorted.size() / 2], p90 = sorted[(size_t)((sorted.size() - 1) * 0.9)];
    const float thr = std::max(3.0f, medv + 0.5f * (p90 - medv) + 1.5f);   // al menos +3 dB sobre lo reciente
    const double stepDur = 60.0 / song.info.bpm / 4.0;
    const size_t minSep = (size_t)std::max(1L, (long)(0.5 * stepDur * sr / W));   // no mas de un golpe por media semicorchea
    const double g0 = song.regionStart + song.info.gridOffset;
    std::vector<MidiHit> hs;
    long lastK = -1000;
    for (size_t k = back + 1; k + 2 < M; ++k) {
        if (flux[k] < thr || flux[k] < flux[k - 1] || flux[k] < flux[k + 1]) continue;
        if ((long)k - lastK < (long)minSep) continue;
        lastK = (long)k;
        float pk = 0.f;
        for (size_t j = k; j < std::min(M, k + 4); ++j) pk = std::max(pk, env[j]);
        const double t = (double)(k * (size_t)W) / sr;
        hs.push_back({(t - g0) / stepDur, pk});
    }
    return finishMidi(song, hs, out);
}

// ------------------------------------------------------- MIDI de toda la cancion
// Busca en la cancion completa los golpes que se parecen al one-shot elegido: correlacion cruzada normalizada (por FFT, muestra a
// muestra) sobre la banda del tipo. Como el candidato puede traer restos de otros instrumentos, la plantilla se rehace con los
// golpes del mismo grupo (semillas) apilados con media recortada, y con ella se vuelve a buscar en toda la cancion.
static bool songMidiNcc(const Song& song, const CloneResult& cand, SoundType type, SongMidi& out) {
    out = SongMidi();
    if (!song.ready || song.fullMono.empty() || cand.shot.empty() || type == SoundType::Bass || song.info.bpm <= 0) return false;
    const int sr = song.mix.sr;
    const TypeCfg cfg = cfgFor(type);
    std::vector<float> sig;
    {
        AudioBuf fb;
        fb.sr = sr; fb.l = song.fullMono; fb.r = fb.l;
        sig = bandSignal(fb, type);
    }
    std::vector<float> tm = bandSignal(cand.shot, type);
    const long N = (long)sig.size();
    const long G = std::min<long>((long)tm.size(), type == SoundType::HiHat ? 1024 : 2048);
    if (G < 256 || N < G * 4) return false;
    tm.resize((size_t)G);
    std::vector<double> cs2((size_t)N + 1, 0.0);
    for (long i = 0; i < N; ++i) cs2[(size_t)i + 1] = cs2[(size_t)i] + (double)sig[(size_t)i] * sig[(size_t)i];
    const long POOL = 8;
    const long P = (N - G) / POOL;
    double eMax = 0;
    for (long k = 0; k < P; ++k) eMax = std::max(eMax, cs2[(size_t)(k * POOL + G)] - cs2[(size_t)(k * POOL)]);
    std::vector<float> ncc((size_t)P, 0.f);
    std::vector<uint8_t> offs((size_t)P, 0);
    const int FM = 65536;
    dsp::FFT fft(FM);
    auto posOf = [&](long k) { return k * POOL + (long)offs[(size_t)k]; };
    // correlacion cruzada normalizada en todas las muestras, reducida a 1 valor maximo por cada POOL muestras
    auto scan = [&]() {
        std::fill(ncc.begin(), ncc.end(), 0.f);
        double et = 0;
        for (long i = 0; i < G; ++i) et += (double)tm[(size_t)i] * tm[(size_t)i];
        if (et < 1e-12) return;
        std::vector<dsp::cpx> T((size_t)FM), X((size_t)FM);
        for (long i = 0; i < FM; ++i) T[(size_t)i] = i < G ? dsp::cpx(tm[(size_t)i], 0.f) : dsp::cpx(0.f, 0.f);
        fft.forward(T.data());
        const long segHop = FM - G;
        for (long a = 0; a < N - G; a += segHop) {
            for (long i = 0; i < FM; ++i) X[(size_t)i] = (a + i < N) ? dsp::cpx(sig[(size_t)(a + i)], 0.f) : dsp::cpx(0.f, 0.f);
            fft.forward(X.data());
            for (long i = 0; i < FM; ++i) X[(size_t)i] *= std::conj(T[(size_t)i]);
            fft.inverse(X.data());
            const long lim = std::min(segHop, N - G - a);
            for (long s = 0; s < lim; ++s) {
                const long pos = a + s;
                const long k = pos / POOL;
                if (k >= P) break;
                const double ew = cs2[(size_t)(pos + G)] - cs2[(size_t)pos];
                if (ew < 1e-5 * eMax) continue;
                const float v = (float)(X[(size_t)s].real() / (std::sqrt(et * ew) + 1e-12));
                if (v > ncc[(size_t)k]) { ncc[(size_t)k] = v; offs[(size_t)k] = (uint8_t)(pos - k * POOL); }
            }
        }
    };
    const long sepP = std::max(1L, (long)cfg.minSepFrames * 512L / POOL);
    auto peaksOf = [&]() {
        std::vector<long> pk;
        for (long k = 1; k + 1 < P; ++k) {
            const float v = ncc[(size_t)k];
            if (v <= 0.f || v < ncc[(size_t)k - 1] || v < ncc[(size_t)k + 1]) continue;
            bool isMax = true;
            for (long j = std::max(0L, k - sepP); j <= std::min(P - 1, k + sepP) && isMax; ++j)
                if (ncc[(size_t)j] > v) isMax = false;
            if (isMax) pk.push_back(k);
        }
        return pk;
    };
    const double stepDur = 60.0 / song.info.bpm / 4.0;
    const double g0 = song.regionStart + song.info.gridOffset;
    auto stepOfPos = [&](long pos) { return ((double)pos / sr + cfg.prerollMs * 0.001 - g0) / stepDur; };

    scan();
    std::vector<long> pk = peaksOf();
    if (pk.size() < 2) return false;
    // ---- plantilla a partir de los golpes del mismo grupo: se apilan en toda la cancion, alineados con la plantilla previa
    if (cand.seedStart.size() >= 4) {
        std::vector<long> sd;
        for (double s : cand.seedStart) { const long p = std::lround(s * sr); if (p >= 64 && p + G + 256 < N) sd.push_back(p); }
        if (sd.size() >= 4) {
            std::vector<float> ref0 = tm;
            for (int round = 0; round < 3; ++round) {
                std::vector<std::vector<float>> win;
                for (long p : sd) {
                    long bestS = p; double bestC = -2;
                    for (long s0 = std::max(0L, p - 48); s0 <= std::min(N - G - 1, p + 48); ++s0) {
                        double ab = 0;
                        for (long i = 0; i < G; ++i) ab += (double)ref0[(size_t)i] * sig[(size_t)(s0 + i)];
                        const double c = ab / std::sqrt(cs2[(size_t)(s0 + G)] - cs2[(size_t)s0] + 1e-12);
                        if (c > bestC) { bestC = c; bestS = s0; }
                    }
                    win.emplace_back(sig.begin() + bestS, sig.begin() + bestS + G);
                    double e = 0;
                    for (float v : win.back()) e += (double)v * v;
                    const float g = (float)(1.0 / std::sqrt(e + 1e-12));
                    for (auto& v : win.back()) v *= g;
                }
                std::vector<float> nt((size_t)G), col(win.size());
                for (long i = 0; i < G; ++i) {
                    for (size_t w = 0; w < win.size(); ++w) col[w] = win[w][(size_t)i];
                    nt[(size_t)i] = trimmedMean(col);
                }
                ref0 = nt;
            }
            tm = std::move(ref0);
            scan();
            pk = peaksOf();
            if (pk.size() < 2) return false;
        }
    }
    std::vector<float> vals;
    for (long k : pk) vals.push_back(ncc[(size_t)k]);
    std::sort(vals.begin(), vals.end(), std::greater<float>());
    const size_t top = std::min<size_t>(vals.size(), 40);
    const float ref = vals[top / 2];
    float thr = std::max(0.28f, 0.65f * ref);
    {   // si los valores se separan en dos grupos claros (golpes de verdad / parecidos casuales) se corta entre ambos (Otsu)
        std::vector<float> v;
        for (float x : vals) if (x > 0.15f) v.push_back(x);
        double bestVar = -1, cut = 0, mh = 0, ml = 0;
        for (size_t c = 4; c + 4 < v.size(); ++c) {   // v esta ordenado de mayor a menor: [0,c) alto, [c,n) bajo
            double a = 0, b = 0;
            for (size_t i = 0; i < c; ++i) a += v[i];
            for (size_t i = c; i < v.size(); ++i) b += v[i];
            a /= c; b /= (double)(v.size() - c);
            const double w1 = (double)c / v.size(), var = w1 * (1 - w1) * (a - b) * (a - b);
            if (var > bestVar) { bestVar = var; cut = 0.5 * (v[c - 1] + v[c]); mh = a; ml = b; }
        }
        if (bestVar > 0 && mh - ml > 0.25) thr = std::max(thr, (float)cut);
    }
    if (std::getenv("SMDBG")) {
        std::fprintf(stderr, "  songMidi tipo %d: picos %zu ref %.2f thr %.2f G %ld semillas %zu\n   ", (int)type, pk.size(), ref, thr, G, cand.seedStart.size());
        int c = 0;
        for (long k : pk) if (ncc[(size_t)k] > 0.15f && c++ < 60) std::fprintf(stderr, " %.1f:%.2f", stepOfPos(posOf(k)), ncc[(size_t)k]);
        std::fprintf(stderr, "\n");
    }
    double et = 0;
    for (long i = 0; i < G; ++i) et += (double)tm[(size_t)i] * tm[(size_t)i];
    std::vector<MidiHit> hs;
    for (long k : pk) {
        if (ncc[(size_t)k] < thr) continue;
        const long pos = posOf(k);
        double ab = 0;
        for (long i = 0; i < G; ++i) ab += (double)tm[(size_t)i] * sig[(size_t)(pos + i)];
        hs.push_back({stepOfPos(pos), (float)std::max(0.0, ab / (et + 1e-12))});
    }
    return finishMidi(song, hs, out);
}

CloneResult cloneOneShot(const Song& song, SoundType type, Quality q, Progress cb) {
    auto v = cloneCandidates(song, type, q, 1, cb);
    return v.empty() ? CloneResult() : v[0];
}

// MIDI de toda la cancion. El hi-hat es ruido y su plantilla correlaciona poco: se calculan dos detecciones (por plantilla y por
// subida de energia aguda) y se usa la de plantilla si encuentra una cantidad comparable; si no, la de energia.
bool songMidi(const Song& song, const CloneResult& cand, SoundType type, SongMidi& out) {
    if (type != SoundType::HiHat) return songMidiNcc(song, cand, type, out);
    SongMidi a, b;
    const bool oa = songMidiNcc(song, cand, type, a);
    bool ob = false;
    if (song.ready && !song.fullMono.empty() && song.info.bpm > 0) {
        AudioBuf fb;
        fb.sr = song.mix.sr; fb.l = song.fullMono; fb.r = fb.l;
        ob = hatMidi(song, bandSignal(fb, type), b);
    }
    if (oa && (!ob || a.hits * 2 >= b.hits)) { out = std::move(a); return true; }
    if (ob) { out = std::move(b); return true; }
    out = SongMidi();
    return false;
}

}  // namespace gravity
