// Modulos de graves del one-shot: Sub Layer, refuerzo de 40 Hz y clipper suave. DSP sin asignaciones en el hilo de audio:
// todo se calcula al renderizar el golpe (hilo de trabajo), nunca dentro de processBlock.
#include <algorithm>
#include <cmath>
#include "dsp.h"
#include "gravity_engine.h"

namespace gravity {
namespace {

float peakOf(const AudioBuf& a) {
    float pk = 0.f;
    for (size_t i = 0; i < a.size(); ++i) pk = std::max(pk, std::max(std::fabs(a.l[i]), std::fabs(a.r.empty() ? 0.f : a.r[i])));
    return pk;
}

// Sub Layer: seno (o morfing a armonicos impares) con caida exponencial, nacido en el transitorio del golpe.
void subLayer(AudioBuf& a, const LowEndParams& p) {
    const double sr = (double)a.sr;
    const float f = std::min(120.f, std::max(30.f, p.subFreq));
    const float mix = std::min(1.f, std::max(0.f, p.subMix));
    const float decMs = std::min(1500.f, std::max(60.f, p.subDecayMs));
    const size_t n = a.size();
    const float pk = peakOf(a);
    if (n < 64 || pk < 1e-6f) return;

    // inicio del transitorio (primera muestra por encima del 10 % del pico) y polaridad del primer lobulo grave
    size_t t0 = 0;
    for (size_t i = 0; i < n; ++i) if (std::fabs(0.5f * (a.l[i] + a.r[i])) > 0.1f * pk) { t0 = i; break; }
    std::vector<float> low(n);
    for (size_t i = 0; i < n; ++i) low[i] = 0.5f * (a.l[i] + a.r[i]);
    dsp::filterZeroPhase(low, dsp::Biquad::design(dsp::Biquad::LowPass, sr, 120.0, 0.0, 0.7071));
    const std::vector<float> lowOrig = low;   // graves del golpe antes del pasa-altos
    // el original cede su region sub-grave al sub: se resta 'mix' x (pasa-bajos de fase cero por debajo de ~0.65 f). Fase cero = no desplaza la fase del golpe,
    // asi la alineacion calculada arriba sigue valiendo.
    if (p.phaseAuto) {
        const auto lp = dsp::Biquad::design(dsp::Biquad::LowPass, sr, (double)f * 0.65, 0.0, 0.7071);
        for (auto* ch : {&a.l, &a.r}) {
            std::vector<float> l = *ch;
            dsp::filterZeroPhase(l, lp);
            for (size_t i = 0; i < n; ++i) (*ch)[i] -= mix * l[i];
        }
    }

    // el buffer se alarga si el sub dura mas que el golpe (maximo 1.6 s)
    const size_t need = std::min((size_t)(1.6 * sr), t0 + (size_t)(decMs * 0.001 * sr * 1.05));
    if (need > a.l.size()) { a.l.resize(need, 0.f); a.r.resize(need, 0.f); }
    const size_t N = a.l.size();

    const float w = std::min(1.f, std::max(0.f, p.wtPos));
    const double k = 1.0 + 7.0 * (double)w;
    const double tk = std::tanh(k);
    const double dphi = 2.0 * dsp::kPi * (double)f / sr;
    const size_t fadeIn = std::max<size_t>(8, (size_t)(0.001 * sr));
    // sub con amplitud 1 en un buffer aparte. Fase inicial: se prueban 8 fases y se elige la que mas se parece a los graves del golpe
    // en sus primeros 80 ms (correlacion maxima = suma constructiva). Sin 'fase auto' siempre empieza en 0.
    const size_t w0 = t0, w1 = std::min(n, t0 + (size_t)(0.08 * sr));
    auto gen = [&](double phi0, std::vector<float>& out) {
        out.assign(N, 0.f);
        double phi = phi0;
        for (size_t i = t0; i < N; ++i) {
            const double t = (double)(i - t0) / sr;
            const double env = std::pow(10.0, -3.0 * t / (decMs * 0.001));
            const double s = std::sin(phi);
            const double y = (1.0 - (double)w) * s + (double)w * (std::tanh(k * s) / tk);
            float g = (float)env;
            if (i - t0 < fadeIn) g *= (float)(i - t0) / (float)fadeIn;
            out[i] = g * (float)y;
            phi += dphi;
            if (phi > 2.0 * dsp::kPi) phi -= 2.0 * dsp::kPi;
        }
    };
    std::vector<float> sub, trial;
    gen(0.0, sub);
    if (p.phaseAuto) {
        double bestDot = -1e30;
        for (int q = 0; q < 8; ++q) {
            gen(q * dsp::kPi / 4.0, trial);
            double d = 0;
            for (size_t i = w0; i < w1; ++i) d += (double)trial[i] * lowOrig[i];
            if (d > bestDot) { bestDot = d; sub = trial; }
        }
    }
    // nivel: en los primeros 80 ms, el sub tiene mix x 1.6 veces el RMS grave del golpe original (compensa lo que quita el pasa-altos)
    double eLow = 0, eSub = 0;
    for (size_t i = w0; i < w1; ++i) { eLow += (double)lowOrig[i] * lowOrig[i]; eSub += (double)sub[i] * sub[i]; }
    float amp = eSub > 1e-12 ? (float)(mix * 1.6 * std::sqrt(eLow / eSub)) : 0.f;
    amp = std::min(amp, 1.5f * pk);   // nunca mas que 1.5 veces el pico del golpe
    for (size_t i = t0; i < N; ++i) {
        const float v = amp * sub[i];
        a.l[i] += v;
        a.r[i] += v;
    }
}

// Clipper suave con sobremuestreo x4 (sin aliasing). 'Clip' = cuanto se empuja la senal; 'Ceiling' = pico final.
void clipper(AudioBuf& a, const LowEndParams& p) {
    const float pk = peakOf(a);
    if (a.size() < 16 || pk < 1e-6f) return;
    const double sr = (double)a.sr;
    const double drive = 1.0 + 9.0 * (double)std::min(1.f, std::max(0.f, p.clip));
    const float ceil = (float)std::pow(10.0, (double)std::min(0.f, std::max(-12.f, p.ceilingDb)) / 20.0);
    const size_t n = a.size();
    const int OS = 4;
    for (auto* ch : {&a.l, &a.r}) {
        for (auto& v : *ch) v /= pk;
        std::vector<float> up = dsp::resample(*ch, sr, sr * OS);
        for (size_t i = 0; i < up.size(); ++i) {
            double d = drive;
            if (p.drumMode) {   // el ataque (primeros ~3 ms) se empuja menos: conserva el golpe
                const double t = (double)i / (sr * OS);
                const double r = std::min(1.0, std::max(0.0, (t - 0.001) / 0.003));
                d = 1.0 + (drive - 1.0) * (0.35 + 0.65 * r * r * (3.0 - 2.0 * r));
            }
            up[i] = (float)(std::tanh(d * (double)up[i]) / std::tanh(d));
        }
        std::vector<float> dn = dsp::resample(up, sr * OS, sr);
        dn.resize(n, 0.f);
        *ch = std::move(dn);
    }
    const float np = peakOf(a);
    if (np > 1e-9f) {
        const float g = ceil / np;
        for (auto* ch : {&a.l, &a.r}) for (auto& v : *ch) v *= g;
    }
}

}  // namespace

void applyLowEnd(AudioBuf& a, const LowEndParams& p) {
    if (a.empty() || !p.any()) return;
    if (a.r.size() != a.l.size()) a.r = a.l;
    if (p.boostOn && p.boostGainDb > 0.01f) {   // campana de fase minima (igual que el EQ del plugin): sin pre-eco
        const auto bq = dsp::Biquad::design(dsp::Biquad::Bell, (double)a.sr, (double)std::max(20.f, p.boostFreq), (double)std::min(12.f, p.boostGainDb), (double)std::min(4.f, std::max(0.3f, p.boostQ)));
        dsp::filterForward(a.l, bq);
        dsp::filterForward(a.r, bq);
    }
    if (p.subMix > 0.001f) subLayer(a, p);
    if (p.clip > 0.001f) clipper(a, p);
    for (auto* ch : {&a.l, &a.r}) for (auto& v : *ch) if (!std::isfinite(v)) v = 0.f;
}

}  // namespace gravity
