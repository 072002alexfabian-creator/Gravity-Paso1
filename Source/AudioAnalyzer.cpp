#include <chrono>
#include "AudioAnalyzer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>

#include "AiDrums.h"
#include "../engine/internal.h"
#include "../engine/oneshot.h"

using namespace gravity;

static constexpr int kCacheVersion = 14;
#define U8(x) juce::String::fromUTF8 (x)

bool AudioAnalyzer::decode (const juce::File& file, AudioBuf& song, const Cancel& cancel, const Progress& progress, juce::String& err)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (file));
    if (rd == nullptr || rd->lengthInSamples <= 0)
    {
        err = "No pude leer el archivo. Usa WAV, MP3 o FLAC.";
        return false;
    }
    const juce::int64 n = rd->lengthInSamples;
    juce::AudioBuffer<float> in (2, (int) n + 64);   // +64 ceros: el interpolador puede leer unas muestras mas alla del final
    in.clear();
    const int chunk = 1 << 17;
    juce::AudioBuffer<float> tmp (2, chunk);
    for (juce::int64 pos = 0; pos < n; pos += chunk)
    {
        if (cancel()) return false;
        const int c = (int) std::min<juce::int64> (chunk, n - pos);
        tmp.clear();
        rd->read (&tmp, 0, c, pos, true, true);      // mono: se copia el izquierdo a ambos canales
        if (rd->numChannels < 2) tmp.copyFrom (1, 0, tmp, 0, 0, c);
        in.copyFrom (0, (int) pos, tmp, 0, 0, c);
        in.copyFrom (1, (int) pos, tmp, 1, 0, c);
        progress ((float) pos / (float) n, U8 ("LEYENDO CANCIÓN"));
    }
    const double sr = rd->sampleRate;
    song.sr = 44100;
    if (std::abs (sr - 44100.0) < 1.0)
    {
        song.l.assign (in.getReadPointer (0), in.getReadPointer (0) + n);
        song.r.assign (in.getReadPointer (1), in.getReadPointer (1) + n);
    }
    else
    {
        const double ratio = sr / 44100.0;
        const int nOut = (int) std::ceil ((double) n / ratio);
        song.l.assign ((size_t) nOut, 0.0f);
        song.r.assign ((size_t) nOut, 0.0f);
        juce::LagrangeInterpolator a, b;
        a.process (ratio, in.getReadPointer (0), song.l.data(), nOut);
        b.process (ratio, in.getReadPointer (1), song.r.data(), nOut);
    }
    if (song.seconds() < 1.0)
    {
        err = juce::String::fromUTF8 ("La canción es demasiado corta.");
        return false;
    }
    return true;
}

// ------------------------------------------------------------------ resultados a pantalla
AudioAnalyzer::Snapshot AudioAnalyzer::snapshot (const HitPool& pool, bool consolidate)
{
    Snapshot s;
    s.tiles = pool.tileCount();
    s.tilesDone = pool.tilesDone();
    s.tilesAi = pool.tilesAi();
    for (int t = 0; t < 1; ++t)   // este plugin solo extrae KICK: las otras ranuras quedan vacias
    {
        auto& slot = s.slots[(size_t) t];
        slot.found = pool.found (t);
        for (const auto& h : pool.best (t, kKickCount, consolidate))
        {
            Cand c;
            c.raw = std::make_shared<Wave>();
            c.raw->buf = h.shot;     // audio estereo tal cual salio de la bateria aislada
            c.raw->build();
            c.timeSec = h.timeSec;
            c.score = h.clean;
            c.m = defaultMarks (*c.raw);
            slot.c.push_back (std::move (c));
        }
    }
    return s;
}

