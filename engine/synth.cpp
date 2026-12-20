// Gravity engine - reconstruccion limpia del bombo (one-shot "profesional").
// El bombo es, en esencia, un seno cuyo tono baja rapido y cuya amplitud decae. Se miden esos parametros del
// golpe extraido (solo cuenta lo que se correlaciona con el modelo, asi que melodias y ruido de fondo no entran)
// y se vuelve a sintetizar limpio. El click inicial se conserva de la grabacion original.
#include "gravity_engine.h"
#include "dsp.h"
#include <algorithm>
#include <cstdint>
#include <cmath>

namespace gravity {

namespace {
struct KP { double fe, fs, tp, ta, ph; };

inline double kickPhase(const KP& p, double t) {
    return 2.0 * dsp::kPi * (p.fe * t + (p.fs - p.fe) * p.tp * (1.0 - std::exp(-t / p.tp))) + p.ph;
}
inline double kickAmp(const KP& p, double t) { return std::min(1.0, t / 0.0015) * std::exp(-t / p.ta); }

double ncc(const std::vector<float>& a, const std::vector<double>& b) {
    double ab = 0, aa = 0, bb = 0;
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) { ab += (double)a[i] * b[i]; aa += (double)a[i] * a[i]; bb += b[i] * b[i]; }
    return ab / (std::sqrt(aa * bb) + 1e-12);
}
}  // namespace

