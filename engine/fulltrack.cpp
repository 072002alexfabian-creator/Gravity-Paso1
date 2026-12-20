#include "fulltrack.h"
#include "dsp.h"

#include <algorithm>
#include <cmath>

namespace gravity {

std::vector<Tile> planTiles(double total, double core, double overlap) {
    std::vector<Tile> out;
    if (total <= 0) return out;
    core = std::max(1.0, core);
    double a = 0;
    while (a < total - 1.0e-6) {
        Tile t;
        t.own0 = a;
        t.own1 = std::min(total, a + core);
        if (total - t.own1 < 1.5) t.own1 = total;   // un resto corto se une al ultimo bloque
        t.t0 = std::max(0.0, t.own0 - overlap);
        t.t1 = std::min(total, t.own1 + overlap);
        t.index = (int)out.size();
        out.push_back(t);
        a = t.own1;
    }
    return out;
}

AudioBuf sliceTile(const AudioBuf& song, const Tile& tile) {
    AudioBuf seg;
    seg.sr = song.sr;
    const size_t a = std::min(song.l.size(), (size_t)(tile.t0 * song.sr));
    const size_t b = std::min(song.l.size(), (size_t)std::ceil(tile.t1 * song.sr));
    if (b > a) {
        seg.l.assign(song.l.begin() + (long)a, song.l.begin() + (long)b);
        seg.r.assign(song.r.begin() + (long)a, song.r.begin() + (long)b);
    }
    return seg;
}

AudioBuf maskFromMix(const AudioBuf& mix, const AudioBuf& stem) {
    const size_t n = std::min(mix.l.size(), stem.l.size());
    AudioBuf out;
    out.sr = mix.sr;
    out.l.assign(n, 0.f);
    out.r.assign(n, 0.f);
    constexpr int N = 2048, H = 512, B = N / 2 + 1;
    if (n < (size_t)N) return stem;
    static const dsp::FFT fft(N);
    std::vector<float> win(N);
    for (int i = 0; i < N; ++i) win[i] = 0.5f - 0.5f * std::cos(2.0 * dsp::kPi * i / N);
    for (int ch = 0; ch < 2; ++ch) {
        const std::vector<float>& x = ch == 0 ? mix.l : mix.r;
        const std::vector<float>& s = ch == 0 ? stem.l : stem.r;
        std::vector<float>& o = ch == 0 ? out.l : out.r;
        std::vector<dsp::cpx> X(N), S(N);
        std::vector<float> m(B);
        for (size_t p = 0; p + N <= n + H; p += H) {
            for (int i = 0; i < N; ++i) {
                const size_t k = p + (size_t)i;
                const float w = win[i];
                X[i] = dsp::cpx(k < n ? x[k] * w : 0.f, 0.f);
                S[i] = dsp::cpx(k < n ? s[k] * w : 0.f, 0.f);
            }
            fft.forward(X.data());
            fft.forward(S.data());
            for (int b = 0; b < B; ++b) m[b] = std::min(1.f, std::abs(S[b]) / (std::abs(X[b]) + 1e-9f));
            for (int b = 0; b < B; ++b) {   // suavizado en frecuencia: sin "burbujeo" entre bins vecinos
                const float a = m[b > 0 ? b - 1 : b], c = m[b + 1 < B ? b + 1 : b];
                X[b] *= 0.25f * a + 0.5f * m[b] + 0.25f * c;
                if (b > 0 && b < N / 2) X[N - b] = std::conj(X[b]);
            }
            X[0] = dsp::cpx(X[0].real(), 0.f);
            X[N / 2] = dsp::cpx(X[N / 2].real(), 0.f);
            fft.inverse(X.data());
            for (int i = 0; i < N; ++i) {
                const size_t k = p + (size_t)i;
                if (k < n) o[k] += X[i].real() * 0.5f;   // Hann con salto N/4 suma 2
            }
        }
    }
    return out;
}

std::vector<DrumHit> analyzeTile(const AudioBuf& stem, const Tile& tile) {
    std::vector<DrumHit> all = analyzeDrumHits(stem, tile.t0);
    std::vector<DrumHit> own;
    for (auto& h : all)
        if (h.type >= 0 && h.type <= 2 && h.clean >= kMinCleanliness && !h.shot.empty() && h.timeSec >= tile.own0 && h.timeSec < tile.own1)
            own.push_back(std::move(h));
    return own;
}

// ------------------------------------------------------------------ tempo
TempoInfo estimateTempo(const std::vector<float>& env, double fps) {
    TempoInfo out;
    const size_t n = env.size();
    if (n < (size_t)(fps * 8.0) || fps <= 0) return out;   // menos de 8 s: no hay base para un pulso fiable

    // fuerza de ataque: lo que sube por encima de la media local (1 s)
    std::vector<double> e(n, 0.0);
    const int hw = std::max(1, (int)(fps * 0.5));
    std::vector<double> cs(n + 1, 0.0);
    for (size_t i = 0; i < n; ++i) cs[i + 1] = cs[i] + env[i];
    for (size_t i = 0; i < n; ++i) {
        const size_t a = i > (size_t)hw ? i - (size_t)hw : 0, b = std::min(n, i + (size_t)hw + 1);
        const double m = (cs[b] - cs[a]) / (double)(b - a);
        e[i] = std::max(0.0, env[i] - m);
    }
    // autocorrelacion hasta 3 s
    const size_t maxLag = std::min(n / 4, (size_t)(fps * 3.0) + 2);
    std::vector<double> ac(maxLag + 1, 0.0);
    for (size_t l = 1; l <= maxLag; ++l) {
        double s = 0;
        for (size_t i = 0; i + l < n; ++i) s += e[i] * e[i + l];
        ac[l] = s / (double)(n - l);
    }
    auto acAt = [&](double lagFrames) {
        if (lagFrames < 1.0 || lagFrames >= (double)maxLag) return 0.0;
        const size_t l0 = (size_t)lagFrames;
        const double fr = lagFrames - (double)l0;
        return (1.0 - fr) * ac[l0] + fr * ac[l0 + 1];
    };
    // Para cada tempo candidato se mira cuanto "encaja" la musica en su rejilla de corcheas: la autocorrelacion en
    // los multiplos de media negra (m * T/2, m = 1..8) es alta cuando los golpes caen sobre esa rejilla y baja si no.
    // (Mirar solo el periodo T confunde el pulso con figuras de 3 corcheas, muy comunes en trap / hip hop.)
    std::vector<double> sc, bpms;
    for (double bpm = 60.0; bpm <= 200.0 + 1e-9; bpm += 0.5) {
        const double halfBeat = fps * 30.0 / bpm;   // media negra en cuadros
        double s = 0;
        int cnt = 0;
        for (int m = 1; m <= 8 && m * halfBeat < (double)maxLag - 1.0; ++m, ++cnt) s += acAt(m * halfBeat);
        if (cnt < 4) { sc.push_back(0); bpms.push_back(bpm); continue; }
        const double w = std::exp(-0.5 * std::pow(std::log2(bpm / 110.0) / 0.9, 2.0));   // preferencia suave por tempos habituales
        sc.push_back(s / cnt * w);
        bpms.push_back(bpm);
    }
    size_t bi = 0;
    double mean = 0;
    for (size_t i = 0; i < sc.size(); ++i) { mean += sc[i]; if (sc[i] > sc[bi]) bi = i; }
    mean /= (double)sc.size();
    if (sc[bi] <= 0 || mean <= 0) return out;
    // ambiguedad de octava: si el doble de tempo explica la musica casi igual de bien, se prefiere el doble
    // (si queda por encima de 160 BPM, mas abajo se pliega otra vez)
    for (size_t j = 0; j < bpms.size(); ++j)
        if (std::fabs(bpms[j] - 2.0 * bpms[bi]) < 0.26 && sc[j] >= 0.9 * sc[bi]) { bi = j; break; }
    double bpm = bpms[bi];
    while (bpm < 70.0) bpm *= 2.0;
    while (bpm > 160.0) bpm /= 2.0;
    out.bpm = bpm;
    out.confidence = std::min(1.0, std::max(0.0, (sc[bi] / mean - 1.0) / 1.5));
    return out;
}

// ------------------------------------------------------------------ HitPool
HitPool::HitPool(int n) : tiles_((size_t)std::max(0, n)) {}

void HitPool::trim(bool ai) {
    // llamado con mu_ tomado
    for (int type = 0; type < 3; ++type) {
        std::vector<DrumHit*> v;
        for (auto& t : tiles_) {
            Layer& l = ai ? t.ai : t.classic;
            for (auto& h : l.hits)
                if (h.type == type && !h.shot.empty()) v.push_back(&h);
        }
        if ((int)v.size() <= kKeepShotsPerType) continue;
        std::sort(v.begin(), v.end(), [](const DrumHit* a, const DrumHit* b) { return a->clean > b->clean; });
        for (size_t i = (size_t)kKeepShotsPerType; i < v.size(); ++i) v[i]->shot = AudioBuf();   // libera la memoria
    }
}

void HitPool::setTile(int tile, std::vector<DrumHit> hits, bool ai) {
    std::lock_guard<std::mutex> lk(mu_);
    if (tile < 0 || tile >= (int)tiles_.size()) return;
    Layer& l = ai ? tiles_[(size_t)tile].ai : tiles_[(size_t)tile].classic;
    l.hits = std::move(hits);
    l.done = true;
    trim(ai);
}

void HitPool::dropAi() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& t : tiles_) {
        t.ai.done = false;
        t.ai.hits.clear();
        t.ai.hits.shrink_to_fit();
    }
}

