// Gravity engine - utilidades DSP internas (C++17, sin dependencias).
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace gravity {
namespace dsp {

constexpr double kPi = 3.14159265358979323846;
using cpx = std::complex<float>;

inline long fdiv(long a, long b) {
    long q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

inline float dbToLin(float db) { return std::pow(10.0f, db / 20.0f); }
inline float linToDb(float v) { return 20.0f * std::log10(std::max(v, 1e-12f)); }

// ---------------------------------------------------------------- FFT radix-2
class FFT {
public:
    explicit FFT(int n) : n_(n) {
        int lg = 0;
        while ((1 << lg) < n) ++lg;
        rev_.resize(n);
        for (int i = 0; i < n; ++i) {
            int r = 0;
            for (int b = 0; b < lg; ++b)
                if (i & (1 << b)) r |= 1 << (lg - 1 - b);
            rev_[i] = r;
        }
        tw_.resize(n / 2);
        for (int i = 0; i < n / 2; ++i) {
            double a = -2.0 * kPi * i / n;
            tw_[i] = cpx((float)std::cos(a), (float)std::sin(a));
        }
    }
    int size() const { return n_; }
    void forward(cpx* x) const { run(x, false); }
    void inverse(cpx* x) const {
        run(x, true);
        const float s = 1.0f / (float)n_;
        for (int i = 0; i < n_; ++i) x[i] *= s;
    }

private:
    void run(cpx* x, bool inv) const {
        for (int i = 0; i < n_; ++i) {
            int j = rev_[i];
            if (j > i) std::swap(x[i], x[j]);
        }
        for (int len = 2; len <= n_; len <<= 1) {
            const int half = len >> 1, step = n_ / len;
            for (int i = 0; i < n_; i += len) {
                for (int k = 0; k < half; ++k) {
                    cpx w = tw_[k * step];
                    if (inv) w = std::conj(w);
                    const cpx a = x[i + k], b = x[i + k + half] * w;
                    x[i + k] = a + b;
                    x[i + k + half] = a - b;
                }
            }
        }
    }
    int n_;
    std::vector<int> rev_;
    std::vector<cpx> tw_;
};

inline std::vector<float> hannWindow(int n) {  // periodica
    std::vector<float> w(n);
    for (int i = 0; i < n; ++i) w[i] = (float)(0.5 - 0.5 * std::cos(2.0 * kPi * i / n));
    return w;
}

// ------------------------------------------------------------------- Biquad
struct Biquad {
    enum Type { Bell = 0, LowShelf = 1, HighShelf = 2, HighPass = 3, LowPass = 4, Notch = 5 };
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1 = 0, z2 = 0;

    static Biquad design(int type, double fs, double f, double gainDb, double q) {
        f = std::min(std::max(f, 10.0), fs * 0.49);
        q = std::max(q, 0.1);
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPi * f / fs, cw = std::cos(w0), sw = std::sin(w0);
        const double al = sw / (2.0 * q), sA = std::sqrt(A);
        double B0, B1, B2, A0, A1, A2;
        switch (type) {
            case LowShelf:
                B0 = A * ((A + 1) - (A - 1) * cw + 2 * sA * al);
                B1 = 2 * A * ((A - 1) - (A + 1) * cw);
                B2 = A * ((A + 1) - (A - 1) * cw - 2 * sA * al);
                A0 = (A + 1) + (A - 1) * cw + 2 * sA * al;
                A1 = -2 * ((A - 1) + (A + 1) * cw);
                A2 = (A + 1) + (A - 1) * cw - 2 * sA * al;
                break;
            case HighShelf:
                B0 = A * ((A + 1) + (A - 1) * cw + 2 * sA * al);
                B1 = -2 * A * ((A - 1) + (A + 1) * cw);
                B2 = A * ((A + 1) + (A - 1) * cw - 2 * sA * al);
                A0 = (A + 1) - (A - 1) * cw + 2 * sA * al;
                A1 = 2 * ((A - 1) - (A + 1) * cw);
                A2 = (A + 1) - (A - 1) * cw - 2 * sA * al;
                break;
            case HighPass:
                B0 = (1 + cw) / 2; B1 = -(1 + cw); B2 = (1 + cw) / 2;
                A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al;
                break;
            case LowPass:
                B0 = (1 - cw) / 2; B1 = 1 - cw; B2 = (1 - cw) / 2;
                A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al;
                break;
            case Notch:
                B0 = 1; B1 = -2 * cw; B2 = 1;
                A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al;
                break;
            default:  // Bell
                B0 = 1 + al * A; B1 = -2 * cw; B2 = 1 - al * A;
                A0 = 1 + al / A; A1 = -2 * cw; A2 = 1 - al / A;
                break;
        }
        Biquad bq;
        bq.b0 = B0 / A0; bq.b1 = B1 / A0; bq.b2 = B2 / A0;
        bq.a1 = A1 / A0; bq.a2 = A2 / A0;
        return bq;
    }

    inline float process(float x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return (float)y;
    }
    void reset() { z1 = z2 = 0; }

    double magnitudeDb(double f, double fs) const {
        const double w = 2.0 * kPi * f / fs;
        const std::complex<double> e1 = std::polar(1.0, -w), e2 = std::polar(1.0, -2.0 * w);
        const std::complex<double> num = b0 + b1 * e1 + b2 * e2, den = 1.0 + a1 * e1 + a2 * e2;
        return 20.0 * std::log10(std::abs(num) / std::max(std::abs(den), 1e-12) + 1e-12);
    }
};

inline void filterForward(std::vector<float>& x, Biquad bq) {
    bq.reset();
    for (auto& v : x) v = bq.process(v);
}

// Filtrado de fase cero (adelante y atras): no mueve los transitorios.
inline void filterZeroPhase(std::vector<float>& x, Biquad bq) {
    if (x.empty()) return;
    bq.reset();
    for (auto& v : x) v = bq.process(v);
    bq.reset();
    for (size_t i = x.size(); i-- > 0;) x[i] = bq.process(x[i]);
}

// ---------------------------------------------------------------- Resampleo
// Sinc ventaneada con tabla polifasica (512 fases, interpolacion lineal).
inline std::vector<float> resample(const std::vector<float>& in, double srcSr, double dstSr) {
    if (in.empty() || srcSr == dstSr) return in;
    const double ratio = dstSr / srcSr;
    const size_t outN = (size_t)std::floor((double)in.size() * ratio);
    const double fc = std::min(1.0, ratio) * 0.97;
    const int HT = 24, P = 512;
    std::vector<float> table((size_t)(P + 1) * 2 * HT);
    for (int p = 0; p <= P; ++p) {
        const double frac = (double)p / P;
        for (int k = -HT + 1; k <= HT; ++k) {
            const double x = frac - k;  // distancia al muestreo de entrada
            const double s = (std::fabs(x) < 1e-9) ? fc : std::sin(kPi * fc * x) / (kPi * x);
            const double w = 0.5 + 0.5 * std::cos(kPi * x / HT);
            table[(size_t)p * 2 * HT + (k + HT - 1)] = (float)(s * w);
        }
    }
    std::vector<float> out(outN);
    const long n = (long)in.size();
    for (size_t i = 0; i < outN; ++i) {
        const double t = (double)i / ratio;
        const long c = (long)std::floor(t);
        const double fr = (t - c) * P;
        const int p0 = (int)fr;
        const float a = (float)(fr - p0);
        const float* t0 = &table[(size_t)p0 * 2 * HT];
        const float* t1 = &table[(size_t)(p0 + 1) * 2 * HT];
        double acc = 0;
        for (int k = -HT + 1; k <= HT; ++k) {
            const long j = c + k;
            if (j < 0 || j >= n) continue;
            const int idx = k + HT - 1;
            acc += in[(size_t)j] * (t0[idx] * (1.0f - a) + t1[idx] * a);
        }
        out[i] = (float)acc;
    }
    return out;
}

// -------------------------------------------------------------- Estadistica
inline float percentile(std::vector<float> v, double p) {
    if (v.empty()) return 0.f;
    const size_t k = (size_t)std::min<double>(v.size() - 1, std::max(0.0, p) * (v.size() - 1));
    std::nth_element(v.begin(), v.begin() + k, v.end());
    return v[k];
}

inline float rms(const float* x, size_t n) {
    if (!n) return 0.f;
    double s = 0;
    for (size_t i = 0; i < n; ++i) s += (double)x[i] * x[i];
    return (float)std::sqrt(s / n);
}

}  // namespace dsp
}  // namespace gravity
