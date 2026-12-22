#include "fulltrack.h"
#include "dsp.h"

#include <algorithm>
#include <array>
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
            {   // grave (bins 1..7 = 20-150 Hz): si en este instante el golpe domina el grave de la mezcla (no es el bajo), pasa el grave ORIGINAL entero
                double eS = 0, eX = 0;
                for (int b = 1; b <= 7; ++b) { eS += std::norm(S[b]); eX += std::norm(X[b]); }
                if (eX > 1e-12 && eS / eX > 0.5) for (int b = 0; b <= 8; ++b) m[b] = 1.f;
            }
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

// Fraccion de energia en 6 bandas (30-90, 90-180, 180-400, 400-1500, 1500-5000, 5000-16000 Hz) de los primeros 70 ms del golpe.
static std::array<float, 6> signatureOf(const AudioBuf& shot) {
    std::array<float, 6> out{};
    constexpr int N = 4096;
    const size_t len = std::min<size_t>(shot.size(), (size_t)(0.070 * shot.sr));
    if (len < 256) return out;
    static const dsp::FFT fft(N);
    std::vector<dsp::cpx> X(N);
    for (int i = 0; i < N; ++i) {
        float v = 0.f;
        if ((size_t)i < len) {
            const float w = 0.5f - 0.5f * std::cos(2.0 * dsp::kPi * i / (double)len);
            v = 0.5f * (shot.l[(size_t)i] + shot.r[(size_t)i]) * w;
        }
        X[i] = dsp::cpx(v, 0.f);
    }
    fft.forward(X.data());
    static const double edges[7] = {30, 90, 180, 400, 1500, 5000, 16000};
    double tot = 1e-18, e[6] = {0, 0, 0, 0, 0, 0};
    for (int b = 1; b < N / 2; ++b) {
        const double f = (double)b * shot.sr / N;
        if (f < edges[0] || f >= edges[6]) continue;
        const double p = std::norm(X[b]);
        tot += p;
        for (int k = 0; k < 6; ++k) if (f < edges[k + 1]) { e[k] += p; break; }
    }
    for (int k = 0; k < 6; ++k) out[k] = (float)(e[k] / tot);
    return out;
}

// Cuanto SOSTIENE el golpe despues de su ataque: potencia media entre 100-250 ms y entre 150-300 ms respecto a la de los primeros 40 ms.
// Un kick, un snare o un clap limpios caen rapido; si despues sigue habiendo energia (shaker, hi-hat abierto, platillo, otra nota, otro golpe)
// el sonido no es un one-shot limpio. Devuelve 1 si decae bien y 0 si sostiene demasiado (umbrales medidos en canciones reales).
static float decayFactor(const AudioBuf& shot, int type) {
    const double sr = (double)shot.sr;
    const size_t a1 = (size_t)(0.040 * sr);
    if (shot.size() < (size_t)(0.120 * sr)) return 1.f;
    auto power = [&](double t0, double t1) {
        const size_t i0 = (size_t)(t0 * sr), i1 = std::min(shot.size(), (size_t)(t1 * sr));
        if (i1 < i0 + (size_t)(0.020 * sr)) return 0.0;
        double e = 0;
        for (size_t i = i0; i < i1; ++i) { const double v = 0.5 * (shot.l[i] + shot.r[i]); e += v * v; }
        return e / (double)(i1 - i0);
    };
    double e0 = 1e-12;
    for (size_t i = 0; i < a1; ++i) { const double v = 0.5 * (shot.l[i] + shot.r[i]); e0 += v * v; }
    e0 /= (double)a1;
    const double r = std::max(power(0.100, 0.250), power(0.150, 0.300)) / e0;
    const double lo = type == 2 ? 0.08 : (type == 0 ? 0.06 : 0.03), width = type == 2 ? 0.06 : (type == 0 ? 0.05 : 0.027);
    return std::max(0.f, std::min(1.f, (float)((lo - r) / width)));
}

