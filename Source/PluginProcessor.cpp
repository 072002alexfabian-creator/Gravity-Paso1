#include <atomic>
#include <thread>
#include "PluginProcessor.h"
#include <algorithm>

#include <cmath>

#include "AiDrums.h"
#include "AudioAnalyzer.h"
#include "PluginEditor.h"
#include "../engine/internal.h"
#include "../engine/oneshot.h"

using namespace gravity;

#define U8(x) juce::String::fromUTF8 (x)
static const char* kNames[3] = { "Kick", "Snare", "Clap" };
juce::String GravityProcessor::typeName (int t) { return kNames[juce::jlimit (0, 2, t)]; }

// ======================================================================= trabajo en segundo plano
// Cancion completa: decodificar -> bloques (los de mas percusion primero) -> fase clasica en un ThreadPool ->
// (si hay IA de verdad) fase HT-Demucs bloque a bloque. Cada bloque terminado mejora los candidatos en pantalla.
constexpr int kAiMaxTiles = 4;    // bloques que procesa la IA (los de mas percusion): el resto queda en modo clasico

class GravityProcessor::Worker : public juce::Thread
{
public:
    Worker (GravityProcessor& p, juce::File f, bool ai, bool deepMode = false) : juce::Thread ("Gravity analisis"), proc (p), file (std::move (f)), useAi (ai), deep (deepMode) {}
    ~Worker() override { stopThread (30000); }

    void run() override
    {
        try
        {
            work();
            if (stale()) return;
            const juce::ScopedLock sl (proc.lock);
            if (proc.status == Status::Working) { proc.status = Status::Empty; proc.text = {}; }   // cancelado antes de tener resultados
            proc.refining = false;
            proc.deepRunning = false;
        }
        catch (const std::exception& e) { fail (juce::String ("Error: ") + e.what()); }
        catch (...) { fail ("Error inesperado al analizar la cancion."); }
        proc.refreshAiStatus();   // tras descargar el modelo o fallar, el estado real cambia
        proc.notify();
    }

private:
    using Snap = AudioAnalyzer::Snapshot;

    GravityProcessor& proc;
    juce::File file;
    bool useAi;
    bool deep;   // analisis profundo: IA sobre toda la cancion (lo pide el boton IA)

    bool cancelled() const { return threadShouldExit(); }
    bool stale() const { return proc.activeWorker.load() != this; }   // ya se arrastro otra cancion: este analisis no toca la pantalla
    void set (float prog, const juce::String& label)   // progreso de la fase en curso; la interfaz le anade el " n %"
    {
        if (stale()) return;
        {
            const juce::ScopedLock sl (proc.lock);
            proc.progress = juce::jlimit (0.0f, 1.0f, prog);
            proc.text = label;
        }
        proc.notify();
    }
    void fail (const juce::String& msg)
    {
        if (stale()) return;
        const juce::ScopedLock sl (proc.lock);
        proc.status = Status::Error;
        proc.refining = false;
        proc.deepRunning = false;
        proc.text = msg;
    }
    void setBpm (double b)
    {
        if (stale()) return;
        { const juce::ScopedLock sl (proc.lock); proc.bpm = b; }
        proc.notify();
    }
    static int total (const std::array<Slot, 3>& s) { return (int) (s[0].c.size() + s[1].c.size() + s[2].c.size()); }

