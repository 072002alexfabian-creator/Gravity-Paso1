#include "PluginProcessor.h"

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
class GravityProcessor::Worker : public juce::Thread
{
public:
    Worker (GravityProcessor& p, juce::File f, bool ai) : juce::Thread ("Gravity analisis"), proc (p), file (std::move (f)), useAi (ai) {}
    ~Worker() override { stopThread (30000); }

    void run() override
    {
        try
        {
            work();
            const juce::ScopedLock sl (proc.lock);
            if (proc.status == Status::Working) { proc.status = Status::Empty; proc.text = {}; }   // cancelado antes de tener resultados
            proc.refining = false;
        }
        catch (const std::exception& e) { fail (juce::String ("Error: ") + e.what()); }
        catch (...) { fail ("Error inesperado al analizar la cancion."); }
        proc.refreshAiStatus();   // tras descargar el modelo o fallar, el estado real cambia
        proc.notify();
    }

private:
    GravityProcessor& proc;
    juce::File file;
    bool useAi;

    bool cancelled() const { return threadShouldExit(); }
    void set (float prog, const juce::String& txt)
    {
        {
            const juce::ScopedLock sl (proc.lock);
            proc.progress = prog;
            proc.text = txt;
        }
        proc.notify();
    }
    void fail (const juce::String& msg)
    {
        const juce::ScopedLock sl (proc.lock);
        proc.status = Status::Error;
        proc.refining = false;
        proc.text = msg;
    }
    static int total (const std::array<Slot, 3>& s) { return (int) (s[0].c.size() + s[1].c.size() + s[2].c.size()); }

    // pone los candidatos en pantalla conservando la pestana y, si se puede, el golpe elegido
    void publish (std::array<Slot, 3> fresh, bool refining, Mode mode, const juce::String& err = {})
    {
        {
            const juce::ScopedLock sl (proc.lock);
            for (int t = 0; t < 3; ++t) fresh[(size_t) t].cur = std::min (proc.slots[(size_t) t].cur, std::max (0, (int) fresh[(size_t) t].c.size() - 1));
            proc.slots = std::move (fresh);
            if (proc.slots[(size_t) proc.tab].c.empty())
                for (int t = 0; t < 3; ++t) if (! proc.slots[(size_t) t].c.empty()) { proc.tab = t; break; }
            proc.status = total (proc.slots) > 0 ? Status::Ready : Status::Error;
            proc.refining = refining;
            proc.mode = mode;
            proc.aiError = err;
            proc.progress = 0.1f;
            proc.text = total (proc.slots) > 0 ? juce::String() : juce::String::fromUTF8 ("No encontré golpes limpios de batería en esta canción.");
        }
        proc.publishClip();
        proc.notify();
    }

    void work()
    {
        {
            const juce::ScopedLock sl (proc.lock);
            proc.status = Status::Working;
            proc.refining = false;
            proc.progress = 0;
            proc.text = U8 ("LEYENDO CANCIÓN");
            proc.songName = file.getFileNameWithoutExtension();
            for (auto& s : proc.slots) s = Slot();
        }
        proc.notify();

        const auto prog = [this] (float v, const juce::String& t) { set (v, t); };
        const auto stop = [this] { return cancelled(); };

        // 0) cache por hash del archivo + parametros
        const bool ai = useAi && AiDrums::runtimeAvailable();
        std::array<Slot, 3> cached;
        const auto keyAi = AudioAnalyzer::cacheKey (file, true), keyFast = AudioAnalyzer::cacheKey (file, false);
        if (ai && AudioAnalyzer::loadCache (keyAi, cached)) { publish (std::move (cached), false, Mode::AiDone); return; }
        const bool haveFast = AudioAnalyzer::loadCache (keyFast, cached);
        if (haveFast && ! ai) { publish (std::move (cached), false, useAi ? Mode::NoRuntime : Mode::Classic); return; }

        AudioBuf song;
        juce::String err;
        if (! AudioAnalyzer::decode (file, song, stop, prog, err))
        {
            if (! cancelled()) fail (err);
            return;
        }

        // 1) via rapida: tramo inicial, separacion clasica. Puebla KICK / SNARE / CLAP de inmediato.
        if (! haveFast)
        {
            set (0.09f, U8 ("AISLANDO PERCUSIÓN"));
            cached = AudioAnalyzer::fastPass (song, 20.0);
            if (cancelled()) return;
            AudioAnalyzer::saveCache (keyFast, cached);
        }
        publish (cached, ai, ! useAi ? Mode::Classic : (ai ? Mode::AiRunning : Mode::NoRuntime));
        if (! ai) return;

        // 2) refinado con IA en segundo plano (cancelable). Si falla o se cancela, se conserva la via rapida.
        juce::String note;
        std::array<Slot, 3> refined;
        const bool ok = AudioAnalyzer::refine (song, refined, stop, [this] (float v, const juce::String& t) { set (v, t); }, note);
        if (cancelled())
        {
            const juce::ScopedLock sl (proc.lock);
            proc.refining = false;
            proc.mode = Mode::AiFailed;
            proc.aiError = juce::String::fromUTF8 ("cancelada");
            proc.text = {};
            return;
        }
        if (ok)
        {
            AudioAnalyzer::saveCache (keyAi, refined);
            publish (std::move (refined), false, Mode::AiDone);
        }
        else
        {
            const juce::ScopedLock sl (proc.lock);
            proc.refining = false;
            proc.mode = Mode::AiFailed;   // se conservan los candidatos de la via clasica, pero rotulados como tales
            proc.aiError = note.isEmpty() ? juce::String::fromUTF8 ("sin resultados de la IA") : note;
        }
    }
};

// ======================================================================= procesador
GravityProcessor::GravityProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
    AudioAnalyzer::installFft();   // una sola FFT (juce::dsp::FFT) para detectar y clasificar
    refreshAiStatus();
}

void GravityProcessor::refreshAiStatus()
{
    const auto s = AiDrums::status();
    const juce::ScopedLock sl (lock);
    aiStatusCached = s;
}

GravityProcessor::~GravityProcessor()
{
    onChanged = nullptr;
    worker.reset();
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
    {
        const juce::ScopedLock sl (lock);
        if (status == Status::Working && ! refining) return;   // leyendo / aislando por primera vez
    }
    worker.reset();   // si seguia refinando con IA, se cancela y se empieza con la nueva cancion
    bool ai;
    { const juce::ScopedLock sl (lock); ai = aiWanted; }
    worker = std::make_unique<Worker> (*this, f, ai);
    worker->startThread();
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
    v.tab = tab; v.clean = clean; v.dark = dark; v.aiWanted = aiWanted;
    v.aiRuntime = AiDrums::runtimeAvailable();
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
    tab = juce::jlimit (0, 2, (int) v.getProperty ("tab", 0));
    clean = juce::jlimit (0.0f, 1.0f, (float) (double) v.getProperty ("clean", 1.0));
    dark = (bool) v.getProperty ("dark", false);
    aiWanted = (bool) v.getProperty ("ai", true);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new GravityProcessor(); }