// ------------------------------------------------------------------ orden de los bloques
std::vector<int> AudioAnalyzer::tileOrder (const AudioBuf& song, const std::vector<Tile>& tiles, TempoInfo* tempo)
{
    std::vector<int> order (tiles.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = (int) i;
    if (tempo != nullptr) *tempo = TempoInfo();

    constexpr int fftOrder = 10, N = 1 << fftOrder, hop = N / 2, bins = N / 2;
    const std::vector<float> mono = song.mono();                       // downmix solo para detectar
    juce::dsp::FFT fft (fftOrder);
    juce::dsp::WindowingFunction<float> hann ((size_t) N, juce::dsp::WindowingFunction<float>::hann);
    std::vector<float> data ((size_t) (2 * N)), prev ((size_t) bins, 0.0f);
    const double fs = (double) song.sr;
    const int lo0 = std::max (1, (int) std::floor (30.0 * N / fs)), lo1 = (int) std::ceil (150.0 * N / fs);
    const int hi0 = (int) std::floor (2000.0 * N / fs), hi1 = std::min (bins - 1, (int) std::ceil (9000.0 * N / fs));

    std::vector<float> fl, fh;
    for (size_t pos = 0; pos + (size_t) N <= mono.size(); pos += (size_t) hop)
    {
        std::fill (data.begin(), data.end(), 0.0f);
        std::copy (mono.begin() + (long) pos, mono.begin() + (long) pos + N, data.begin());
        hann.multiplyWithWindowingTable (data.data(), (size_t) N);
        fft.performFrequencyOnlyForwardTransform (data.data());
        float a = 0, b = 0;
        for (int k = lo0; k <= lo1; ++k) a += std::max (0.0f, data[(size_t) k] - prev[(size_t) k]);
        for (int k = hi0; k <= hi1; ++k) b += std::max (0.0f, data[(size_t) k] - prev[(size_t) k]);
        for (int k = 0; k < bins; ++k) prev[(size_t) k] = data[(size_t) k];
        fl.push_back (a);
        fh.push_back (b);
    }
    if (fl.empty()) return order;
    auto mean = [] (const std::vector<float>& v) { double s = 0; for (float x : v) s += x; return (float) (s / (double) v.size()) + 1.0e-9f; };
    const float ml = mean (fl), mh = mean (fh);

    const double fps = fs / hop;
    if (tempo != nullptr)   // pulso de toda la cancion: grave + agudo normalizados, misma envolvente que ordena los bloques
    {
        std::vector<float> env (fl.size());
        for (size_t i = 0; i < env.size(); ++i) env[i] = fl[i] / ml + fh[i] / mh;
        *tempo = estimateTempo (env, fps);
    }
    if (tiles.size() < 2) return order;
    std::vector<double> score (tiles.size(), 0.0);
    for (size_t k = 0; k < tiles.size(); ++k)
    {
        const size_t a = std::min (fl.size(), (size_t) (tiles[k].own0 * fps)), b = std::min (fl.size(), (size_t) (tiles[k].own1 * fps));
        double v = 0;
        for (size_t i = a; i < b; ++i) v += std::sqrt ((double) (fl[i] / ml) * (double) (fh[i] / mh));   // grave y agudo a la vez = bombo + caja
        score[k] = b > a ? v / (double) (b - a) : 0.0;
    }
    std::stable_sort (order.begin(), order.end(), [&] (int x, int y) { return score[(size_t) x] > score[(size_t) y]; });
    return order;
}

static void juceFftMag (const float* in, int n, float* mag)
{
    // un objeto FFT por tamano y por hilo (juce::dsp::FFT no es reentrante)
    thread_local std::map<int, std::unique_ptr<juce::dsp::FFT>> cache;
    thread_local std::vector<float> tmp;
    auto& f = cache[n];
    if (f == nullptr) f = std::make_unique<juce::dsp::FFT> (juce::findHighestSetBit (n));
    tmp.assign ((size_t) (2 * n), 0.0f);
    std::copy (in, in + n, tmp.begin());
    f->performFrequencyOnlyForwardTransform (tmp.data());
    std::copy (tmp.begin(), tmp.begin() + n / 2 + 1, mag);
}

void AudioAnalyzer::installFft() { setFftBackend (&juceFftMag); }

// ------------------------------------------------------------------ fase 1: clasica, cancion completa, multihilo
bool AudioAnalyzer::analyzeClassic (const AudioBuf& song, const std::vector<Tile>& tiles, const std::vector<int>& order,
                                    HitPool& pool, const Cancel& cancel, const Progress& progress, const OnSnapshot& onSnapshot)
{
    const int total = (int) tiles.size();
    if (total == 0 || order.size() != tiles.size()) return false;

    std::atomic<int> done { 0 };
    std::atomic<bool> abort { false }, failed { false };
    std::mutex cbMutex;                       // los avisos a la interfaz salen de uno en uno
    juce::uint32 lastShown = 0;

    const auto doTile = [&] (int idx)
    {
        const Tile& t = tiles[(size_t) idx];
        const AudioBuf seg = sliceTile (song, t);
        const AudioBuf stem = separateHPSS (seg, nullptr).perc;   // solo percusion: no se calcula ningun otro stem
        pool.setTile (idx, analyzeTileClassic (stem, t, seg), false);   // + kicks rescatados del grave que el HPSS manda al canal armonico
        const int d = ++done;
        std::lock_guard<std::mutex> lk (cbMutex);
        progress ((float) d / (float) total, U8 ("SEPARANDO PERCUSIÓN"));
        const auto now = juce::Time::getMillisecondCounter();
        if (d == 1 || d == total || now - lastShown > 150)
        {
            lastShown = now;
            onSnapshot (snapshot (pool, false));
        }
    };

    doTile (order[0]);                        // primer bloque en este hilo: candidatos en pantalla en < 1 s
    if (cancel()) return false;
    if (total == 1) return true;

    {
        const int threads = juce::jlimit (1, 4, juce::SystemStats::getNumCpus() - 1);   // deja un nucleo libre para el DAW
        juce::ThreadPool tp (threads);
        for (size_t k = 1; k < order.size(); ++k)
            tp.addJob ([&, idx = order[k]]
            {
                if (abort.load()) return;
                try { doTile (idx); }
                catch (...) { failed = true; abort = true; }
            });
        while (tp.getNumJobs() > 0)
        {
            if (cancel()) { abort = true; break; }
            juce::Thread::sleep (15);
        }
        tp.removeAllJobs (false, 15000);      // espera a los bloques que ya estaban en marcha
    }
    if (failed.load()) throw std::runtime_error ("fallo la separacion percusiva de un bloque");
    return ! cancel() && done.load() == total;
}

// ------------------------------------------------------------------ fase 2: IA (HT-Demucs local), un bloque cada vez
static constexpr double kAiBudgetSec = 9.0;    // segundos maximos de IA (tras cargar el modelo) antes de quedarse con lo analizado
bool AudioAnalyzer::analyzeAi (const AudioBuf& song, const std::vector<Tile>& tiles, const std::vector<int>& order,
                               HitPool& pool, const Cancel& cancel, const Progress& progress, const OnSnapshot& onSnapshot, juce::String& note, int maxTiles, int* tilesDone, bool deep)
{
    // 100 % local: si falta el runtime o el modelo, 'note' dice exactamente que archivo falta. Nunca se descarga nada.
    progress (0.0f, U8 ("CARGANDO MODELO"));
    juce::String err;
    auto sep = AiDrums::Separator::shared (err);   // el modelo se carga una sola vez por proceso y se reutiliza en cada cancion
    if (sep == nullptr)
    {
        note = err;
        return false;
    }
    const int total = std::max (1, std::min ((int) tiles.size(), maxTiles));   // solo los bloques con mas percusion (van primero en 'order')
    int done = 0;
    if (tilesDone != nullptr) *tilesDone = 0;
    const auto aiStart = std::chrono::steady_clock::now();
    for (const int idx : order)
    {
        if (cancel()) return false;
        if (done >= total) break;
        const double elapsed = std::chrono::duration<double> (std::chrono::steady_clock::now() - aiStart).count();
        if (! deep && done >= 2 && elapsed > kAiBudgetSec) break;   // tope de tiempo real: el analisis no debe hacer esperar, valga la cancion que valga
        if (! deep && done >= 2)   // parada temprana: ya hay 20 kicks limpios de la IA -> no hace falta seguir con Demucs
        {
            const auto b = pool.best (0, kKickCount, false);   // sin consolidar: solo se mira si ya hay 20 kicks limpios de IA
            if ((int) b.size() >= kKickCount && b.back().clean >= 0.55f) break;
        }
        const Tile& t = tiles[(size_t) idx];
        const AudioBuf seg = sliceTile (song, t);
        AudioBuf stem;
        progress ((float) done / (float) total, U8 ("AISLANDO BATERÍA"));
        const bool ok = sep->separate (seg, stem, [&] (float v)
        {
            progress (((float) done + v) / (float) total, U8 ("AISLANDO BATERÍA"));
            return ! cancel();
        }, err);
        if (cancel()) return false;
        if (! ok)
        {
            note = err;
            return false;
        }
        pool.setTile (idx, analyzeTile (maskFromMix (seg, stem), t, &seg), true);   // sonido de la mezcla original, guiado por el stem   // este bloque pasa a salir de la IA
        ++done;
        if (tilesDone != nullptr) *tilesDone = done;
        onSnapshot (snapshot (pool, false));
    }
    return true;
}

// ------------------------------------------------------------------ cache
static juce::File cacheDir()
{
    auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Gravity").getChildFile ("cache");
    d.createDirectory();
    return d;
}

juce::String AudioAnalyzer::cacheKey (const juce::File& f, bool ai)
{
    // hash FNV-1a de 64 bits sobre todo el contenido del archivo (no depende de modulos opcionales de JUCE)
    juce::uint64 h = 1469598103934665603ull;
    juce::FileInputStream in (f);
    if (in.openedOk())
    {
        std::vector<char> buf (1 << 20);
        for (;;)
        {
            const int n = in.read (buf.data(), (int) buf.size());
            if (n <= 0) break;
            for (int i = 0; i < n; ++i) { h ^= (juce::uint8) buf[(size_t) i]; h *= 1099511628211ull; }
        }
    }
    return juce::String::toHexString ((juce::int64) h) + "_" + juce::String (f.getSize()) + "_ai" + juce::String (ai ? 1 : 0) + "_v" + juce::String (kCacheVersion);
}

void AudioAnalyzer::saveCache (const juce::String& key, const std::array<Slot, 3>& slots, double bpm)
{
    const auto f = cacheDir().getChildFile (key + ".gcache");
    const auto tmpFile = cacheDir().getChildFile (key + "." + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()) + ".tmp");   // se escribe aparte y se renombra: dos instancias o un cierre brusco no dejan un archivo a medias
    tmpFile.deleteFile();
    {
    juce::FileOutputStream os (tmpFile);
    if (! os.openedOk()) return;
    os.writeInt (0x47524132);   // GRA2: igual que GRA1 + el pulso (BPM) de la cancion
    os.writeDouble (bpm);
    for (const auto& s : slots)
    {
        os.writeInt (s.found);
        os.writeInt ((int) s.c.size());
        for (const auto& c : s.c)
        {
            os.writeDouble (c.timeSec);
            os.writeFloat (c.score);
            os.writeInt (c.raw->buf.sr);
            os.writeInt64 (c.raw->length());
            os.write (c.raw->buf.l.data(), c.raw->buf.l.size() * sizeof (float));
            os.write (c.raw->buf.r.data(), c.raw->buf.r.size() * sizeof (float));
        }
    }
    os.flush();
    }
    f.deleteFile();
    if (! tmpFile.moveFileTo (f)) tmpFile.deleteFile();
}

