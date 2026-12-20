// Gravity engine - render del one-shot (clean, attack, EQ, pan, fades) y archivos WAV/MIDI.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "dsp.h"
#include "internal.h"

namespace gravity {

// ------------------------------------------------------------------ CLEAN
// Puerta espectral: resta del suelo de ruido propio del one-shot (percentil 20 por bin).
static void spectralGate(std::vector<float>& x, float amount) {
    const int N = 1024, HOPS = 256, NB = N / 2 + 1;
    const long n = (long)x.size();
    if (n < N) return;
    dsp::FFT fft(N);
    const auto win = dsp::hannWindow(N);
    const long kFirst = -(N / HOPS - 1), kLast = (n - 1) / HOPS;
    const long F = kLast - kFirst + 1;
    std::vector<dsp::cpx> spec((size_t)F * NB);
    std::vector<dsp::cpx> buf(N);
    for (long f = 0; f < F; ++f) {
        const long pos0 = (kFirst + f) * HOPS;
        for (int i = 0; i < N; ++i) {
            const long p = pos0 + i;
            buf[i] = dsp::cpx((p >= 0 && p < n) ? x[(size_t)p] * win[i] : 0.f, 0.f);
        }
        fft.forward(buf.data());
        for (int b = 0; b < NB; ++b) spec[(size_t)f * NB + b] = buf[b];
    }
    std::vector<float> floorB(NB), col((size_t)F);
    for (int b = 0; b < NB; ++b) {
        for (long f = 0; f < F; ++f) col[(size_t)f] = std::abs(spec[(size_t)f * NB + b]);
        floorB[b] = dsp::percentile(col, 0.20);
    }
    const float k = 1.0f + 5.0f * amount;
    std::vector<float> out((size_t)n, 0.f), sumsq((size_t)n, 0.f);
    for (long f = 0; f < F; ++f) {
        const long pos0 = (kFirst + f) * HOPS;
        for (int b = 0; b < NB; ++b) {
            dsp::cpx v = spec[(size_t)f * NB + b];
            const float m = std::abs(v);
            const float thr = k * floorB[b];
            const float g = m > 1e-12f ? std::max(0.f, m - thr) / m : 0.f;
            buf[b] = v * g;
        }
        buf[0] = dsp::cpx(buf[0].real(), 0.f);
        buf[N / 2] = dsp::cpx(buf[N / 2].real(), 0.f);
        for (int b = 1; b < N / 2; ++b) buf[N - b] = std::conj(buf[b]);
        fft.inverse(buf.data());
        for (int i = 0; i < N; ++i) {
            const long p = pos0 + i;
            if (p < 0 || p >= n) continue;
            out[(size_t)p] += buf[i].real() * win[i];
            sumsq[(size_t)p] += win[i] * win[i];
        }
    }
    for (long i = 0; i < n; ++i) x[(size_t)i] = sumsq[(size_t)i] > 1e-6f ? out[(size_t)i] / sumsq[(size_t)i] : 0.f;
}

// ----------------------------------------------------------------- ATTACK
static void transientBoost(std::vector<float>& x, float amount, int sr) {
    auto coef = [&](double ms) { return std::exp(-1.0 / (ms * 0.001 * sr)); };
    const double fa = coef(1.0), fr = coef(8.0), sa = coef(15.0), sr_ = coef(60.0);
    double ef = 0, es = 0;
    float peak = 1e-6f;
    for (float v : x) peak = std::max(peak, std::fabs(v));
    for (auto& v : x) {
        const double a = std::fabs(v);
        ef = a > ef ? fa * ef + (1 - fa) * a : fr * ef + (1 - fr) * a;
        es = a > es ? sa * es + (1 - sa) * a : sr_ * es + (1 - sr_) * a;
        const double d = std::max(0.0, ef - es) / (es + 0.02 * peak);
        const double g = std::min(4.0, 1.0 + amount * 1.6 * std::min(d, 1.5));
        v = (float)(v * g);
    }
}

// Cola: se busca el punto donde el golpe termino de decaer. Si despues de ese minimo la energia vuelve a subir (otra nota, un plato,
// la reverberacion de otro instrumento) se corta ahi; tambien se corta donde la cola cae 70 dB bajo el pico. Devuelve la longitud util.
// Un golpe solo puede decaer: despues del pico la envolvente no puede subir ni quedarse plana.
// Lo que sostiene el nivel (melodia, bajo, voz, ambiente) se atenua hasta la curva de decaimiento maxima.
static void enforceDecay(AudioBuf& a, float dbPerMs) {
    const size_t n = a.size();
    const size_t W = std::max<size_t>(16, (size_t)(0.0025 * a.sr));
    if (n < 6 * W || dbPerMs <= 0.f) return;
    const size_t m = n / W;
    std::vector<float> env(m);
    for (size_t k = 0; k < m; ++k) {
        double e = 0;
        for (size_t i = 0; i < W; ++i) { const float v = 0.5f * (a.l[k * W + i] + a.r[k * W + i]); e += (double)v * v; }
        env[k] = (float)std::sqrt(e / (double)W) + 1e-9f;
    }
    size_t ip = 0;
    for (size_t k = 0; k < m; ++k) if (env[k] > env[ip]) ip = k;
    std::vector<float> g(m, 1.f);
    float runMin = env[ip];
    const double wMs = 1000.0 * (double)W / a.sr;
    for (size_t k = ip + 1; k < m; ++k) {
        runMin = std::min(runMin, env[k]);
        const double allowedDb = -(double)dbPerMs * wMs * (double)(k - ip);
        const float allowed = env[ip] * (float)std::pow(10.0, allowedDb / 20.0);
        const float target = std::min(runMin, allowed);
        g[k] = std::min(1.f, target / env[k]);
    }
    // ganancia suavizada entre centros de ventana (sin saltos audibles)
    for (size_t i = 0; i < n; ++i) {
        const double pos = ((double)i - 0.5 * W) / (double)W;
        const size_t k0 = (size_t)std::max(0.0, std::floor(pos));
        const size_t k1 = std::min(m - 1, k0 + 1);
        const float f = (float)std::max(0.0, std::min(1.0, pos - (double)k0));
        const float gg = g[std::min(m - 1, k0)] * (1.f - f) + g[k1] * f;
        a.l[i] *= gg;
        a.r[i] *= gg;
    }
}

// Limpieza espectral propia de cada sonido: quita la banda donde ese sonido no tiene energia y suele colarse el resto de la cancion.
static void soundFilter(AudioBuf& a, int type) {
    if (type < 0 || type > 3 || a.empty()) return;
    auto zp = [&](std::vector<float>& x, int kind, double f) {
        const auto bq = dsp::Biquad::design(kind, a.sr, f, 0.0, 0.7071);
        dsp::filterZeroPhase(x, bq);
        dsp::filterZeroPhase(x, bq);   // 4o orden
    };
    for (auto* ch : {&a.l, &a.r}) {
        if (type == 0) {   // kick: el cuerpo es grave; pasado el clic inicial (6-30 ms) se filtra todo lo que pase de ~500 Hz
            std::vector<float> lp = *ch;
            zp(lp, dsp::Biquad::LowPass, 500.0);
            const size_t t0 = (size_t)(0.006 * a.sr), t1 = std::max(t0 + 1, (size_t)(0.030 * a.sr));
            for (size_t i = 0; i < ch->size(); ++i) {
                const float w = i <= t0 ? 1.f : (i >= t1 ? 0.f : 1.f - (float)(i - t0) / (float)(t1 - t0));
                (*ch)[i] = w * (*ch)[i] + (1.f - w) * lp[i];
            }
            zp(*ch, dsp::Biquad::HighPass, 25.0);
        } else if (type == 1) {
            zp(*ch, dsp::Biquad::HighPass, 90.0);
        } else if (type == 2) {
            zp(*ch, dsp::Biquad::HighPass, 450.0);
        } else {
            zp(*ch, dsp::Biquad::HighPass, 3000.0);
        }
    }
}

static size_t tailLength(const AudioBuf& a) {
    const size_t n = a.size();
    const size_t W = std::max<size_t>(32, (size_t)(0.005 * a.sr));
    if (n < 8 * W) return n;
    std::vector<float> env;
    for (size_t i = 0; i + W <= n; i += W) {
        double e = 0;
        for (size_t k = 0; k < W; ++k) { const float v = 0.5f * (a.l[i + k] + a.r[i + k]); e += (double)v * v; }
        env.push_back((float)(10.0 * std::log10(e / (double)W + 1e-14)));
    }
    size_t ip = 0;
    for (size_t k = 0; k < env.size(); ++k) if (env[k] > env[ip]) ip = k;
    const float pk = env[ip];
    float runMin = 1e9f;
    size_t minAt = ip, cut = env.size();
    for (size_t k = ip + 1; k < env.size(); ++k) {
        if (env[k] < runMin) { runMin = env[k]; minAt = k; }
        const float rel = runMin - pk;                  // profundidad alcanzada, en dB bajo el pico
        if (rel < -25.f && env[k] > runMin + 8.f) { cut = minAt; break; }   // volvio a subir: es otro sonido
        if (env[k] - pk < -70.f) { cut = k; break; }    // silencio digital: fin natural
    }
    const size_t len = std::min(n, (cut + 1) * W);
    return std::max<size_t>(len, std::min(n, (size_t)(0.03 * a.sr)));
}

void restoreBody(AudioBuf& proc, const AudioBuf& dry, int soundType) {
    double fLo = 0, fHi = 0;
    float strength = 1.f;   // cuanto del original vuelve a la banda
    if (soundType == 0) { fLo = 0; fHi = 160; }
    else if (soundType == 1) { fLo = 120; fHi = 450; }
    else if (soundType == 2) { fLo = 700; fHi = 3500; strength = 0.6f; }   // clap: el cuerpo es la banda media; vuelve en parte para no devolver el ruido
    else return;
    const size_t n = std::min(proc.size(), dry.size());
    if (n < 64) return;
    auto band = [&](const std::vector<float>& src) {
        std::vector<float> hi(src.begin(), src.begin() + (long)n);
        auto lp = [&](std::vector<float>& x, double f) {
            const auto bq = dsp::Biquad::design(dsp::Biquad::LowPass, dry.sr, f, 0.0, 0.7071);
            dsp::filterZeroPhase(x, bq);
            dsp::filterZeroPhase(x, bq);   // 4o orden
        };
        lp(hi, fHi);
        if (fLo > 0) {
            std::vector<float> lo(src.begin(), src.begin() + (long)n);
            lp(lo, fLo);
            for (size_t i = 0; i < n; ++i) hi[i] -= lo[i];
        }
        return hi;
    };
    for (int ch = 0; ch < 2; ++ch) {
        std::vector<float>& p = ch == 0 ? proc.l : proc.r;
        const std::vector<float>& d = ch == 0 ? dry.l : dry.r;
        const std::vector<float> bp = band(p), bd = band(d);
        for (size_t i = 0; i < n; ++i) p[i] += strength * (bd[i] - bp[i]);
    }
}

AudioBuf renderShot(const AudioBuf& base, const ShotParams& p) {
    AudioBuf o = base;
    size_t n = o.size();
    if (!n) return o;
    if (o.r.size() != n) o.r = o.l;
    // validacion de buffers: muestras NaN/Inf a cero y sin componente continua
    for (auto* ch : {&o.l, &o.r}) {
        double mean = 0;
        for (auto& v : *ch) { if (!std::isfinite(v)) v = 0.f; mean += v; }
        mean /= (double)n;
        for (auto& v : *ch) v = (float)(v - mean);
    }
    soundFilter(o, p.soundType);
    if (p.tailClean) {
        enforceDecay(o, p.soundType == 0 ? p.maxDecayDbPerMs * 0.4f : p.maxDecayDbPerMs);   // el bombo puede sostener mas su cuerpo grave
        size_t len = tailLength(o);
        if (len < n) {   // el final tambien cae en un cruce por cero (hasta 2 ms antes)
            const size_t back = std::min<size_t>(len, (size_t)(0.002 * o.sr));
            for (size_t k = 0; k < back; ++k) {
                const size_t j = len - 1 - k;
                const float a0 = 0.5f * (o.l[j] + o.r[j]), a1 = 0.5f * (o.l[j + 1 < n ? j + 1 : j] + o.r[j + 1 < n ? j + 1 : j]);
                if ((a0 <= 0.f && a1 >= 0.f) || (a0 >= 0.f && a1 <= 0.f)) { len = j + 1; break; }
            }
            o.l.resize(len); o.r.resize(len);
        }
        n = o.size();
    }

    if (p.clean > 0.001f) {
        spectralGate(o.l, p.clean);
        spectralGate(o.r, p.clean);
    }
    if (p.attack > 0.001f) {
        transientBoost(o.l, p.attack, o.sr);
        transientBoost(o.r, p.attack, o.sr);
    }
    // EQ (hasta 8 bandas)
    const size_t nb = std::min<size_t>(8, p.eq.size());
    for (size_t i = 0; i < nb; ++i) {
        const EqBand& b = p.eq[i];
        if ((b.type == 0 || b.type == 1 || b.type == 2) && std::fabs(b.gainDb) < 0.05f) continue;
        dsp::Biquad bq = dsp::Biquad::design(b.type, o.sr, b.freq, b.gainDb, b.q);
        dsp::filterForward(o.l, bq);
        dsp::filterForward(o.r, bq);
    }
    applyLowEnd(o, p.low);   // Sub Layer, 40 Hz y clipper (despues del EQ; puede alargar el buffer)
    n = o.size();
    // PAN (potencia constante, centro = ganancia 1)
    {
        const double th = std::min(1.0, std::max(0.0, (double)p.pan)) * dsp::kPi / 2.0;
        const float gl = (float)(std::cos(th) * std::sqrt(2.0)), gr = (float)(std::sin(th) * std::sqrt(2.0));
        for (size_t i = 0; i < n; ++i) { o.l[i] *= gl; o.r[i] *= gr; }
    }
    // inicio sin clic: si el primer tramo no empieza en silencio, el corte se mueve al cruce por cero mas cercano (maximo 1.5 ms)
    size_t off = 0;
    if (p.zeroCross) {
        const size_t lim = std::min<size_t>(n / 4, (size_t)(0.0015 * o.sr));
        float pk = 1e-9f;
        for (size_t i = 0; i < std::min<size_t>(n, (size_t)(0.02 * o.sr)); ++i) pk = std::max(pk, std::fabs(0.5f * (o.l[i] + o.r[i])));
        if (std::fabs(0.5f * (o.l[0] + o.r[0])) > 0.02f * pk) {
            for (size_t i = 1; i < lim; ++i) {
                const float a0 = 0.5f * (o.l[i - 1] + o.r[i - 1]), a1 = 0.5f * (o.l[i] + o.r[i]);
                if ((a0 <= 0.f && a1 > 0.f) || (a0 >= 0.f && a1 < 0.f)) { off = i; break; }
            }
        }
        if (off > 0) {
            o.l.erase(o.l.begin(), o.l.begin() + (long)off);
            o.r.erase(o.r.begin(), o.r.begin() + (long)off);
        }
    }
    const size_t m = o.size();
    // FADES con curvatura ajustable (+ micro-fade de 1.5 ms contra clics)
    {
        const float cv = std::min(1.f, std::max(0.f, p.fadeCurve));
        auto shape = [&](double x) {   // x en 0..1 -> ganancia: mezcla entre recta, seno y curva exponencial
            const double lin = x, sine = std::sin(dsp::kPi / 2.0 * x), expo = (std::exp(3.0 * x) - 1.0) / (std::exp(3.0) - 1.0);
            return cv <= 0.5f ? lin + (sine - lin) * (cv / 0.5) : sine + (expo - sine) * ((cv - 0.5) / 0.5);
        };
        const long micro = std::max<long>(16, (long)(0.0015 * o.sr));
        const long fi = std::max<long>(micro, (long)std::lround(std::min(0.5f, std::max(0.f, p.fadeIn)) * m));
        const long fo = std::max<long>(128, (long)std::lround(std::min(1.0f, std::max(0.f, p.fadeOut)) * m));
        for (long i = 0; i < std::min<long>(fi, (long)m); ++i) {
            const float g = (float)shape((double)i / fi);
            o.l[(size_t)i] *= g; o.r[(size_t)i] *= g;
        }
        for (long i = 0; i < std::min<long>(fo, (long)m); ++i) {
            const size_t idx = m - 1 - (size_t)i;
            const float g = (float)shape((double)i / fo);
            o.l[idx] *= g; o.r[idx] *= g;
        }
    }
    if (p.normalize) {
        float pk = 1e-9f;
        for (size_t i = 0; i < m; ++i) pk = std::max(pk, std::max(std::fabs(o.l[i]), std::fabs(o.r[i])));
        const float g = (float)std::pow(10.0, (double)p.normDb / 20.0) / pk;
        for (size_t i = 0; i < m; ++i) { o.l[i] *= g; o.r[i] *= g; }
    }
    return o;
}

// -------------------------------------------------------------------- WAV
static void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back((uint8_t)(x >> (8 * i))); }
static void put16(std::vector<uint8_t>& v, uint16_t x) { v.push_back((uint8_t)x); v.push_back((uint8_t)(x >> 8)); }