    // Pone en pantalla los mejores golpes de TODA la cancion analizada hasta ahora. Conserva la pestana y, si el usuario ya
    // eligio o edito un golpe, ese mismo golpe (se reconoce por su segundo en la cancion) aunque el orden cambie.
    void show (const Snap& s, bool refining, Mode mode, const juce::String& err = {})
    {
        if (stale()) return;
        {
            const juce::ScopedLock sl (proc.lock);
            std::array<Slot, 3> fresh = s.slots;
            for (int t = 0; t < 3; ++t)
            {
                auto& f = fresh[(size_t) t];
                const auto& old = proc.slots[(size_t) t];
                f.cur = 0;
                if (f.c.empty()) continue;
                if (proc.userTouched && ! old.c.empty())
                {
                    const auto& oc = old.c[(size_t) juce::jlimit (0, (int) old.c.size() - 1, old.cur)];
                    f.cur = juce::jlimit (0, (int) f.c.size() - 1, old.cur);
                    for (size_t i = 0; i < f.c.size(); ++i)
                        if (std::abs (f.c[i].timeSec - oc.timeSec) < 0.001) { f.cur = (int) i; f.c[i].m = oc.m; break; }
                }
            }
            proc.slots = std::move (fresh);
            if (proc.slots[(size_t) proc.tab].c.empty())
                for (int t = 0; t < 3; ++t) if (! proc.slots[(size_t) t].c.empty()) { proc.tab = t; break; }

            proc.coverage = s.tiles > 0 ? (float) s.tilesDone / (float) s.tiles : 1.0f;
            proc.aiPct = s.tiles > 0 ? (int) std::lround (100.0 * s.tilesAi / s.tiles) : 0;
            proc.mode = mode;
            proc.aiError = err;
            if (total (proc.slots) > 0)
            {
                proc.status = Status::Ready;
                proc.refining = refining;
            }
            else if (s.complete() || ! refining)
            {
                proc.status = Status::Error;
                proc.refining = false;
                proc.text = juce::String::fromUTF8 ("No encontré golpes limpios de batería en esta canción.");
            }   // si no: sigue la tarjeta de progreso hasta que algun bloque aporte candidatos
            if (! refining && proc.status == Status::Ready) { proc.text = {}; proc.progress = 1.0f; }
        }
        proc.publishClip();
        proc.notify();
    }

    static Snap fromSlots (const std::array<Slot, 3>& slots, bool ai)
    {
        Snap s;
        s.slots = slots;
        s.tiles = s.tilesDone = 1;     // un resultado de cache es de la cancion entera
        s.tilesAi = ai ? 1 : 0;
        return s;
    }

    void markDeep (bool done)
    {
        if (stale()) return;
        const juce::ScopedLock sl (proc.lock);
        proc.deepRunning = false;
        proc.deepDone = done;
    }

