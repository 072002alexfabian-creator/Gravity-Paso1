#include "PluginProcessor.h"

#include "AiDrums.h"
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
            if (threadShouldExit())
            {
                const juce::ScopedLock sl (proc.lock);
                if (proc.status == Status::Working) { proc.status = Status::Empty; proc.text = {}; }
                proc.notify();
            }
        }
        catch (const std::exception& e) { fail (juce::String ("Error: ") + e.what()); }
        catch (...) { fail ("Error inesperado al analizar la cancion."); }
    }

private:
    GravityProcessor& proc;
    juce::File file;
    bool useAi;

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
        {
            const juce::ScopedLock sl (proc.lock);
            proc.status = Status::Error;
            proc.text = msg;
        }
        proc.notify();
    }

    bool decode (AudioBuf& song)
    {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (file));
        if (rd == nullptr || rd->lengthInSamples <= 0)
        {
            fail ("No pude leer el archivo. Usa WAV, MP3 o FLAC.");
            return false;
        }
        const juce::int64 n = rd->lengthInSamples;
        juce::AudioBuffer<float> in ((int) std::max<unsigned> (2, rd->numChannels), (int) n);
        const int chunk = 1 << 18;
        for (juce::int64 pos = 0; pos < n; pos += chunk)
        {
            if (threadShouldExit()) return false;
            const int c = (int) std::min<juce::int64> (chunk, n - pos);
            juce::AudioBuffer<float> tmp (in.getNumChannels(), c);
            rd->read (&tmp, 0, c, pos, true, true);
            if (rd->numChannels < 2) tmp.copyFrom (1, 0, tmp, 0, 0, c);
            for (int ch = 0; ch < in.getNumChannels(); ++ch) in.copyFrom (ch, (int) pos, tmp, ch, 0, c);
            set (0.08f * (float) pos / (float) n, U8 ("LEYENDO CANCIÓN"));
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
        return true;
    }

    void work()
    {
        {
            const juce::ScopedLock sl (proc.lock);
            proc.status = Status::Working;
            proc.progress = 0;
            proc.text = U8 ("LEYENDO CANCIÓN");
            proc.songName = file.getFileNameWithoutExtension();
            for (auto& s : proc.slots) s = Slot();
        }
        proc.notify();

        AudioBuf song;
        if (! decode (song)) return;
        if (song.seconds() < 1.0) { fail (U8 ("La canción es demasiado corta.")); return; }

        const auto wins = chooseDrumWindows (song, 3, 8.0);
        std::vector<DrumHit> all;
        juce::String aiNote;
        const bool ai = useAi && AiDrums::runtimeAvailable();
        if (useAi && ! ai) aiNote = "SIN IA";

        for (size_t w = 0; w < wins.size(); ++w)
        {
            if (threadShouldExit()) return;
            const float base = 0.10f + 0.80f * (float) w / (float) wins.size();
            const float span = 0.80f / (float) wins.size();
            AudioBuf seg;
            seg.sr = song.sr;
            const size_t a = (size_t) (wins[w].first * song.sr), len = (size_t) (wins[w].second * song.sr);
            const size_t n = std::min (len, song.l.size() > a ? song.l.size() - a : (size_t) 0);
            seg.l.assign (song.l.begin() + (long) a, song.l.begin() + (long) (a + n));
            seg.r.assign (song.r.begin() + (long) a, song.r.begin() + (long) (a + n));

            AudioBuf stem;
            bool got = false;
            if (ai)
            {
                juce::String err;
                set (base, U8 ("AISLANDO BATERÍA"));
                got = AiDrums::separate (seg, stem, [&] (float v)
                {
                    set (base + span * v, U8 ("AISLANDO BATERÍA ") + juce::String ((int) std::round ((base + span * v) * 100.0f)) + " %");
                    return ! threadShouldExit();
                }, err);
                if (! got) aiNote = U8 ("IA FALLÓ: ") + err;
            }
            if (! got)
            {
                set (base, U8 ("AISLANDO PERCUSIÓN"));
                stem = separateHPSS (seg, nullptr).perc;
            }
            auto hits = analyzeDrumHits (stem, wins[w].first);
            for (auto& h : hits) all.push_back (std::move (h));
        }
        if (threadShouldExit()) return;

        std::array<Slot, 3> fresh;
        for (int t = 0; t < 3; ++t)
        {
            int found = 0;
            const auto best = pickBest (all, (SoundType) t, 5, &found);
            fresh[(size_t) t].found = found;
            for (const auto& h : best)
            {
                Cand c;
                c.raw = std::make_shared<Wave>();
                c.raw->buf = h.shot;
                c.raw->build();
                c.timeSec = h.timeSec;
                c.score = h.clean;
                c.m = defaultMarks (*c.raw);
                fresh[(size_t) t].c.push_back (std::move (c));
            }
        }
        const bool empty = fresh[0].c.empty() && fresh[1].c.empty() && fresh[2].c.empty();
        {
            const juce::ScopedLock sl (proc.lock);
            proc.slots = std::move (fresh);
            if (proc.slots[(size_t) proc.tab].c.empty())
                for (int t = 0; t < 3; ++t) if (! proc.slots[(size_t) t].c.empty()) { proc.tab = t; break; }
            proc.status = empty ? Status::Error : Status::Ready;
            proc.progress = 1;
            proc.text = empty ? juce::String (U8 ("No encontré golpes limpios de batería en esta canción.")) : aiNote;
        }
        proc.publishClip();
        proc.notify();
    }
};

// ======================================================================= procesador
GravityProcessor::GravityProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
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
        if (status == Status::Working) return;
    }
    worker.reset();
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
    v.status = status; v.progress = progress; v.text = text; v.song = songName;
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
void GravityProcessor::setAiWanted (bool b) { { const juce::ScopedLock sl (lock); aiWanted = b; } notify(); }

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