bool writeWav24(const std::string& path, const AudioBuf& a) {
    if (a.empty()) return false;
    const uint32_t n = (uint32_t)a.size(), dataBytes = n * 2 * 3;
    std::vector<uint8_t> v;
    v.reserve(44 + dataBytes);
    v.insert(v.end(), {'R', 'I', 'F', 'F'});
    put32(v, 36 + dataBytes);
    v.insert(v.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(v, 16); put16(v, 1); put16(v, 2);
    put32(v, (uint32_t)a.sr); put32(v, (uint32_t)a.sr * 2 * 3);
    put16(v, 6); put16(v, 24);
    v.insert(v.end(), {'d', 'a', 't', 'a'});
    put32(v, dataBytes);
    auto s24 = [&](float x) {
        const double c = std::min(1.0, std::max(-1.0, (double)x));
        int32_t q = (int32_t)std::lround(c * 8388607.0);
        v.push_back((uint8_t)(q & 0xFF)); v.push_back((uint8_t)((q >> 8) & 0xFF)); v.push_back((uint8_t)((q >> 16) & 0xFF));
    };
    for (uint32_t i = 0; i < n; ++i) { s24(a.l[i]); s24(i < a.r.size() ? a.r[i] : a.l[i]); }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write((const char*)v.data(), (std::streamsize)v.size());
    return (bool)f;
}

bool readWav(const std::string& path, AudioBuf& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) != 0) return false;
    auto u16 = [&](size_t o) { return (uint16_t)(d[o] | (d[o + 1] << 8)); };
    auto u32 = [&](size_t o) { return (uint32_t)(d[o] | (d[o + 1] << 8) | (d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24)); };
    size_t pos = 12;
    int fmt = 0, ch = 0, bits = 0, sr = 0;
    while (pos + 8 <= d.size()) {
        const uint32_t sz = u32(pos + 4);
        if (std::memcmp(&d[pos], "fmt ", 4) == 0) {
            fmt = u16(pos + 8); ch = u16(pos + 10); sr = (int)u32(pos + 12); bits = u16(pos + 22);
        } else if (std::memcmp(&d[pos], "data", 4) == 0) {
            if (ch < 1 || ch > 2) return false;
            const size_t bytes = std::min<size_t>(sz, d.size() - pos - 8), bps = bits / 8;
            const size_t n = bytes / (bps * ch);
            out.sr = sr; out.resize(n);
            const uint8_t* p = &d[pos + 8];
            for (size_t i = 0; i < n; ++i)
                for (int c = 0; c < ch; ++c) {
                    const uint8_t* q = p + (i * ch + c) * bps;
                    float v = 0;
                    if (fmt == 3 && bits == 32) { float t; std::memcpy(&t, q, 4); v = t; }
                    else if (bits == 16) v = (int16_t)(q[0] | (q[1] << 8)) / 32768.f;
                    else if (bits == 24) { int32_t t = (q[0] << 8) | (q[1] << 16) | ((int32_t)q[2] << 24); v = (t >> 8) / 8388608.f; }
                    else if (bits == 32) { int32_t t = (int32_t)(q[0] | (q[1] << 8) | (q[2] << 16) | ((uint32_t)q[3] << 24)); v = t / 2147483648.f; }
                    else return false;
                    (c == 0 ? out.l : out.r)[i] = v;
                    if (ch == 1) out.r[i] = v;
                }
            return true;
        }
        pos += 8 + sz + (sz & 1);
    }
    return false;
}

