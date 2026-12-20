// Gravity engine - tempo, tonalidad y preparacion de la cancion.
#include <cmath>
#include <numeric>

#include "dsp.h"
#include "internal.h"

namespace gravity {

static const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

std::string keyName(const SongInfo& s) {
    return std::string(kNames[((s.keyRoot % 12) + 12) % 12]) + (s.minor ? " MENOR" : " MAYOR");
}

std::string noteName(int midi) {
    if (midi < 0) return "?";
    return std::string(kNames[midi % 12]) + std::to_string(midi / 12 - 1);
}

// --------------------------------------------------------- envolvente de onsets
std::vector<float> onsetEnvelope(const std::vector<float>& mono, int sr, int& hop, int& fftSize) {
    const int N = 1024;
    hop = 256;
    fftSize = N;
    if (mono.size() < (size_t)N * 2) return {};
    const int nFr = (int)((mono.size() - N) / hop) + 1;
    const int NB = N / 2 + 1;
    const int nBands = 32;
    // bordes de banda logaritmicos 40 Hz .. 12 kHz
    std::vector<int> edge(nBands + 1);
    const double fLo = 40.0, fHi = std::min(12000.0, sr * 0.45);
    for (int b = 0; b <= nBands; ++b) {
        const double f = fLo * std::pow(fHi / fLo, (double)b / nBands);
        edge[b] = std::min(NB - 1, std::max(1, (int)std::round(f * N / sr)));
        if (b > 0 && edge[b] <= edge[b - 1]) edge[b] = std::min(NB - 1, edge[b - 1] + 1);
    }
    dsp::FFT fft(N);
    const auto win = dsp::hannWindow(N);
    std::vector<dsp::cpx> buf(N);
    std::vector<float> prev(nBands, 0.f), cur(nBands);
    std::vector<float> env(nFr, 0.f);
    for (int i = 0; i < nFr; ++i) {
        const float* x = &mono[(size_t)i * hop];
        for (int n = 0; n < N; ++n) buf[n] = dsp::cpx(x[n] * win[n], 0.f);
        fft.forward(buf.data());
        for (int b = 0; b < nBands; ++b) {
            double e = 0;
            for (int k = edge[b]; k < std::max(edge[b + 1], edge[b] + 1); ++k) e += std::norm(buf[k]);
            cur[b] = (float)std::log10(1.0 + 100.0 * std::sqrt(e) / N);
        }
        float flux = 0;
        if (i > 0)
            for (int b = 0; b < nBands; ++b) flux += std::max(0.f, cur[b] - prev[b]);
        env[i] = flux;
        prev = cur;
    }
    // quitar media local (0.4 s) y normalizar
    const int w = std::max(3, (int)(0.4 * sr / hop));
    std::vector<float> out(nFr);
    double run = 0;
    std::vector<double> cs(nFr + 1, 0.0);
    for (int i = 0; i < nFr; ++i) cs[i + 1] = cs[i] + env[i];
    for (int i = 0; i < nFr; ++i) {
        const int a = std::max(0, i - w), b = std::min(nFr, i + w + 1);
        run = (cs[b] - cs[a]) / (b - a);
        out[i] = std::max(0.f, env[i] - (float)run);
    }
    double s2 = 0;
    for (float v : out) s2 += (double)v * v;
    const float sd = (float)std::sqrt(s2 / std::max(1, nFr)) + 1e-9f;
    for (auto& v : out) v /= sd;
    return out;
}

static inline float interp(const std::vector<float>& v, double t) {
    if (t < 0 || t >= (double)v.size() - 1) return 0.f;
    const size_t i = (size_t)t;
    const float f = (float)(t - i);
    return v[i] * (1.f - f) + v[i + 1] * f;
}

// ----------------------------------------------------------------------- tempo
TempoResult estimateTempo(const std::vector<float>& env, int sr, int hop, int fftSize) {
    TempoResult R;
    const int n = (int)env.size();
    if (n < 200) return R;
    const double fr = (double)sr / hop;
    // autocorrelacion hasta 3 * lag(55 bpm)
    const int maxLag = std::min(n / 2, (int)std::ceil(fr * 60.0 / 55.0 * 3.2));
    std::vector<float> ac(maxLag + 2, 0.f);
    for (int lag = 0; lag <= maxLag; ++lag) {
        double s = 0;
        for (int i = 0; i + lag < n; ++i) s += (double)env[i] * env[i + lag];
        ac[lag] = (float)(s / (n - lag));
    }
    const float ac0 = std::max(ac[0], 1e-9f);
    double bestScore = -1, bestBpm = 120;
    double sumScore = 0;
    int cnt = 0;
    for (double bpm = 55.0; bpm <= 215.0; bpm += 0.25) {
        const double lag = fr * 60.0 / bpm;
        double s = 0;
        const double wts[3] = {1.0, 0.5, 0.33};
        for (int m = 1; m <= 3; ++m) {
            const double t = lag * m;
            if (t >= maxLag) break;
            s += wts[m - 1] * interp(ac, t);
        }
        const double prior = std::exp(-0.5 * std::pow(std::log2(bpm / 120.0) / 1.0, 2.0));
        s *= prior;
        sumScore += s;
        ++cnt;
        if (s > bestScore) { bestScore = s; bestBpm = bpm; }
    }
    // refinar con peine de pulsos sobre la envolvente
    double bestComb = -1, refBpm = bestBpm, refPhase = 0;
    for (double bpm = bestBpm * 0.985; bpm <= bestBpm * 1.015; bpm += 0.02) {
        const double P = fr * 60.0 / bpm;
        for (double ph = 0; ph < P; ph += 0.5) {
            double s = 0;
            int c = 0;
            for (double t = ph; t < n - 1; t += P) { s += interp(env, t); ++c; }
            if (c < 4) continue;
            s /= c;
            if (s > bestComb) { bestComb = s; refBpm = bpm; refPhase = ph; }
        }
    }
    R.bpm = refBpm;
    const double P = fr * 60.0 / refBpm;
    // tiempo de cada cuadro: centro de la ventana
    const double frameTo = (double)hop / sr, centre = (double)fftSize / 2.0 / sr;
    R.gridOffset = refPhase * frameTo + centre;
    // el primer pulso debe quedar dentro del primer periodo
    const double period = 60.0 / refBpm;
    R.gridOffset = std::fmod(R.gridOffset, period);
    // fase de compas: el pulso (0..3) con mas energia de ataque
    double acc[4] = {0, 0, 0, 0};
    int j = 0;
    for (double t = refPhase; t < n - 1; t += P, ++j) acc[j % 4] += interp(env, t);
    int bp = 0;
    for (int b = 1; b < 4; ++b)
        if (acc[b] > acc[bp] * 1.05) bp = b;
    // pulsos descartados al envolver el offset
    const int dropped = (int)std::floor((refPhase * frameTo + centre) / period);
    R.barPhase = (((bp - dropped) % 4) + 4) % 4;
    // confianza: autocorrelacion normalizada en el lag elegido
    const double lagBest = fr * 60.0 / refBpm;
    R.confidence = std::min(1.0, std::max(0.0, (double)interp(ac, lagBest) / ac0 * 2.0));
    return R;
}

// ------------------------------------------------------------------ tonalidad
void estimateKey(const std::vector<float>& mono, int sr, SongInfo& info) {
    const int N = 8192, hop = 4096;
    if (mono.size() < (size_t)N * 2) return;
    dsp::FFT fft(N);
    const auto win = dsp::hannWindow(N);
    std::vector<dsp::cpx> buf(N);
    double chroma[12] = {0};
    const int kLo = std::max(1, (int)std::ceil(55.0 * N / sr));
    const int kHi = std::min(N / 2 - 1, (int)std::floor(2000.0 * N / sr));
    const int nFr = (int)((mono.size() - N) / hop) + 1;
    for (int i = 0; i < nFr; ++i) {
        const float* x = &mono[(size_t)i * hop];
        for (int n = 0; n < N; ++n) buf[n] = dsp::cpx(x[n] * win[n], 0.f);
        fft.forward(buf.data());
        for (int k = kLo; k <= kHi; ++k) {
            const double f = (double)k * sr / N;
            const double midi = 69.0 + 12.0 * std::log2(f / 440.0);
            const int pc = (((int)std::lround(midi)) % 12 + 12) % 12;
            const double dist = std::fabs(midi - std::round(midi));
            if (dist > 0.35) continue;  // descarta bins entre dos notas
            chroma[pc] += std::pow((double)std::abs(buf[k]), 0.7);
        }
    }
    static const double maj[12] = {6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
    static const double mnr[12] = {6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};
    auto corr = [&](const double* prof, int root) {
        double mc = 0, mp = 0;
        for (int i = 0; i < 12; ++i) { mc += chroma[i]; mp += prof[i]; }
        mc /= 12; mp /= 12;
        double num = 0, dc = 0, dp = 0;
        for (int i = 0; i < 12; ++i) {
            const double c = chroma[(i + root) % 12] - mc, p = prof[i] - mp;
            num += c * p; dc += c * c; dp += p * p;
        }
        return num / (std::sqrt(dc * dp) + 1e-12);
    };
    double best = -2;
    for (int root = 0; root < 12; ++root) {
        const double a = corr(maj, root), b = corr(mnr, root);
        if (a > best) { best = a; info.keyRoot = root; info.minor = false; }
        if (b > best) { best = b; info.keyRoot = root; info.minor = true; }
    }
    info.keyConfidence = best;
}

// --------------------------------------------------------------------- cancion
bool analyzeSong(const AudioBuf& input, Quality q, Song& out, Progress cb, std::string& error) {
    out = Song();
    if (input.size() < (size_t)input.sr * 3) {
        error = "La cancion es demasiado corta (minimo 3 segundos).";
        return false;
    }
    auto report = [&](float v) { return !cb || cb(v); };
    if (!report(0.01f)) { error = "Cancelado."; return false; }

    const auto mono = input.mono();
    int hop = 0, fftN = 0;
    const auto env = onsetEnvelope(mono, input.sr, hop, fftN);
    const TempoResult tr = estimateTempo(env, input.sr, hop, fftN);
    if (tr.bpm <= 0) { error = "No se pudo detectar el tempo."; return false; }
    if (!report(0.06f)) { error = "Cancelado."; return false; }

    // region mas activa
    const double maxSec = (q == Quality::Max) ? 420.0 : 150.0;   // casi siempre se analiza la cancion completa
    size_t startSample = 0, lenSamples = input.size();
    if (input.seconds() > maxSec + 1.0) {
        const int W = (int)(maxSec * input.sr / hop);
        std::vector<double> cs(env.size() + 1, 0.0);
        for (size_t i = 0; i < env.size(); ++i) cs[i + 1] = cs[i] + env[i];
        double best = -1;
        int bi = 0;
        for (int i = 0; i + W <= (int)env.size(); i += 8) {
            const double s = cs[i + W] - cs[i];
            if (s > best) { best = s; bi = i; }
        }
        startSample = (size_t)bi * hop;
        lenSamples = std::min(input.size() - startSample, (size_t)(maxSec * input.sr));
    }
    out.fullMono = mono;
    out.regionStart = (double)startSample / input.sr;
    out.mix.sr = input.sr;
    out.mix.l.assign(input.l.begin() + startSample, input.l.begin() + startSample + lenSamples);
    out.mix.r.assign(input.r.begin() + startSample, input.r.begin() + startSample + lenSamples);

    // tempo y rejilla relativos a la region
    SongInfo& si = out.info;
    si.bpm = tr.bpm;
    si.tempoConfidence = tr.confidence;
    const double period = 60.0 / tr.bpm;
    const double firstBeatGlobal = tr.gridOffset;  // dentro de [0, period)
    // numero de pulsos entre el primer pulso global y el inicio de la region
    const long m = (long)std::ceil((out.regionStart - firstBeatGlobal) / period - 1e-9);
    const long mm = std::max(0L, m);
    double off = firstBeatGlobal + mm * period - out.regionStart;
    off = std::fmod(std::fmod(off, period) + period, period);
    si.gridOffset = off;
    si.barPhase = (int)((((long)tr.barPhase - mm) % 4 + 4) % 4);

    if (!report(0.10f)) { error = "Cancelado."; return false; }

    Progress sub = [&](float v) { return report(0.10f + 0.90f * v); };
    out.sep = separateHPSS(out.mix, sub);
    if (out.sep.nFrames == 0) { error = "Cancelado."; return false; }
    estimateKey(out.sep.harm.mono(), out.sep.sr, si);          // tonalidad sobre la parte armonica
    si.barPhase = estimateBarPhase(out.sep, si);                // inicio de compas con la parte percusiva
    out.ready = true;
    return true;
}

bool makeDrumsSong(const Song& base, const AudioBuf& drumsSeg, double segStart, Song& out, Progress cb) {
    if (!base.ready || drumsSeg.empty()) return false;
    out = base;
    const long a = (long)std::llround((base.regionStart - segStart) * drumsSeg.sr);
    const long len = std::min<long>((long)base.mix.size(), (long)drumsSeg.size() - a);
    if (a < 0 || len < (long)(4 * drumsSeg.sr)) return false;
    out.mix.sr = drumsSeg.sr;
    out.mix.l.assign(drumsSeg.l.begin() + a, drumsSeg.l.begin() + a + len);
    out.mix.r.assign(drumsSeg.r.begin() + a, drumsSeg.r.begin() + a + len);
    out.sep = separateHPSS(out.mix, cb ? cb : Progress());
    if (out.sep.nFrames == 0) return false;
    out.info.barPhase = estimateBarPhase(out.sep, out.info);
    out.drumsOnly = true;
    out.ready = true;
    return true;
}

}  // namespace gravity