bool resynthKick(const AudioBuf& in, AudioBuf& out) {
    const int sr = in.sr;
    const long n = (long)in.size();
    if (n < (long)(0.08 * sr)) return false;
    std::vector<float> mono = in.mono();
    std::vector<float> lp = mono;
    dsp::filterZeroPhase(lp, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 380, 0, 0.707));

    // ---- busqueda gruesa sobre una version diezmada (x8) de los primeros 0.25 s
    const int D = 8;
    const long T = std::min<long>(n, (long)(0.25 * sr));
    std::vector<float> target;
    for (long i = 0; i + D <= T; i += D) {
        double s = 0;
        for (int k = 0; k < D; ++k) s += lp[(size_t)(i + k)];
        target.push_back((float)(s / D));
    }
    // el pico del golpe se toma como origen: el modelo empieza en el primer cruce fuerte
    KP best{50, 120, 0.02, 0.12, 0};
    double bestC = -2;
    std::vector<double> model(target.size());
    for (double fe = 34; fe <= 90; fe += 4)
        for (double add : {15.0, 35.0, 65.0, 105.0, 160.0, 230.0})
            for (double tp : {0.006, 0.010, 0.016, 0.025, 0.040, 0.065})
                for (double ta : {0.05, 0.08, 0.12, 0.18, 0.28})
                    for (int pi = 0; pi < 8; ++pi) {
                        KP p{fe, fe + add, tp, ta, pi * dsp::kPi / 4.0};
                        for (size_t i = 0; i < model.size(); ++i) {
                            const double t = (double)(i * D + D / 2) / sr;
                            model[i] = kickAmp(p, t) * std::sin(kickPhase(p, t));
                        }
                        const double c = ncc(target, model);
                        if (c > bestC) { bestC = c; best = p; }
                    }
    // ---- afinado a resolucion completa (busqueda local)
    std::vector<float> full(lp.begin(), lp.begin() + (size_t)T);
    std::vector<double> m2((size_t)T);
    auto score = [&](const KP& p) {
        for (long i = 0; i < T; ++i) { const double t = (double)i / sr; m2[(size_t)i] = kickAmp(p, t) * std::sin(kickPhase(p, t)); }
        return ncc(full, m2);
    };
    double cur = score(best);
    double st[5] = {2.0, 12.0, 0.004, 0.03, 0.25};
    for (int it = 0; it < 6; ++it) {
        for (int d = 0; d < 5; ++d)
            for (int sgn : {-1, 1}) {
                KP q = best;
                double* f[5] = {&q.fe, &q.fs, &q.tp, &q.ta, &q.ph};
                *f[d] += sgn * st[d];
                q.fe = std::max(25.0, std::min(110.0, q.fe));
                q.fs = std::max(q.fe + 5, std::min(400.0, q.fs));
                q.tp = std::max(0.002, std::min(0.12, q.tp));
                q.ta = std::max(0.03, std::min(0.6, q.ta));
                const double c = score(q);
                if (c > cur) { cur = c; best = q; }
            }
        for (double& s : st) s *= 0.6;
    }
    if (cur < 0.55) return false;  // el golpe no se parece a un bombo con barrido: se deja el original

    // ---- sintesis completa + distorsion suave segun los armonicos del original
    const long L = n;
    std::vector<float> syn((size_t)L);
    std::vector<float> lp700 = mono;
    dsp::filterZeroPhase(lp700, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 700, 0, 0.707));
    std::vector<float> base((size_t)L);
    for (long i = 0; i < L; ++i) {
        const double t = (double)i / sr;
        base[(size_t)i] = (float)(kickAmp(best, t) * std::sin(kickPhase(best, t)));
    }
    // distorsion suave: se elige la cantidad que acerca el perfil por bandas (45 Hz - 1 kHz) al del golpe real, asi la sintesis
    // lleva los armonicos del original y no solo la onda fundamental
    double bestDrive = 0, bestErr = 1e30;
    {
        AudioBuf realW;
        realW.sr = sr;
        realW.l.assign(mono.begin(), mono.begin() + (long)std::min<long>(L, (long)(0.15 * sr)));
        realW.r = realW.l;
        std::vector<float> rb, re;
        shotProfile(realW, rb, re);
        const long W = std::min<long>(L, (long)(0.15 * sr));
        for (double drive : {0.0, 0.8, 1.6, 2.4, 3.2, 4.4, 6.0, 8.0, 11.0}) {
            AudioBuf y;
            y.sr = sr;
            y.l.resize((size_t)W);
            for (long i = 0; i < W; ++i) y.l[(size_t)i] = drive > 0 ? (float)(std::tanh(drive * base[(size_t)i]) / std::tanh(drive)) : base[(size_t)i];
            y.r = y.l;
            std::vector<float> yb, ye;
            shotProfile(y, yb, ye);
            double err = 0;
            for (int j = 1; j <= 5; ++j) err += std::fabs((double)(yb[(size_t)j] - rb[(size_t)j]));   // 60 Hz - 2 kHz
            if (err < bestErr) { bestErr = err; bestDrive = drive; }
        }
    }
    for (long i = 0; i < L; ++i) syn[(size_t)i] = bestDrive > 0 ? (float)(std::tanh(bestDrive * base[(size_t)i]) / std::tanh(bestDrive)) : base[(size_t)i];
    {   // ganancia de ajuste con el original (banda grave)
        double ab = 0, aa = 0;
        for (long i = 0; i < T; ++i) { ab += (double)lp[(size_t)i] * syn[(size_t)i]; aa += (double)syn[(size_t)i] * syn[(size_t)i]; }
        const double g = std::fabs(ab / (aa + 1e-12));
        for (auto& v : syn) v = (float)(v * g);
    }
    // click: parte aguda de los primeros 6 ms de la grabacion
    std::vector<float> hp = mono;
    dsp::filterZeroPhase(hp, dsp::Biquad::design(dsp::Biquad::HighPass, sr, 400, 0, 0.707));
    {   // golpe + parte media/aguda del original (el apilado ya quita el ruido de fondo): 6 ms plenos y cola de ~35 ms
        const long C = (long)(0.006 * sr), C2 = (long)(0.040 * sr);
        for (long i = 0; i < C2 && i < L; ++i) {
            const double w = i < C ? 0.5 + 0.5 * std::cos(dsp::kPi * (double)i / C)
                                   : std::exp(-(double)(i - C) / (0.012 * sr));
            syn[(size_t)i] += hp[(size_t)i] * (float)(i < C ? w : 0.9 * w);
        }
    }
    // longitud: hasta que la envolvente cae 55 dB
    long end = L;
    {
        const float thr = (float)(0.95 * std::pow(10.0, -55.0 / 20.0));
        for (long i = L - 1; i > 0; --i) {
            const double t = (double)i / sr;
            if (kickAmp(best, t) > thr) { end = i; break; }
        }
        end = std::min(L, std::max<long>((long)(0.12 * sr), std::min(end + (long)(0.01 * sr), L)));
    }
    const long fo = std::min(end / 3, (long)(0.02 * sr));
    for (long i = 0; i < fo; ++i) syn[(size_t)(end - fo + i)] *= (float)(0.5 + 0.5 * std::cos(dsp::kPi * (double)i / fo));
    float pk = 1e-9f;
    for (long i = 0; i < end; ++i) pk = std::max(pk, std::fabs(syn[(size_t)i]));
    out.sr = sr;
    out.l.assign((size_t)end, 0.f);
    for (long i = 0; i < end; ++i) out.l[(size_t)i] = syn[(size_t)i] * (0.9f / pk);
    out.r = out.l;  // el bombo va al centro
    return true;
}