// ------------------------------------------------------------------- MIDI
static void vlq(std::vector<uint8_t>& v, uint32_t x) {
    uint8_t b[5]; int n = 0;
    b[n++] = x & 0x7F;
    while (x >>= 7) b[n++] = (uint8_t)((x & 0x7F) | 0x80);
    while (n--) v.push_back(b[n]);
}

bool writeMidi(const std::string& path, const std::vector<Note>& notes, int bars, double bpm, const std::string& name) {
    const int PPQ = 480, STEP = PPQ / 4;
    struct Ev { uint32_t tick; int order; uint8_t a, b, c; };
    std::vector<Ev> ev;
    for (const auto& nt : notes) {
        const uint32_t on = (uint32_t)(nt.step * STEP);
        const uint32_t off = on + (uint32_t)std::max(1, nt.len) * STEP - 6;
        ev.push_back({on, 1, 0x90, (uint8_t)std::min(127, std::max(0, nt.pitch)), (uint8_t)std::min(127, std::max(1, nt.vel))});
        ev.push_back({off, 0, 0x80, (uint8_t)std::min(127, std::max(0, nt.pitch)), 0});
    }
    std::sort(ev.begin(), ev.end(), [](const Ev& x, const Ev& y) { return x.tick != y.tick ? x.tick < y.tick : x.order < y.order; });
    std::vector<uint8_t> t;
    t.push_back(0x00); t.push_back(0xFF); t.push_back(0x03);
    t.push_back((uint8_t)name.size());
    t.insert(t.end(), name.begin(), name.end());
    const uint32_t us = (uint32_t)std::lround(60000000.0 / std::max(20.0, bpm));
    t.insert(t.end(), {0x00, 0xFF, 0x51, 0x03, (uint8_t)(us >> 16), (uint8_t)(us >> 8), (uint8_t)us});
    t.insert(t.end(), {0x00, 0xFF, 0x58, 0x04, 0x04, 0x02, 0x18, 0x08});
    uint32_t last = 0;
    for (const auto& e : ev) {
        vlq(t, e.tick - last);
        last = e.tick;
        t.push_back(e.a); t.push_back(e.b); t.push_back(e.c);
    }
    const uint32_t endTick = std::max<uint32_t>(last, (uint32_t)(std::max(1, bars) * 4 * PPQ));
    vlq(t, endTick - last);
    t.insert(t.end(), {0xFF, 0x2F, 0x00});

    std::vector<uint8_t> f = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, (uint8_t)(PPQ >> 8), (uint8_t)(PPQ & 0xFF),
                              'M', 'T', 'r', 'k'};
    const uint32_t L = (uint32_t)t.size();
    f.insert(f.end(), {(uint8_t)(L >> 24), (uint8_t)(L >> 16), (uint8_t)(L >> 8), (uint8_t)L});
    f.insert(f.end(), t.begin(), t.end());
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    if (!o) return false;
    o.write((const char*)f.data(), (std::streamsize)f.size());
    return (bool)o;
}