    void work()
    {
        if (stale()) return;
        {
            const juce::ScopedLock sl (proc.lock);
            if (deep)   // el analisis profundo trabaja con los kicks ya en pantalla: no se borran hasta que haya algo mejor
            {
                proc.refining = true;
                proc.deepRunning = true;
                proc.progress = 0;
                proc.text = U8 ("IA PROFUNDA");
            }
            else
            {
                proc.status = Status::Working;
                proc.refining = false;
                proc.progress = 0;
                proc.coverage = 0;
                proc.aiPct = 0;
                proc.userTouched = false;
                proc.bpm = 0;
                proc.deepRunning = false;
                proc.deepDone = false;
                proc.text = U8 ("LEYENDO CANCIÓN");
                proc.songName = file.getFileNameWithoutExtension();
                for (auto& s : proc.slots) s = Slot();
            }
        }
        proc.notify();

        const auto prog = [this] (float v, const juce::String& t) { set (v, t); };
        const auto stop = [this] { return cancelled(); };

        // 0) cache en disco por hash del archivo + modo del motor: una cancion ya analizada vuelve al instante
        const auto aiState = AiDrums::status();
        const bool ai = useAi && aiState == AiDrums::Status::Ready;   // IA solo si el runtime Y el modelo locales estan de verdad
        // sin IA por falta de runtime / modelo: modo clasico, rotulado como tal, con el archivo exacto que falta
        const Mode classicMode = ! useAi ? Mode::Classic : (aiState == AiDrums::Status::NoModel ? Mode::NoModel : Mode::NoRuntime);
        const juce::String classicInfo = (useAi && ! ai) ? AiDrums::missingInfo() : juce::String();
        std::array<Slot, 3> cached;
        double cachedBpm = 0;
        const auto keyAi = AudioAnalyzer::cacheKey (file, true), keyFast = AudioAnalyzer::cacheKey (file, false);
        const auto keyDeep = keyAi + "d";
        if (ai && AudioAnalyzer::loadCache (keyDeep, cached, &cachedBpm)) { setBpm (cachedBpm); show (fromSlots (cached, true), false, Mode::AiDone); markDeep (true); return; }
        if (deep && ! ai) { markDeep (false); return; }
        if (! deep && ai && AudioAnalyzer::loadCache (keyAi, cached, &cachedBpm)) { setBpm (cachedBpm); show (fromSlots (cached, true), false, Mode::AiDone); return; }
        if (! deep && ai && AudioAnalyzer::loadCache (keyAi + "p", cached, &cachedBpm)) { setBpm (cachedBpm); show (fromSlots (cached, true), false, Mode::AiPartial); return; }
        const bool haveFast = ! deep && AudioAnalyzer::loadCache (keyFast, cached, &cachedBpm);
        if (haveFast) setBpm (cachedBpm);
        if (haveFast && ! ai) { show (fromSlots (cached, false), false, classicMode, classicInfo); return; }
        if (haveFast) show (fromSlots (cached, false), true, Mode::AiQueued);   // ya hay candidatos mientras la IA trabaja
        if (ai) proc.warmModel();   // el modelo se carga ahora, en paralelo a la fase clasica (no al abrir el plugin)

        // 1) decodificar: el audio original estereo queda intacto; todo lo demas trabaja sobre copias
        AudioBuf song;
        juce::String err;
        if (! AudioAnalyzer::decode (file, song, stop, prog, err))
        {
            if (! cancelled()) fail (err);
            return;
        }

        // 2) bloques de toda la cancion, los de mas percusion primero
        const auto tiles = planTiles (song.seconds());
        TempoInfo tempo;
        const auto order = AudioAnalyzer::tileOrder (song, tiles, &tempo);
        const double bpmShown = tempo.confidence >= 0.3 ? tempo.bpm : 0.0;
        setBpm (bpmShown);
        HitPool pool ((int) tiles.size());
        const Mode whileClassic = ai ? Mode::AiQueued : classicMode;

        // 3) fase clasica sobre el 100 % de la cancion, en varios hilos. Con cache clasica ya mostrada no se vuelve a pintar.
        set (0.0f, U8 ("SEPARANDO PERCUSIÓN"));
        const bool okClassic = AudioAnalyzer::analyzeClassic (song, tiles, order, pool, stop, prog, [&] (const Snap& s)
        {
            if (! haveFast && ! deep) show (s, true, whileClassic);
        });
        if (! okClassic && stale()) return;   // se arrastro otra cancion: no se toca la pantalla
        if (! okClassic && deep) { markDeep (false); return; }   // el analisis profundo cancelado no toca los kicks ya en pantalla
        if (! okClassic)   // cancelado: se conserva lo que ya se analizo, rotulado como parcial (cobertura < 100 %)
        {
            if (pool.tilesDone() > 0 && ! haveFast)
                show (AudioAnalyzer::snapshot (pool), false, ai ? Mode::AiFailed : classicMode, ai ? U8 ("cancelada") : classicInfo);
            else
            {
                const juce::ScopedLock sl (proc.lock);
                proc.refining = false;
                if (ai) { proc.mode = Mode::AiFailed; proc.aiError = U8 ("cancelada"); }
            }
            return;
        }
        Snap classicSnap = AudioAnalyzer::snapshot (pool);
        if (! deep)
        {
            AudioAnalyzer::saveCache (keyFast, classicSnap.slots, bpmShown);
            if (! ai) { show (classicSnap, false, classicMode, classicInfo); return; }
            show (classicSnap, true, Mode::AiRunning);
        }
        else if (! ai) { markDeep (false); return; }

        // 4) IA: HT-Demucs solo en el stem de bateria, bloque a bloque; cada bloque listo reemplaza al clasico
        juce::String note;
        // presupuesto: los kAiMaxTiles bloques con mas percusion (unos 80 s de cancion); si la cancion es mas corta, entera
        int aiDone = 0;
        const bool okAi = AudioAnalyzer::analyzeAi (song, tiles, order, pool, stop, prog, [&] (const Snap& s) { show (s, true, Mode::AiRunning); }, note,
                                                    deep ? (int) tiles.size() : kAiMaxTiles, &aiDone, deep);
        if (okAi)
        {
            const bool partial = aiDone < (int) tiles.size();
            const Snap aiSnap = AudioAnalyzer::snapshot (pool);
            AudioAnalyzer::saveCache (deep && ! partial ? keyDeep : partial ? keyAi + "p" : keyAi, aiSnap.slots, bpmShown);
            show (aiSnap, false, partial ? Mode::AiPartial : Mode::AiDone);
            if (deep) markDeep (! partial);
            return;
        }
        if (deep)   // cancelado o fallo a medias: se queda lo que la IA ya analizo (cobertura parcial), no se vuelve al clasico
        {
            if (pool.tilesAi() > 0 && stale() == false)
                show (AudioAnalyzer::snapshot (pool), false, Mode::AiPartial);
            markDeep (false);
            if (! cancelled() && ! note.isEmpty()) { const juce::ScopedLock sl (proc.lock); proc.aiError = note; proc.mode = Mode::AiFailed; }
            return;
        }
        pool.dropAi();   // a medias no cuenta como IA: vuelven los candidatos clasicos, rotulados como tales
        show (AudioAnalyzer::snapshot (pool), false, Mode::AiFailed,
              cancelled() ? juce::String (U8 ("cancelada")) : (note.isEmpty() ? U8 ("sin resultados de la IA") : note));
    }
};