int HitPool::tilesDone() const {
    std::lock_guard<std::mutex> lk(mu_);
    int n = 0;
    for (const auto& t : tiles_) n += (t.classic.done || t.ai.done) ? 1 : 0;
    return n;
}

int HitPool::tilesAi() const {
    std::lock_guard<std::mutex> lk(mu_);
    int n = 0;
    for (const auto& t : tiles_) n += t.ai.done ? 1 : 0;
    return n;
}

int HitPool::found(int type) const {
    std::lock_guard<std::mutex> lk(mu_);
    int n = 0;
    const bool aiOnly = aiOnlyLocked();
    for (const auto& t : tiles_)
        if (const Layer* l = active(t, aiOnly))
            for (const auto& h : l->hits) if (h.type == type) ++n;
    return n;
}

std::vector<DrumHit> HitPool::best(int type, int n) const {
    std::vector<DrumHit> all;
    {
        std::lock_guard<std::mutex> lk(mu_);
        const bool aiOnly = aiOnlyLocked();
        for (const auto& t : tiles_)
            if (const Layer* l = active(t, aiOnly))
                for (const auto& h : l->hits)
                    if (h.type == type && !h.shot.empty()) all.push_back(h);
    }
    return pickBest(all, (SoundType)type, n, nullptr);
}

}  // namespace gravity