bool writeMidiMulti(const std::string& path, const std::vector<MidiTrack>& tracks, int bars, double bpm) {
    const int PPQ = 480, STEP = PPQ / 4;
    auto trackBytes = [&](const MidiTrack* tr, bool conductor) {
        std::vector<uint8_t> t;
        const std::string nm = conductor ? std::string("Gravity") : tr->name;
        t.push_back(0x00); t.push_back(0xFF); t.push_back(0x03);
        t.push_back((uint8_t)std::min<size_t>(nm.size(), 100));
        t.insert(t.end(), nm.begin(), nm.begin() + std::min<size_t>(nm.size(), 100));
        uint32_t last = 0;
        if (conductor) {
            const uint32_t us = (uint32_t)std::lround(60000000.0 / std::max(20.0, bpm));
            t.insert(t.end(), {0x00, 0xFF, 0x51, 0x03, (uint8_t)(us >> 16), (uint8_t)(us >> 8), (uint8_t)us});
            t.insert(t.end(), {0x00, 0xFF, 0x58, 0x04, 0x04, 0x02, 0x18, 0x08});
        } else {
            struct Ev { uint32_t tick; int order; uint8_t a, b, c; };
            std::vector<Ev> ev;
            const uint8_t ch = (uint8_t)(tr->channel & 15);
            for (const auto& nt : tr->notes) {
                const uint32_t on = (uint32_t)(nt.step * STEP);
                const uint32_t off = on + (uint32_t)std::max(1, nt.len) * STEP - 6;
                const uint8_t p = (uint8_t)std::min(127, std::max(0, nt.pitch));
                ev.push_back({on, 1, (uint8_t)(0x90 | ch), p, (uint8_t)std::min(127, std::max(1, nt.vel))});
                ev.push_back({off, 0, (uint8_t)(0x80 | ch), p, 0});
            }
            std::sort(ev.begin(), ev.end(), [](const Ev& x, const Ev& y) { return x.tick != y.tick ? x.tick < y.tick : x.order < y.order; });
            for (const auto& e : ev) {
                vlq(t, e.tick - last);
                last = e.tick;
                t.push_back(e.a); t.push_back(e.b); t.push_back(e.c);
            }
        }
        const uint32_t endTick = std::max<uint32_t>(last, (uint32_t)(std::max(1, bars) * 4 * PPQ));
        vlq(t, endTick - last);
        t.insert(t.end(), {0xFF, 0x2F, 0x00});
        std::vector<uint8_t> chunk = {'M', 'T', 'r', 'k'};
        const uint32_t L = (uint32_t)t.size();
        chunk.insert(chunk.end(), {(uint8_t)(L >> 24), (uint8_t)(L >> 16), (uint8_t)(L >> 8), (uint8_t)L});
        chunk.insert(chunk.end(), t.begin(), t.end());
        return chunk;
    };
    const uint16_t n = (uint16_t)(tracks.size() + 1);
    std::vector<uint8_t> f = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, (uint8_t)(n >> 8), (uint8_t)(n & 0xFF), (uint8_t)(PPQ >> 8), (uint8_t)(PPQ & 0xFF)};
    auto c0 = trackBytes(nullptr, true);
    f.insert(f.end(), c0.begin(), c0.end());
    for (const auto& tr : tracks) {
        auto c = trackBytes(&tr, false);
        f.insert(f.end(), c.begin(), c.end());
    }
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    if (!o) return false;
    o.write((const char*)f.data(), (std::streamsize)f.size());
    return (bool)o;
}

}  // namespace gravity