// ======================================================================= procesador
GravityProcessor::GravityProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
    AudioAnalyzer::installFft();   // una sola FFT (juce::dsp::FFT) para detectar y clasificar
    // abrir el plugin no toca disco ni DLLs: el estado de la IA se comprueba en segundo plano y el modelo (316 MB)
    // solo se carga cuando llega una cancion que de verdad lo usa (warmModel)
    statusThread = std::thread ([this] { refreshAiStatus(); });
}

void GravityProcessor::warmModel()
{
    const juce::ScopedLock sl (preloadLock);
    if (preloadThread.joinable()) return;   // ya cargandose / cargado
    preloadThread = std::thread ([] { juce::String e; AiDrums::Separator::shared (e); });
}

void GravityProcessor::refreshAiStatus()
{
    const auto s = AiDrums::status();
    const auto info = AiDrums::missingInfo();
    const juce::ScopedLock sl (lock);
    aiStatusCached = s;
    aiInfoCached = info;
}

GravityProcessor::~GravityProcessor()
{
    onChanged = nullptr;
    activeWorker.store (nullptr);
    if (worker != nullptr) worker->signalThreadShouldExit();
    for (auto& w : retiredWorkers) w->signalThreadShouldExit();
    worker.reset();
    retiredWorkers.clear();
    if (statusThread.joinable()) statusThread.join();
    if (preloadThread.joinable()) preloadThread.join();   // un hilo suelto ejecutaria codigo de una DLL ya descargada
    delete pending.exchange (nullptr);
    delete active;
    int s1, n1, s2, n2;
    retireFifo.prepareToRead (retireFifo.getNumReady(), s1, n1, s2, n2);
    for (int i = 0; i < n1; ++i) delete retired[(size_t) (s1 + i)];
    for (int i = 0; i < n2; ++i) delete retired[(size_t) (s2 + i)];
}

juce::AudioProcessorEditor* GravityProcessor::createEditor() { return new GravityEditor (*this); }

void GravityProcessor::prepareToPlay (double sr, int)
{
    const double old = hostRate.exchange (sr);
    if (std::abs (old - sr) > 0.5)
        publishClip();
}

void GravityProcessor::loadSong (const juce::File& f)
{
    // la cancion nueva arranca al instante: la anterior se avisa de que pare y termina sola en segundo plano
    // (no se espera a que acabe su bloque de IA) y deja de escribir en pantalla.
    if (worker != nullptr)
    {
        worker->signalThreadShouldExit();
        retiredWorkers.push_back (std::move (worker));
    }
    retiredWorkers.erase (std::remove_if (retiredWorkers.begin(), retiredWorkers.end(),
                                          [] (const std::unique_ptr<Worker>& w) { return ! w->isThreadRunning(); }),
                          retiredWorkers.end());
    bool ai;
    { const juce::ScopedLock sl (lock); ai = aiWanted; currentFile = f; }
#if GRAVITY_LITE
    ai = false;   // version ligera: solo analisis rapido, sin IA
#endif
    worker = std::make_unique<Worker> (*this, f, ai);
    activeWorker.store (worker.get());
    worker->startThread();
}