// =====================================================================================================
// Snare / clap / hi-hat: re-sintesis por "ruido con la misma forma".
// Estos sonidos son ruido filtrado con una envolvente. Se mide (1) el espectro y su caida en el tiempo del golpe
// extraido, (2) se le resta el fondo estacionario (acordes, bajo sostenido: lo que sigue sonando al final) y (3) se
// vuelve a generar ruido con esa forma. Por encima de un corte la fase es aleatoria, asi que ninguna nota (tono
// estrecho) del fondo puede sobrevivir; el cuerpo grave del snare conserva la fase original para que siga "pegando".
// =====================================================================================================
namespace {
struct Lcg {
    uint32_t s = 0x9E3779B9u;
    float next() { s = s * 1664525u + 1013904223u; return (float)((s >> 8) & 0xFFFFFF) / 16777216.f; }
};
}  // namespace

bool resynthNoise(const AudioBuf& in, AudioBuf& out, SoundType type) {
    if (type != SoundType::Snare && type != SoundType::Clap && type != SoundType::HiHat) return false;
    const int sr = in.sr;
    const long n = (long)in.size();
    if (n < (long)(0.03 * sr)) return false;
    const std::vector<float> x = in.mono();
    const int N = type == SoundType::Snare ? 512 : 256, hop = N / 4, H = N / 2;
    const long F = (n + N) / hop + 2;
    const auto win = dsp::hannWindow(N);
    dsp::FFT fft(N);
    const double binHz = (double)sr / N;
    // corte entre "fase original" (cuerpo) y "fase aleatoria" (ruido)
    const int kc = type == SoundType::Snare ? (int)std::ceil(650.0 / binHz) : 0;

    std::vector<std::vector<float>> mag((size_t)F, std::vector<float>((size_t)H + 1));
    std::vector<std::vector<float>> ph((size_t)F, std::vector<float>((size_t)H + 1));
    std::vector<dsp::cpx> buf((size_t)N);
    for (long f = 0; f < F; ++f) {
        const long s0 = f * hop - N;
        for (int i = 0; i < N; ++i) {
            const long j = s0 + i;
            buf[(size_t)i] = dsp::cpx((j >= 0 && j < n) ? x[(size_t)j] * win[(size_t)i] : 0.f, 0.f);
        }
        fft.forward(buf.data());
        for (int k = 0; k <= H; ++k) { mag[(size_t)f][(size_t)k] = std::abs(buf[(size_t)k]); ph[(size_t)f][(size_t)k] = std::arg(buf[(size_t)k]); }
    }
    // ---- fondo estacionario: mediana por banda de los cuadros de la cola (si el golpe es lo bastante largo)
    std::vector<float> floorM((size_t)H + 1, 0.f);
    if (n >= (long)(0.30 * sr)) {
        const long fa = std::max<long>(0, (long)((0.62 * n + N) / hop)), fb = std::min<long>(F, (long)((n + N) / hop));
        if (fb - fa >= 4)
            for (int k = 0; k <= H; ++k) {
                std::vector<float> v;
                for (long f = fa; f < fb; ++f) v.push_back(mag[(size_t)f][(size_t)k]);
                std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                floorM[(size_t)k] = v[v.size() / 2];
            }
    }
    for (long f = 0; f < F; ++f)
        for (int k = 0; k <= H; ++k) {
            const float m = mag[(size_t)f][(size_t)k];
            mag[(size_t)f][(size_t)k] = std::max(m - 1.0f * floorM[(size_t)k], 0.15f * m);
        }
    // ---- mediana en frecuencia (5 bins) por encima del corte: quita picos tonales sueltos
    for (long f = 0; f < F; ++f) {
        std::vector<float> row = mag[(size_t)f];
        for (int k = std::max(kc, 2); k <= H - 2; ++k) {
            float v[5] = {row[(size_t)k - 2], row[(size_t)k - 1], row[(size_t)k], row[(size_t)k + 1], row[(size_t)k + 2]};
            std::sort(v, v + 5);
            mag[(size_t)f][(size_t)k] = v[2];
        }
    }
    // ---- suavizado leve en el tiempo (reduce la rugosidad del ruido medido)
    if (type != SoundType::Clap) {
        auto cp = mag;
        for (long f = 1; f + 1 < F; ++f)
            for (int k = std::max(kc, 0); k <= H; ++k)
                mag[(size_t)f][(size_t)k] = 0.25f * cp[(size_t)f - 1][(size_t)k] + 0.5f * cp[(size_t)f][(size_t)k] + 0.25f * cp[(size_t)f + 1][(size_t)k];
    }
    // ---- sintesis (WOLA)
    Lcg rng;
    std::vector<float> y((size_t)n + 2 * N, 0.f);
    for (long f = 0; f < F; ++f) {
        for (int k = 0; k <= H; ++k) {
            const float a = (k < kc) ? ph[(size_t)f][(size_t)k] : (float)(2.0 * dsp::kPi * rng.next());
            const float m = mag[(size_t)f][(size_t)k];
            const dsp::cpx v(m * std::cos(a), m * std::sin(a));
            buf[(size_t)k] = (k == 0 || k == H) ? dsp::cpx(v.real(), 0.f) : v;
            if (k > 0 && k < H) buf[(size_t)(N - k)] = std::conj(v);
        }
        fft.inverse(buf.data());
        const long s0 = f * hop - N + N;  // desplazado N para no tener indices negativos
        for (int i = 0; i < N; ++i)
            if (s0 + i >= 0 && s0 + i < (long)y.size()) y[(size_t)(s0 + i)] += buf[(size_t)i].real() * win[(size_t)i];
    }
    std::vector<float> o((size_t)n);
    for (long i = 0; i < n; ++i) o[(size_t)i] = y[(size_t)(i + N)] / 1.5f;
    // ---- filtro de limpieza segun el tipo
    const double hpF = type == SoundType::HiHat ? 600.0 : type == SoundType::Clap ? 100.0 : 70.0;
    dsp::filterZeroPhase(o, dsp::Biquad::design(dsp::Biquad::HighPass, sr, hpF, 0, 0.707));
    // ---- longitud: hasta que la envolvente cae 50 dB, con caida suave
    const long w5 = std::max<long>(1, (long)(0.004 * sr));
    std::vector<float> env((size_t)n / w5 + 1, 0.f);
    float envMax = 1e-9f;
    for (size_t b = 0; b < env.size(); ++b) {
        double s = 0; long c = 0;
        for (long i = (long)b * w5; i < (long)(b + 1) * w5 && i < n; ++i, ++c) s += (double)o[(size_t)i] * o[(size_t)i];
        env[b] = c ? (float)std::sqrt(s / c) : 0.f;
        envMax = std::max(envMax, env[b]);
    }
    long end = n;
    for (long b = (long)env.size() - 1; b > 0; --b)
        if (env[(size_t)b] > envMax * 0.00316f) { end = std::min<long>(n, (b + 2) * w5); break; }
    {   // si tras decaer la envolvente vuelve a subir, es el siguiente golpe de la cancion: se corta ahi
        const long minB = (long)((type == SoundType::Clap ? 0.07 : type == SoundType::Snare ? 0.045 : 0.03) * sr) / w5;
        size_t pkB = 0;
        for (size_t b = 0; b < env.size(); ++b) if (env[b] >= envMax) { pkB = b; break; }
        float runMin = envMax;
        for (size_t b = pkB; b < env.size(); ++b) {
            runMin = std::min(runMin, env[b]);
            if ((long)(b - pkB) > minB && runMin < 0.35f * envMax && env[b] > 2.2f * runMin + 1e-6f) { end = std::min<long>(end, (long)b * w5); break; }
        }
    }
    end = std::max<long>(end, (long)(0.04 * sr));
    end = std::min(end, n);
    const long fo = std::min<long>(end / 3, (long)(0.015 * sr));
    for (long i = 0; i < fo; ++i) o[(size_t)(end - fo + i)] *= (float)(0.5 + 0.5 * std::cos(dsp::kPi * (double)i / fo));
    float pk = 1e-9f;
    for (long i = 0; i < end; ++i) pk = std::max(pk, std::fabs(o[(size_t)i]));
    out.sr = sr;
    out.l.assign((size_t)end, 0.f);
    for (long i = 0; i < end; ++i) out.l[(size_t)i] = o[(size_t)i] * (0.9f / pk);
    out.r = out.l;
    return true;
}