AudioBuf rescueLowEnd(const AudioBuf& perc, const AudioBuf& mix) {
    AudioBuf out = perc;
    const size_t n = std::min(perc.l.size(), mix.l.size());
    if (n < 8192) return out;
    const double sr = (double)perc.sr;
    std::vector<float> lpl(mix.l.begin(), mix.l.begin() + (long)n), lpr(mix.r.begin(), mix.r.begin() + (long)n);
    const auto bq = dsp::Biquad::design(dsp::Biquad::LowPass, perc.sr, 150.0, 0.0, 0.7071);
    for (auto* v : {&lpl, &lpr}) { dsp::filterZeroPhase(*v, bq); dsp::filterZeroPhase(*v, bq); }
    // envolvente de la banda grave: seguidor de picos (ataque instantaneo, caida lenta de 60 ms). No depende de la fase de la onda, asi que un
    // tono grave sostenido (bajo, 808) da una envolvente casi plana y NO se confunde con ataques; un bombo nuevo la sube de golpe.
    const size_t H = 32;
    const size_t nf = n / H;
    std::vector<float> db(nf);
    {
        const float rel = (float)std::exp(-1.0 / (0.060 * sr));
        float env = 0.f;
        for (size_t f = 0; f < nf; ++f) {
            float peak = 0.f;
            for (size_t i = f * H; i < (f + 1) * H; ++i) {
                const float v = std::fabs(0.5f * (lpl[i] + lpr[i]));
                env = std::max(v, env * rel);
                peak = env;
            }
            db[f] = 20.0f * std::log10(peak + 1e-9f);
        }
    }
    const int lag = std::max(1, (int)(0.012 * sr / H));         // la subida se mide en 12 ms
    const int nb = std::max(1, (int)(0.012 * sr / H));          // vecindario del maximo local
    std::vector<float> flux(nf, 0.f);
    for (size_t f = (size_t)lag; f < nf; ++f) flux[f] = std::max(0.f, db[f] - db[f - (size_t)lag]);
    std::vector<size_t> onsets;
    for (size_t f = (size_t)nb; f + (size_t)nb < nf; ++f) {
        if (flux[f] < 5.0f || db[f] < -48.f) continue;           // subida >= 5 dB y que sea una senal real, no silencio
        bool mx = true;
        for (int d = -nb; d <= nb && mx; ++d) if (flux[(size_t)((long)f + d)] > flux[f]) mx = false;
        if (!mx) continue;
        const size_t pos = f * H;
        if (!onsets.empty() && pos - onsets.back() < (size_t)(0.080 * sr)) continue;
        onsets.push_back(pos);
    }
    const size_t pre = (size_t)(0.008 * sr), hold = (size_t)(0.060 * sr), fall = (size_t)(0.160 * sr);
    for (size_t o : onsets) {
        const size_t a = o > pre ? o - pre : 0, b = std::min(n, o + hold + fall);
        for (size_t i = a; i < b; ++i) {
            float g = 1.f;
            if (i < o) g = 1.f - (float)(o - i) / (float)pre;                                  // subida de 8 ms
            else if (i > o + hold) g = 1.f - (float)(i - o - hold) / (float)fall;              // cola
            out.l[i] += g * lpl[i];
            out.r[i] += g * lpr[i];
        }
    }
    return out;
}