bool AudioAnalyzer::loadCache (const juce::String& key, std::array<Slot, 3>& out, double* bpm)
{
    const auto f = cacheDir().getChildFile (key + ".gcache");
    if (! f.existsAsFile()) return false;
    juce::FileInputStream is (f);
    if (! is.openedOk() || is.readInt() != 0x47524132) return false;
    const double savedBpm = is.readDouble();
    std::array<Slot, 3> tmp;
    for (auto& s : tmp)
    {
        s.found = is.readInt();
        const int n = is.readInt();
        if (n < 0 || n > 64) return false;
        for (int i = 0; i < n; ++i)
        {
            Cand c;
            c.timeSec = is.readDouble();
            c.score = is.readFloat();
            c.raw = std::make_shared<Wave>();
            c.raw->buf.sr = is.readInt();
            const juce::int64 len = is.readInt64();
            if (c.raw->buf.sr < 8000 || c.raw->buf.sr > 192000) return false;   // archivo danado
            if (len < 2 || len > 44100 * 4) return false;
            c.raw->buf.l.resize ((size_t) len);
            c.raw->buf.r.resize ((size_t) len);
            if (is.read (c.raw->buf.l.data(), (int) (len * 4)) != (int) (len * 4)) return false;
            if (is.read (c.raw->buf.r.data(), (int) (len * 4)) != (int) (len * 4)) return false;
            c.raw->build();
            c.m = defaultMarks (*c.raw);
            s.c.push_back (std::move (c));
        }
    }
    out = std::move (tmp);
    if (bpm != nullptr) *bpm = savedBpm;
    return true;
}