// =====================================================================================================
// Bajo: suma de armonicos de la nota detectada. Se mide la amplitud de cada armonico (h*f0) en el golpe y la
// envolvente global; todo lo que no sea armonico de la nota (melodias, ruido) desaparece.
// =====================================================================================================
bool resynthBass(const AudioBuf& in, double f0, AudioBuf& out) {
    const int sr = in.sr;
    const long n = (long)in.size();
    if (f0 < 25 || f0 > 400 || n < (long)(0.05 * sr)) return false;
    std::vector<float> x = in.mono();
    std::vector<float> xl = x;
    dsp::filterZeroPhase(xl, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 2500, 0, 0.707));
    // envolvente: |x| suavizada a 30 Hz
    std::vector<float> env((size_t)n);
    for (long i = 0; i < n; ++i) env[(size_t)i] = std::fabs(xl[(size_t)i]);
    dsp::filterZeroPhase(env, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 30, 0, 0.707));
    float emax = 1e-9f;
    for (float v : env) emax = std::max(emax, v);
    for (float& v : env) v = std::max(0.f, v) / emax;
    // espectro de la parte estable (ponderado por la envolvente), ventana larga para separar armonicos
    int NF = 1;
    while (NF < std::min<long>(n, (long)(0.5 * sr))) NF <<= 1;
    NF = std::max(NF, 4096);
    dsp::FFT fft(NF);
    std::vector<dsp::cpx> buf((size_t)NF, dsp::cpx(0, 0));
    const long L = std::min<long>(n, NF);
    for (long i = 0; i < L; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * dsp::kPi * (i + 0.5) / L);
        buf[(size_t)i] = dsp::cpx((float)(xl[(size_t)i] * w), 0.f);
    }
    fft.forward(buf.data());
    const double bh = (double)sr / NF;
    auto magAt = [&](double f) {
        const int k0 = (int)std::floor(f / bh), kk = std::max(2, (int)(0.015 * f / bh));
        double m = 0;
        for (int k = std::max(1, k0 - kk); k <= std::min(NF / 2 - 1, k0 + kk + 1); ++k) m = std::max(m, (double)std::abs(buf[(size_t)k]));
        return m;
    };
    // afina f0 (+-3 %) con la suma de los primeros armonicos
    double bf = f0, bs = -1;
    for (double r = 0.97; r <= 1.03; r += 0.0025) {
        double s = 0;
        for (int h = 1; h <= 6; ++h) s += magAt(f0 * r * h);
        if (s > bs) { bs = s; bf = f0 * r; }
    }
    std::vector<double> amp;
    double a1 = 0;
    for (int h = 1; h * bf < 0.42 * sr && h <= 24; ++h) {
        const double a = magAt(bf * h);
        amp.push_back(a);
        if (h == 1) a1 = a;
    }
    double amax = 1e-12;
    for (double a : amp) amax = std::max(amax, a);
    // un armonico solo cuenta si destaca del suelo de ruido de su zona
    std::vector<float> mm;
    for (int k = 2; k < NF / 2; k += 3) mm.push_back(std::abs(buf[(size_t)k]));
    std::nth_element(mm.begin(), mm.begin() + mm.size() / 2, mm.end());
    const double noise = mm[mm.size() / 2];
    for (size_t h = 0; h < amp.size(); ++h)
        if (amp[h] < 4.0 * noise || amp[h] < 0.02 * amax) amp[h] = 0;
    if (a1 <= 0 || amax <= 0) return false;
    // sintesis
    out.sr = sr;
    out.l.assign((size_t)n, 0.f);
    double pkv = 1e-9;
    for (long i = 0; i < n; ++i) {
        const double t = (double)i / sr;
        double v = 0;
        for (size_t h = 0; h < amp.size(); ++h)
            if (amp[h] > 0) v += (amp[h] / amax) * std::sin(2.0 * dsp::kPi * bf * (double)(h + 1) * t);
        const double e = std::min(1.0, t / 0.003) * env[(size_t)i];
        out.l[(size_t)i] = (float)(v * e);
        pkv = std::max(pkv, std::fabs(v * e));
    }
    // longitud: hasta que la envolvente cae 50 dB
    long end = n;
    for (long i = n - 1; i > 0; --i)
        if (env[(size_t)i] > 0.00316f) { end = std::min<long>(n, i + (long)(0.01 * sr)); break; }
    end = std::max<long>(end, (long)(0.08 * sr));
    end = std::min(end, n);
    const long fo = std::min<long>(end / 3, (long)(0.02 * sr));
    for (long i = 0; i < fo; ++i) out.l[(size_t)(end - fo + i)] *= (float)(0.5 + 0.5 * std::cos(dsp::kPi * (double)i / fo));
    out.l.resize((size_t)end);
    for (auto& v : out.l) v = (float)(v * 0.9 / pkv);
    out.r = out.l;
    return true;
}

}  // namespace gravity