std::vector<DrumHit> analyzeTile(const AudioBuf& stem, const Tile& tile, const AudioBuf* mix) {
    std::vector<DrumHit> all = analyzeDrumHits(stem, tile.t0);
    std::vector<float> mixLow, stemLow, mixMono, stemMono;
    const bool usePurity = mix != nullptr && mix->l.size() >= 4096 && stem.l.size() >= 4096;
    const size_t n = usePurity ? std::min(mix->l.size(), stem.l.size()) : 0;
    if (usePurity) {
        mixMono.resize(n); stemMono.resize(n);
        for (size_t i = 0; i < n; ++i) {
            mixMono[i] = 0.5f * (mix->l[i] + mix->r[i]);
            stemMono[i] = 0.5f * (stem.l[i] + stem.r[i]);
        }
        mixLow = mixMono; stemLow = stemMono;
        const auto bq = dsp::Biquad::design(dsp::Biquad::LowPass, stem.sr, 150.0, 0.0, 0.7071);
        for (auto* v : {&mixLow, &stemLow}) { dsp::filterZeroPhase(*v, bq); dsp::filterZeroPhase(*v, bq); }
    }
    auto energy = [&](const std::vector<float>& v, size_t a0, size_t a1) { double e = 0; for (size_t i = a0; i < a1; ++i) e += (double)v[i] * v[i]; return e; };
    auto sat = [](float x) { return std::max(0.f, std::min(1.f, x)); };
    std::vector<DrumHit> own;
    for (auto& h : all) {
        if (!(h.type >= 0 && h.type <= 2 && !h.shot.empty() && h.timeSec >= tile.own0 && h.timeSec < tile.own1)) continue;
        if (usePurity) {
            const size_t s0 = (size_t)std::max(0.0, (h.timeSec - tile.t0) * stem.sr);
            const size_t s1 = std::min(n, s0 + (size_t)(0.080 * stem.sr));
            if (s1 > s0 + 64) {
                const double rAll = energy(stemMono, s0, s1) / (energy(mixMono, s0, s1) + 1e-12);
                if (rAll < 0.01) continue;   // el stem percusivo es < 1 % de la mezcla (-20 dB): es residuo del separador (un bajo sostenido, un tono), no un golpe
                float pur = sat((float)rAll / 0.40f);   // >= 40 % de la energia de la mezcla = el golpe suena casi solo
                if (h.type == 0) {   // kick: lo que importa es que el GRAVE de la mezcla sea del kick y no del bajo
                    const double rLow = energy(stemLow, s0, s1) / (energy(mixLow, s0, s1) + 1e-12);
                    pur = 0.6f * sat((float)rLow / 0.45f) + 0.4f * pur;
                }
                h.purity = pur;
                h.clean = sat(0.50f * h.clean + 0.50f * pur);   // la pureza decide la mitad de la puntuacion
                h.clean *= 0.6f + 0.4f * h.fit[h.type];          // un golpe que apenas parece de su tipo (p. ej. una nota de bajo) no gana solo por pureza
            }
        }
        h.clean *= 0.55f + 0.45f * decayFactor(h.shot, h.type);
        if (h.type != 0) h.clean *= 0.7f + 0.3f * sat(std::min(1.f, (float)h.shot.seconds() / 0.14f));   // un clap o snare cortado a los 60 ms (lo pisa el siguiente golpe) es un chasquido, no un one-shot   // lo que sigue sonando despues del golpe no es un one-shot limpio
        if (h.clean >= (usePurity ? 0.25f : kMinCleanliness)) own.push_back(std::move(h));
    }
    return own;
}

std::vector<DrumHit> analyzeTileClassic(const AudioBuf& perc, const Tile& tile, const AudioBuf& mix) {
    std::vector<DrumHit> a = analyzeTile(perc, tile, &mix);
    std::vector<DrumHit> b = analyzeTile(rescueLowEnd(perc, mix), tile, &mix);
    for (auto& k : b) {
        if (k.type != 0) continue;
        bool skip = false;
        for (auto& h : a) {
            const double dt = std::abs(h.timeSec - k.timeSec);
            if (dt > 0.045) continue;
            if (h.type == 0) {                      // mismo kick: se queda el mas limpio
                if (k.clean > h.clean) h = k;
                skip = true;
            } else if (h.type == 1 || h.type == 2) skip = true;   // coincide con un snare/clap: no se toca
            if (skip) break;
        }
        if (!skip) a.push_back(std::move(k));
    }
    std::sort(a.begin(), a.end(), [](const DrumHit& x, const DrumHit& y) { return x.timeSec < y.timeSec; });
    return a;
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
    const bool aiOnly = aiOnlyLocked(type);
    for (const auto& t : tiles_)
        if (const Layer* l = active(t, aiOnly))
            for (const auto& h : l->hits) if (h.type == type) ++n;
    return n;
}