namespace gravity {
ShotDiag diagnoseShot(const AudioBuf& b) {
    ShotDiag d;
    const size_t n = b.size();
    if (n == 0) return d;
    d.durMs = 1000.0 * (double)n / std::max(1, b.sr);
    float pk = 0.f;
    std::vector<float> m(n);
    for (size_t i = 0; i < n; ++i) {
        const float l = b.l[i], r = i < b.r.size() ? b.r[i] : l;
        if (!std::isfinite(l) || !std::isfinite(r)) { ++d.nonFinite; m[i] = 0.f; continue; }
        pk = std::max(pk, std::max(std::fabs(l), std::fabs(r)));
        if (std::fabs(l) >= 1.f || std::fabs(r) >= 1.f) ++d.overOne;
        m[i] = 0.5f * (l + r);
    }
    d.peakDb = pk > 1e-9f ? 20.0 * std::log10((double)pk) : -200.0;
    d.first = b.l[0];
    d.last = b.l[n - 1];
    d.startsAtZero = std::fabs(d.first) < 0.002f;
    d.endsAtZero = std::fabs(d.last) < 0.002f;
    // energia por banda con una FFT unica (relleno a potencia de dos)
    size_t N = 1024;
    while (N < n) N <<= 1;
    std::vector<dsp::cpx> x(N, dsp::cpx(0.f, 0.f));
    for (size_t i = 0; i < n; ++i) x[i] = dsp::cpx(m[i], 0.f);
    dsp::FFT fft((int)N);
    fft.forward(x.data());
    double eLow = 0, eMid = 0;
    const double hz = (double)b.sr / (double)N;
    for (size_t k = 1; k < N / 2; ++k) {
        const double f = (double)k * hz, p = std::norm(x[k]);
        if (f >= 20 && f < 120) eLow += p;
        else if (f >= 300 && f < 3000) eMid += p;
    }
    // RMS equivalente en el dominio del tiempo (Parseval): sqrt(2*E / N / n)
    auto toDb = [&](double e) { const double rms = std::sqrt(2.0 * e / (double)N / (double)n); return rms > 1e-12 ? 20.0 * std::log10(rms) : -200.0; };
    d.rmsLowDb = toDb(eLow);
    d.rmsMidDb = toDb(eMid);
    return d;
}
}  // namespace gravity
