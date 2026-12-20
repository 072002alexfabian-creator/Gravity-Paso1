// Gravity engine - separacion armonico/percusivo (HPSS, Fitzgerald 2010) por bloques.
// Esta es la separacion "clasica" del motor. La interfaz esta pensada para sustituirla o
// complementarla con un modelo neuronal (ver README, fase 2).
#include <algorithm>
#include <cmath>

#include "dsp.h"
#include "internal.h"

namespace gravity {

namespace {
constexpr int N = 2048;
constexpr int HOP = 512;
constexpr int NB = N / 2 + 1;
constexpr int CTX = 9;  // cuadros extra a cada lado para las medianas
}  // namespace

SeparatedSong separateHPSS(const AudioBuf& mix, const Progress& progress) {
    SeparatedSong S;
    S.sr = mix.sr;
    S.hop = HOP;
    const long len = (long)mix.size();
    S.perc.sr = S.harm.sr = mix.sr;
    S.perc.resize(len);
    S.harm.resize(len);
    S.nFrames = (int)(len / HOP) + 1;
    S.env.kick.assign(S.nFrames, 0.f);
    S.env.snareLow.assign(S.nFrames, 0.f);
    S.env.snareHigh.assign(S.nFrames, 0.f);
    S.env.clap.assign(S.nFrames, 0.f);
    S.env.hat.assign(S.nFrames, 0.f);

    auto binOf = [&](double f) { return std::min(NB - 1, std::max(0, (int)std::lround(f * N / mix.sr))); };
    struct Band { int a, b; std::vector<float>* dst; };
    Band bands[5] = {{binOf(35), binOf(150), &S.env.kick},
                     {binOf(150), binOf(400), &S.env.snareLow},
                     {binOf(2000), binOf(8000), &S.env.snareHigh},
                     {binOf(900), binOf(2500), &S.env.clap},
                     {binOf(7000), binOf(std::min(16000.0, mix.sr * 0.47)), &S.env.hat}};

    dsp::FFT fft(N);
    const auto win = dsp::hannWindow(N);
    const long CORE = (long)(12.0 * mix.sr) / HOP * HOP;

    std::vector<dsp::cpx> buf(N);
    for (long c0 = 0; c0 < len; c0 += CORE) {
        const long c1 = std::min(len, c0 + CORE);
        const long kLo = dsp::fdiv(c0 - N / 2, HOP) + 1;
        const long kHi = dsp::fdiv(c1 - 1 + N / 2, HOP);
        const long kA = kLo - CTX, kB = kHi + CTX;
        const long F = kB - kA + 1;

        std::vector<dsp::cpx> XL((size_t)F * NB), XR((size_t)F * NB);
        std::vector<float> mag((size_t)F * NB);
        for (long f = 0; f < F; ++f) {
            const long pos0 = (kA + f) * HOP - N / 2;
            for (int ch = 0; ch < 2; ++ch) {
                const std::vector<float>& src = ch == 0 ? mix.l : mix.r;
                for (int i = 0; i < N; ++i) {
                    const long p = pos0 + i;
                    buf[i] = dsp::cpx((p >= 0 && p < len) ? src[(size_t)p] * win[i] : 0.f, 0.f);
                }
                fft.forward(buf.data());
                dsp::cpx* dst = (ch == 0 ? XL.data() : XR.data()) + (size_t)f * NB;
                for (int b = 0; b < NB; ++b) dst[b] = buf[b];
            }
            for (int b = 0; b < NB; ++b)
                mag[(size_t)f * NB + b] = std::abs(0.5f * (XL[(size_t)f * NB + b] + XR[(size_t)f * NB + b]));
        }

        // medianas: tiempo (armonico) y frecuencia (percusivo)
        const long Fc = kHi - kLo + 1;
        std::vector<float> Mp((size_t)Fc * NB);
        std::vector<float> Hm((size_t)Fc * NB);
        float tmp[32];
        for (int b = 0; b < NB; ++b) {
            const int h = (b < 16) ? 4 : 8;  // nucleo corto en graves: el cuerpo del bombo es percusivo
            for (long f = 0; f < Fc; ++f) {
                int m = 0;
                for (int d = -h; d <= h; ++d) tmp[m++] = mag[(size_t)(f + CTX + d) * NB + b];
                std::nth_element(tmp, tmp + m / 2, tmp + m);
                Hm[(size_t)f * NB + b] = tmp[m / 2];
            }
        }
        for (long f = 0; f < Fc; ++f) {
            const float* row = &mag[(size_t)(f + CTX) * NB];
            for (int b = 0; b < NB; ++b) {
                int m = 0;
                for (int d = -8; d <= 8; ++d) {
                    const int bb = b + d;
                    if (bb >= 0 && bb < NB) tmp[m++] = row[bb];
                }
                std::nth_element(tmp, tmp + m / 2, tmp + m);
                const float P = tmp[m / 2], H = Hm[(size_t)f * NB + b];
                const float p2 = P * P, h2 = H * H;
                Mp[(size_t)f * NB + b] = p2 / (p2 + h2 + 1e-12f);
            }
        }

        // reconstruccion por solape-suma
        const long span = c1 - c0;
        std::vector<float> accP[2], accH[2], sumsq((size_t)span, 0.f);
        for (int ch = 0; ch < 2; ++ch) { accP[ch].assign((size_t)span, 0.f); accH[ch].assign((size_t)span, 0.f); }
        for (long f = 0; f < Fc; ++f) {
            const long k = kLo + f;
            const long pos0 = k * HOP - N / 2;
            for (int ch = 0; ch < 2; ++ch) {
                const dsp::cpx* X = (ch == 0 ? XL.data() : XR.data()) + (size_t)(f + CTX) * NB;
                for (int pass = 0; pass < 2; ++pass) {
                    for (int b = 0; b < NB; ++b) {
                        const float mk = Mp[(size_t)f * NB + b];
                        buf[b] = X[b] * (pass == 0 ? mk : 1.f - mk);
                    }
                    buf[0] = dsp::cpx(buf[0].real(), 0.f);
                    buf[N / 2] = dsp::cpx(buf[N / 2].real(), 0.f);
                    for (int b = 1; b < N / 2; ++b) buf[N - b] = std::conj(buf[b]);
                    fft.inverse(buf.data());
                    std::vector<float>& acc = pass == 0 ? accP[ch] : accH[ch];
                    for (int i = 0; i < N; ++i) {
                        const long p = pos0 + i - c0;
                        if (p < 0 || p >= span) continue;
                        acc[(size_t)p] += buf[i].real() * win[i];
                        if (ch == 0 && pass == 0) sumsq[(size_t)p] += win[i] * win[i];
                    }
                }
            }
            // envolventes de banda del residuo percusivo (cuadros propios de este bloque)
            if (k * HOP >= c0 && k * HOP < c1 && k >= 0 && k < S.nFrames) {
                const dsp::cpx* A = XL.data() + (size_t)(f + CTX) * NB;
                const dsp::cpx* B = XR.data() + (size_t)(f + CTX) * NB;
                for (auto& bd : bands) {
                    double e = 0;
                    for (int b = bd.a; b <= bd.b; ++b) {
                        const double m = std::abs(0.5f * (A[b] + B[b])) * Mp[(size_t)f * NB + b];
                        e += m * m;
                    }
                    (*bd.dst)[(size_t)k] = (float)e;
                }
            }
        }
        for (long p = 0; p < span; ++p) {
            const float nrm = sumsq[(size_t)p] > 1e-6f ? 1.f / sumsq[(size_t)p] : 0.f;
            S.perc.l[(size_t)(c0 + p)] = accP[0][(size_t)p] * nrm;
            S.perc.r[(size_t)(c0 + p)] = accP[1][(size_t)p] * nrm;
            S.harm.l[(size_t)(c0 + p)] = accH[0][(size_t)p] * nrm;
            S.harm.r[(size_t)(c0 + p)] = accH[1][(size_t)p] * nrm;
        }
        if (progress && !progress((float)c1 / (float)len)) {
            S.nFrames = 0;
            return S;
        }
    }
    return S;
}

}  // namespace gravity