// Consolidacion (tecnica publica de promediado coherente): en una cancion hecha con samples el mismo kick/snare/clap se repite decenas de
// veces identico, y lo que suena encima (voz, bajo, hi-hat, reverb de otra nota) cambia en cada golpe. Se buscan los golpes que SUENAN IGUAL
// que el elegido (firma espectral parecida y forma de onda casi identica tras alinear), se alinean al milisegundo y se toma, muestra a muestra,
// la MEDIANA: lo que se repite se queda, lo que no se repite desaparece. Si no hay al menos 3 golpes realmente iguales, se devuelve el golpe tal cual.
static int consolidateInto(DrumHit& pick, const std::vector<DrumHit>& all) {
#ifdef GRAVITY_NO_MERGE
    (void)pick; (void)all; return 1;   // solo para pruebas A/B
#endif
    const AudioBuf& P = pick.shot;
    const size_t n = P.size();
    const double sr = (double)P.sr;
    const size_t A = std::min(n, (size_t)(0.080 * sr));   // tramo para alinear y comparar: primeros 80 ms
    if (A < 1024 || n == 0) return 1;
    const int maxLag = (int)(0.004 * sr);
    std::vector<float> pm(n);
    for (size_t i = 0; i < n; ++i) pm[i] = 0.5f * (P.l[i] + P.r[i]);
    double pe = 1e-12; for (size_t i = 0; i < A; ++i) pe += (double)pm[i] * pm[i];
    const auto sp = signatureOf(P);

    struct Mem { const DrumHit* h; int lag; float gain; float dist; };
    std::vector<Mem> mem;
    for (const auto& h : all) {
        if (&h == &pick || h.shot.empty() || h.shot.sr != P.sr || std::fabs(h.timeSec - pick.timeSec) < 0.050) continue;
        const auto sh = signatureOf(h.shot);
        float d = 0; for (int k = 0; k < 6; ++k) d += std::fabs(sh[k] - sp[k]);
        if (d > 0.30f) continue;
        mem.push_back({&h, 0, 1.f, d});
    }
    std::sort(mem.begin(), mem.end(), [](const Mem& a, const Mem& b) { return a.dist < b.dist; });
    if (mem.size() > 40) mem.resize(40);

    std::vector<Mem> ok;
    std::vector<float> mm;
    for (auto& m : mem) {
        const AudioBuf& M = m.h->shot;
        const size_t mn = M.size();
        mm.resize(mn);
        for (size_t i = 0; i < mn; ++i) mm[i] = 0.5f * (M.l[i] + M.r[i]);
        double best = -2; int bl = 0; float gain = 1.f;
        for (int lag = -maxLag; lag <= maxLag; ++lag) {   // muestra i del miembro = muestra i+lag del elegido
            double xy = 0, yy = 1e-12;
            for (size_t i = 0; i < A; ++i) {
                const long j = (long)i + lag;
                if (j < 0 || (size_t)j >= mn) continue;
                xy += (double)pm[i] * mm[(size_t)j]; yy += (double)mm[(size_t)j] * mm[(size_t)j];
            }
            const double c = xy / std::sqrt(pe * yy);
            if (c > best) { best = c; bl = lag; gain = (float)std::max(0.4, std::min(2.5, xy / yy)); }
        }
        if (best < 0.90) continue;   // no es el mismo sonido: no se mezcla
        m.lag = bl; m.gain = gain;
        ok.push_back(m);
        if (ok.size() >= 24) break;
    }
    if (ok.size() < 2) return 1;   // elegido + 2 iguales como minimo

    AudioBuf out; out.sr = P.sr; out.resize(n);
    std::vector<float> vl, vr;
    for (size_t i = 0; i < n; ++i) {
        vl.assign(1, P.l[i]); vr.assign(1, P.r[i]);
        for (const auto& m : ok) {
            const long j = (long)i + m.lag;
            if (j < 0 || (size_t)j >= m.h->shot.size()) continue;
            vl.push_back(m.gain * m.h->shot.l[(size_t)j]); vr.push_back(m.gain * m.h->shot.r[(size_t)j]);
        }
        if (vl.size() < 3) { out.l[i] = P.l[i]; out.r[i] = P.r[i]; continue; }   // sin suficientes golpes en esta zona (cola): se deja el original
        auto med = [](std::vector<float>& v) { std::nth_element(v.begin(), v.begin() + (long)v.size() / 2, v.end()); return v[v.size() / 2]; };
        out.l[i] = med(vl); out.r[i] = med(vr);
    }
    // El ataque (clic) se queda SIEMPRE del golpe real elegido: promediar golpes alineados por el cuerpo grave desalinea el clic
    // y lo borra (el kick quedaba "sin pegada"). Solo el cuerpo y la cola se limpian con la mediana.
    const size_t atk = std::min(n, (size_t)(0.012 * sr)), xf = std::min(n - atk, (size_t)(0.004 * sr));
    for (size_t i = 0; i < atk; ++i) { out.l[i] = P.l[i]; out.r[i] = P.r[i]; }
    for (size_t i = 0; i < xf; ++i) {
        const float w = (float)(i + 1) / (float)(xf + 1);
        out.l[atk + i] = (1.f - w) * P.l[atk + i] + w * out.l[atk + i];
        out.r[atk + i] = (1.f - w) * P.r[atk + i] + w * out.r[atk + i];
    }
    pick.shot = std::move(out);
    return (int)ok.size() + 1;
}