// Boton IA: analisis profundo de TODA la cancion con la IA (mas lento, mas limpio). Corre con prioridad baja para no molestar al DAW.
void GravityProcessor::deepAnalyze()
{
    juce::File f;
    {
        const juce::ScopedLock sl (lock);
        if (deepRunning || status != Status::Ready || ! currentFile.existsAsFile()) return;
        f = currentFile;
    }
    if (AiDrums::status() != AiDrums::Status::Ready) return;
    if (worker != nullptr)
    {
        worker->signalThreadShouldExit();
        retiredWorkers.push_back (std::move (worker));
    }
    retiredWorkers.erase (std::remove_if (retiredWorkers.begin(), retiredWorkers.end(),
                                          [] (const std::unique_ptr<Worker>& w) { return ! w->isThreadRunning(); }),
                          retiredWorkers.end());
    worker = std::make_unique<Worker> (*this, f, true, true);
    activeWorker.store (worker.get());
    worker->startThread (juce::Thread::Priority::low);
}

void GravityProcessor::cancelWork()
{
    if (worker != nullptr) worker->signalThreadShouldExit();
}

GravityProcessor::View GravityProcessor::getView() const
{
    View v;
    const juce::ScopedLock sl (lock);
    v.status = status; v.refining = refining; v.mode = mode; v.aiStatus = aiStatusCached; v.aiError = aiError; v.progress = progress; v.text = text; v.song = songName;
    v.coverage = coverage; v.aiPct = aiPct; v.bpm = bpm; v.aiInfo = aiInfoCached; v.tab = tab; v.clean = clean; v.dark = dark; v.aiWanted = aiWanted;
    v.aiRuntime = AiDrums::runtimeAvailable();
    v.deepRunning = deepRunning; v.deepDone = deepDone;
    for (int t = 0; t < 3; ++t) v.found[t] = slots[(size_t) t].found;
    const auto& s = slots[(size_t) tab];
    v.count = (int) s.c.size();
    v.cur = s.cur;
    if (! s.c.empty())
    {
        const auto& c = s.c[(size_t) juce::jlimit (0, (int) s.c.size() - 1, s.cur)];
        v.wave = c.raw;
        v.marks = c.m;
        v.shotMs = 1000.0 * (double) (c.m.end - c.m.start) / (double) c.raw->buf.sr;
    }
    return v;
}

void GravityProcessor::setTab (int t)
{
    { const juce::ScopedLock sl (lock); tab = juce::jlimit (0, 2, t); }
    publishClip(); preview(); notify();
}

void GravityProcessor::stepCand (int dir)
{
    {
        const juce::ScopedLock sl (lock);
        auto& s = slots[(size_t) tab];
        if (s.c.empty()) return;
        const int n = (int) s.c.size();
        s.cur = ((s.cur + dir) % n + n) % n;
        userTouched = true;
    }
    publishClip(); preview(); notify();
}

void GravityProcessor::setClean (float v)
{
    { const juce::ScopedLock sl (lock); clean = juce::jlimit (0.0f, 1.0f, v); }
    publishClip(); notify();
}

void GravityProcessor::setMarks (const Marks& m)
{
    {
        const juce::ScopedLock sl (lock);
        auto& s = slots[(size_t) tab];
        if (s.c.empty()) return;
        auto& c = s.c[(size_t) s.cur];
        const juce::int64 n = c.raw->length();
        Marks k = m;
        k.start = juce::jlimit<juce::int64> (0, n - kMinHitSamples, k.start);
        k.end = juce::jlimit<juce::int64> (k.start + kMinHitSamples, n, k.end);
        k.fadeStart = juce::jlimit<juce::int64> (k.start, k.end, k.fadeStart);
        c.m = k;
        userTouched = true;
    }
    publishClip(); notify();
}