// Pulido automatico del kick final: quita continua y subsonicos, deja el subgrave en mono y limpia los agudos de la COLA
// (restos de la mezcla). El clic de los primeros 14 ms no se toca. Fase cero: no mueve ningun transitorio.
static void polishKick(AudioBuf& a) {
    const size_t n = a.size();
    if (n < 2048) return;
    const double sr = (double)a.sr;
    double dcl = 0, dcr = 0; const size_t tail0 = n * 3 / 4;
    for (size_t i = tail0; i < n; ++i) { dcl += a.l[i]; dcr += a.r[i]; }
    dcl /= (double)(n - tail0); dcr /= (double)(n - tail0);
    for (size_t i = 0; i < n; ++i) { a.l[i] -= (float)dcl; a.r[i] -= (float)dcr; }
    const dsp::Biquad hp = dsp::Biquad::design(dsp::Biquad::HighPass, sr, 25.0, 0, 0.707);
    dsp::filterZeroPhase(a.l, hp); dsp::filterZeroPhase(a.r, hp);
    // subgrave (<120 Hz) en mono: mas firme y compatible
    const dsp::Biquad lp = dsp::Biquad::design(dsp::Biquad::LowPass, sr, 120.0, 0, 0.707);
    std::vector<float> ll = a.l, lr = a.r;
    dsp::filterZeroPhase(ll, lp); dsp::filterZeroPhase(lr, lp);
    for (size_t i = 0; i < n; ++i) {
        const float m = 0.5f * (ll[i] + lr[i]);
        a.l[i] += m - ll[i]; a.r[i] += m - lr[i];
    }
    // agudos de la cola: pasa-bajos a 7 kHz que entra entre 14 y 24 ms
    const dsp::Biquad lp2 = dsp::Biquad::design(dsp::Biquad::LowPass, sr, 7000.0, 0, 0.707);
    std::vector<float> fl = a.l, fr = a.r;
    dsp::filterZeroPhase(fl, lp2); dsp::filterZeroPhase(fr, lp2);
    const size_t s0 = (size_t)(0.014 * sr), s1 = (size_t)(0.024 * sr);
    for (size_t i = s0; i < n; ++i) {
        const float w = i >= s1 ? 1.f : (float)(i - s0) / (float)(s1 - s0);
        a.l[i] = (1.f - w) * a.l[i] + w * fl[i];
        a.r[i] = (1.f - w) * a.r[i] + w * fr[i];
    }
}