void GravityProcessor::setDark (bool d) { { const juce::ScopedLock sl (lock); dark = d; } notify(); }
void GravityProcessor::setAiWanted (bool b) { { const juce::ScopedLock sl (lock); aiWanted = b; } refreshAiStatus(); notify(); }

void GravityProcessor::preview (float vel)
{
    triggerGain.store (vel);
    trigger.store (true);
}

void GravityProcessor::publishClip()
{
    const juce::ScopedLock sl (lock);

    // libera lo que el audio ya solto
    int s1, n1, s2, n2;
    retireFifo.prepareToRead (retireFifo.getNumReady(), s1, n1, s2, n2);
    for (int i = 0; i < n1; ++i) delete retired[(size_t) (s1 + i)];
    for (int i = 0; i < n2; ++i) delete retired[(size_t) (s2 + i)];
    retireFifo.finishedRead (n1 + n2);

    const auto& s = slots[(size_t) tab];
    if (s.c.empty()) return;
    const auto& c = s.c[(size_t) juce::jlimit (0, (int) s.c.size() - 1, s.cur)];
    lastOut = finishShot (*c.raw, c.m, clean, tab);
    auto clip = makeClip (lastOut, hostRate.load());
    delete pending.exchange (clip.release());
}

void GravityProcessor::processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals nd;
    buf.clear();

    if (auto* np = pending.exchange (nullptr))
    {
        if (active != nullptr)
        {
            int s1, n1, s2, n2;
            retireFifo.prepareToWrite (1, s1, n1, s2, n2);
            if (n1 > 0) { retired[(size_t) s1] = active; retireFifo.finishedWrite (1); }
            else delete active;   // cola llena (no deberia pasar): se libera aqui
        }
        active = np;
    }
    for (const auto m : midi)
        if (m.getMessage().isNoteOn())
        {
            triggerGain.store (m.getMessage().getFloatVelocity());
            trigger.store (true);
        }
    if (trigger.exchange (false) && active != nullptr)
    {
        playPos = 0; playing = true; playGain = triggerGain.load();
    }
    if (! playing || active == nullptr) return;

    const int n = buf.getNumSamples(), total = active->audio.getNumSamples();
    if (playPos >= total) { playing = false; return; }   // el clip se cambio por uno mas corto mientras sonaba
    const int c = std::min (n, total - playPos);
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
        buf.copyFromWithRamp (ch, 0, active->audio.getReadPointer (std::min (ch, 1)) + playPos, c, playGain, playGain);
    playPos += c;
    if (playPos >= total) playing = false;
}

juce::File GravityProcessor::exportCurrent()
{
    AudioBuf out;
    juce::String name;
    {
        const juce::ScopedLock sl (lock);
        const auto& s = slots[(size_t) tab];
        if (s.c.empty() || lastOut.size() < 2) return {};
        out = lastOut;
        name = typeName (tab) + "_" + juce::String (s.cur + 1).paddedLeft ('0', 2);
    }
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Gravity");
    dir.createDirectory();
    const auto f = dir.getChildFile (name + ".wav");
    f.deleteFile();
    return writeWav24 (f.getFullPathName().toStdString(), out) ? f : juce::File();
}

void GravityProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    juce::ValueTree v ("Gravity");
    {
        const juce::ScopedLock sl (lock);
        v.setProperty ("tab", tab, nullptr);
        v.setProperty ("clean", clean, nullptr);
        v.setProperty ("dark", dark, nullptr);
        v.setProperty ("ai", aiWanted, nullptr);
    }
    juce::MemoryOutputStream mo (dest, false);
    v.writeToStream (mo);
}

void GravityProcessor::setStateInformation (const void* data, int size)
{
    const auto v = juce::ValueTree::readFromData (data, (size_t) size);
    if (! v.isValid()) return;
    const juce::ScopedLock sl (lock);
    tab = 0;   // solo hay KICK
    clean = juce::jlimit (0.0f, 1.0f, (float) (double) v.getProperty ("clean", 1.0));
    dark = (bool) v.getProperty ("dark", false);
    aiWanted = (bool) v.getProperty ("ai", true);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new GravityProcessor(); }