std::vector<DrumHit> HitPool::best(int type, int n, bool consolidate) const {
    std::vector<DrumHit> all;
    {
        std::lock_guard<std::mutex> lk(mu_);
        const bool aiOnly = aiOnlyLocked(type);
        for (const auto& t : tiles_)
            if (const Layer* l = active(t, aiOnly))
                for (const auto& h : l->hits)
                    if (h.type == type && !h.shot.empty()) all.push_back(h);
    }
    // consenso: se toman los mejores 3n y se descartan los que no se parecen al resto (otro instrumento colado)
    std::vector<DrumHit> cand = pickBest(all, (SoundType)type, std::max(n, 3 * n), nullptr);
    if ((int)cand.size() > n) {
        std::vector<std::array<float, 6>> sig;
        for (const auto& h : cand) sig.push_back(signatureOf(h.shot));
        std::array<float, 6> med{};
        for (int k = 0; k < 6; ++k) {
            std::vector<float> v;
            for (const auto& g : sig) v.push_back(g[k]);
            std::nth_element(v.begin(), v.begin() + (long)v.size() / 2, v.end());
            med[k] = v[v.size() / 2];
        }
        std::vector<float> dist(cand.size(), 0.f);
        for (size_t i = 0; i < cand.size(); ++i) for (int k = 0; k < 6; ++k) dist[i] += std::fabs(sig[i][k] - med[k]);
        std::vector<float> sd = dist;
        std::nth_element(sd.begin(), sd.begin() + (long)sd.size() / 2, sd.end());
        const float limit = std::max(0.25f, 2.2f * sd[sd.size() / 2]);
        std::vector<char> drop(cand.size(), 0);
        int left = (int)cand.size();
        for (;;) {   // quita siempre al mas raro mientras sobren candidatos y se pase del limite
            int worst = -1;
            for (size_t i = 0; i < cand.size(); ++i) if (!drop[i] && (worst < 0 || dist[i] > dist[(size_t)worst])) worst = (int)i;
            if (worst < 0 || left <= n || dist[(size_t)worst] <= limit) break;
            drop[(size_t)worst] = 1; --left;
        }
        std::vector<DrumHit> kept;
        for (size_t i = 0; i < cand.size(); ++i) if (!drop[i]) kept.push_back(std::move(cand[i]));
        cand = std::move(kept);
    }
    if ((int)cand.size() > n) {   // variedad: primero el mas limpio de cada sonido distinto; si faltan, se rellena por limpieza
        std::vector<std::array<float, 6>> sg;
        for (const auto& h : cand) sg.push_back(signatureOf(h.shot));
        std::vector<char> take(cand.size(), 0);
        std::vector<size_t> kept;
        for (size_t i = 0; i < cand.size() && (int)kept.size() < n; ++i) {
            bool dup = false;
            for (size_t k : kept) {
                float d = 0.f;
                for (int b = 0; b < 6; ++b) d += std::fabs(sg[i][b] - sg[k][b]);
                if (d < 0.06f) { dup = true; break; }
            }
            if (!dup) { take[i] = 1; kept.push_back(i); }
        }
        for (size_t i = 0; i < cand.size() && (int)kept.size() < n; ++i)
            if (!take[i]) { take[i] = 1; kept.push_back(i); }
        std::sort(kept.begin(), kept.end());   // se conserva el orden por limpieza
        std::vector<DrumHit> sel;
        for (size_t i : kept) sel.push_back(std::move(cand[i]));
        cand = std::move(sel);
    }
    if (consolidate) for (auto& h : cand) h.merged = consolidateInto(h, all);   // un one-shot sale de todos los golpes iguales, no de uno
    if (consolidate && type == 0) for (auto& h : cand) polishKick(h.shot);   // pulido final del kick
    return cand;
}

}  // namespace gravity
