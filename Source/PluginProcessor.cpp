#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <algorithm>
#include <cmath>
#include <limits>

using gravity::Hit;
using gravity::Slot;
using gravity::Source;

//==============================================================================
// Decodificacion en un hilo secundario. Nunca toca el estado del procesador:
// al terminar entrega el resultado al hilo de mensajes con callAsync.
class GravityProcessor::LoadJob : public juce::ThreadPoolJob
{
public:
    LoadJob (GravityProcessor& o, juce::File f, std::shared_ptr<std::atomic<bool>> aliveToken, int gen)
        : juce::ThreadPoolJob ("Gravity decode"), owner (o), file (std::move (f)),
          token (std::move (aliveToken)), generation (gen) {}

    JobStatus runJob() override
    {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();   // WAV, FLAC, MP3 (JUCE_USE_MP3AUDIOFORMAT=1), AIFF, OGG

        std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
        if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
        {
            post (nullptr, "No se pudo leer el archivo (formato no compatible).");
            return jobHasFinished;
        }

        const juce::int64 maxIn = (juce::int64) (reader->sampleRate * 720.0);   // tope: 12 minutos
        const juce::int64 len = std::min<juce::int64> (reader->lengthInSamples, maxIn);
        if (len > (juce::int64) std::numeric_limits<int>::max() / 2)
        {
            post (nullptr, "Archivo demasiado largo.");
            return jobHasFinished;
        }

        juce::AudioBuffer<float> raw (2, (int) len);
        raw.clear();
        constexpr int chunk = 65536;
        juce::AudioBuffer<float> tmp (2, chunk);
        for (juce::int64 pos = 0; pos < len; pos += chunk)
        {
            if (shouldExit())
                return jobHasFinished;

            const int m = (int) std::min<juce::int64> (chunk, len - pos);
            tmp.clear();
            reader->read (&tmp, 0, m, pos, true, true);
            if (reader->numChannels < 2)
                tmp.copyFrom (1, 0, tmp, 0, 0, m);
            raw.copyFrom (0, (int) pos, tmp, 0, 0, m);
            raw.copyFrom (1, (int) pos, tmp, 1, 0, m);
        }

        auto src = std::make_shared<Source>();
        src->name = file.getFileNameWithoutExtension();

        if (std::abs (reader->sampleRate - gravity::kRate) < 0.5)
        {
            src->audio = std::move (raw);
        }
        else
        {
            const double ratio = reader->sampleRate / gravity::kRate;
            const int nOut = std::max (1, (int) ((double) len / ratio));
            src->audio.setSize (2, nOut);
            src->audio.clear();
            for (int ch = 0; ch < 2; ++ch)
            {
                if (shouldExit())
                    return jobHasFinished;
                juce::LagrangeInterpolator li;
                li.process (ratio, raw.getReadPointer (ch), src->audio.getWritePointer (ch), nOut);
            }
        }

        // picos por bloques para dibujar la onda sin recorrer toda la cancion
        const int n = src->audio.getNumSamples();
        const int nb = (n + gravity::kPeakBin - 1) / gravity::kPeakBin;
        src->pkMin.assign ((size_t) nb, 0.0f);
        src->pkMax.assign ((size_t) nb, 0.0f);
        const float* l = src->audio.getReadPointer (0);
        const float* r = src->audio.getReadPointer (1);
        for (int b = 0; b < nb; ++b)
        {
            float lo = 1.0e9f, hi = -1.0e9f;
            const int i1 = std::min (n, (b + 1) * gravity::kPeakBin);
            for (int i = b * gravity::kPeakBin; i < i1; ++i)
            {
                const float m = 0.5f * (l[i] + r[i]);
                lo = std::min (lo, m);
                hi = std::max (hi, m);
            }
            src->pkMin[(size_t) b] = lo;
            src->pkMax[(size_t) b] = hi;
        }

        if (shouldExit())
            return jobHasFinished;

        src->onsets = gravity::detectOnsets (src->audio, 16);
        post (src, {});
        return jobHasFinished;
    }

private:
    void post (std::shared_ptr<Source> src, const juce::String& err)
    {
        auto tok = token;
        auto* o = &owner;
        const int g = generation;
        juce::MessageManager::callAsync ([tok, o, g, src, err]
        {
            if (tok->load())
                o->finishLoad (src, g, err);
        });
    }

    GravityProcessor& owner;
    juce::File file;
    std::shared_ptr<std::atomic<bool>> token;
    int generation;
};

//==============================================================================
GravityProcessor::GravityProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
}

GravityProcessor::~GravityProcessor()
{
    alive->store (false);
    pool.removeAllJobs (true, 5000);
    delete pending.exchange (nullptr);
    drainRetired();
    delete active;
    active = nullptr;
}

bool GravityProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void GravityProcessor::prepareToPlay (double sampleRate, int)
{
    if (sampleRate > 0.0)
        hostRate.store (sampleRate);

    // se vuelve a renderizar el clip a la nueva frecuencia, en el hilo de mensajes
    auto tok = alive;
    auto* self = this;
    juce::MessageManager::callAsync ([tok, self]
    {
        if (tok->load())
            self->publishClip();
    });
}

//==============================================================================
// Hilo de audio: sin reservas, sin bloqueos, sin liberar memoria.
void GravityProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();

    // adoptar un clip nuevo (si hay sitio en la cola de devolucion)
    if (retireFifo.getFreeSpace() > 0)
    {
        if (auto* p = pending.exchange (nullptr))
        {
            if (active != nullptr)
            {
                int s1, n1, s2, n2;
                retireFifo.prepareToWrite (1, s1, n1, s2, n2);
                retireSlots[s1] = active;
                retireFifo.finishedWrite (1);
            }
            active = p;
            if (playing && playPos >= active->audio.getNumSamples())
                playing = false;
        }
    }

    const int numSamples = buffer.getNumSamples();
    int cursor = 0;

    auto render = [&] (int from, int to)
    {
        if (! playing || active == nullptr || to <= from)
            return;
        const auto& a = active->audio;
        const int avail = a.getNumSamples() - playPos;
        const int m = std::min (to - from, avail);
        if (m <= 0)
        {
            playing = false;
            return;
        }
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            float* out = buffer.getWritePointer (ch) + from;
            const float* in = a.getReadPointer (std::min (ch, a.getNumChannels() - 1)) + playPos;
            for (int i = 0; i < m; ++i)
                out[i] += in[i] * voiceGain;
        }
        playPos += m;
        if (playPos >= a.getNumSamples())
            playing = false;
    };

    if (previewFlag.exchange (false))
    {
        playPos = 0;
        playing = active != nullptr;
        voiceGain = 1.0f;
    }

    for (const auto metadata : midi)
    {
        const auto msg = metadata.getMessage();
        if (msg.isNoteOn())
        {
            const int at = juce::jlimit (0, numSamples, metadata.samplePosition);
            render (cursor, at);
            cursor = at;
            playPos = 0;
            playing = active != nullptr;
            voiceGain = msg.getFloatVelocity();
        }
    }
    render (cursor, numSamples);

    playPosShown.store (playing ? playPos : -1, std::memory_order_relaxed);
}

//==============================================================================
juce::AudioProcessorEditor* GravityProcessor::createEditor()
{
    return new GravityEditor (*this);
}

void GravityProcessor::drainRetired()
{
    const int ready = retireFifo.getNumReady();
    if (ready <= 0)
        return;
    int s1, n1, s2, n2;
    retireFifo.prepareToRead (ready, s1, n1, s2, n2);
    for (int i = 0; i < n1; ++i)
        delete retireSlots[s1 + i];
    for (int i = 0; i < n2; ++i)
        delete retireSlots[s2 + i];
    retireFifo.finishedRead (n1 + n2);
}

void GravityProcessor::publishClip()
{
    drainRetired();
    if (source == nullptr)
        return;
    auto& sl = slots[(size_t) activeSlot];
    if (sl.hits.empty())
        return;

    const int idx = juce::jlimit (0, (int) sl.hits.size() - 1, sl.cur);
    auto* c = new gravity::Clip();
    c->audio = gravity::renderHit (*source, sl.hits[(size_t) idx], sl.clean, hostRate.load());
    delete pending.exchange (c);   // si el audio no llego a tomar el anterior, es seguro borrarlo
}

//==============================================================================
void GravityProcessor::loadFile (const juce::File& f)
{
    filePath = f.getFullPathName();
    loading = true;
    lastError = {};
    const int gen = ++loadGen;
    pool.removeAllJobs (true, 3000);
    pool.addJob (new LoadJob (*this, f, alive, gen), true);
    sendChangeMessage();
}

void GravityProcessor::finishLoad (std::shared_ptr<Source> src, int generation, const juce::String& error)
{
    if (generation != loadGen.load())
        return;

    loading = false;
    if (src == nullptr)
    {
        lastError = error;
        sendChangeMessage();
        return;
    }

    source = std::move (src);
    lastError = {};
    buildDefaultHits();

    if (restoreState.isValid())
    {
        const auto n = source->length();
        for (int i = 0; i < 3 && i < restoreState.getNumChildren(); ++i)
        {
            const auto child = restoreState.getChild (i);
            Slot& sl = slots[(size_t) i];
            sl.clean = juce::jlimit (0.0f, 1.0f, (float) (double) child.getProperty ("clean", 1.0));

            std::vector<Hit> hits;
            const auto tokens = juce::StringArray::fromTokens (child.getProperty ("hits").toString(), ";", "");
            for (const auto& t : tokens)
            {
                const auto v = juce::StringArray::fromTokens (t, ",", "");
                if (v.size() != 3)
                    continue;
                Hit h;
                h.start = v[0].getLargeIntValue();
                h.fadeStart = v[1].getLargeIntValue();
                h.end = v[2].getLargeIntValue();
                if (h.start >= 0 && h.end <= n && h.end - h.start >= gravity::kMinHitSamples
                    && h.fadeStart >= h.start && h.fadeStart <= h.end)
                    hits.push_back (h);
            }
            if (! hits.empty())
            {
                sl.hits = std::move (hits);
                sl.cur = juce::jlimit (0, (int) sl.hits.size() - 1, (int) child.getProperty ("cur", 0));
            }
        }
        restoreState = juce::ValueTree();
    }

    publishClip();
    sendChangeMessage();
}

void GravityProcessor::buildDefaultHits()
{
    const auto& s = *source;
    const juce::int64 n = s.length();
    const float* l = s.audio.getReadPointer (0);
    const float* r = s.audio.getReadPointer (1);

    float peak = 0.0f;
    for (juce::int64 i = 0; i < n; ++i)
        peak = std::max (peak, std::abs (0.5f * (l[i] + r[i])));

    std::vector<Hit> hits;
    auto finish = [] (Hit& h)
    {
        h.fadeStart = h.start + (juce::int64) (0.4 * (double) (h.end - h.start));
    };

    if (n <= (juce::int64) (2.0 * gravity::kRate) || s.onsets.empty())
    {
        // muestra suelta: del primer sonido audible hasta el final de la cola
        juce::int64 first = 0, last = n - 1;
        const float thrStart = peak * 0.01f, thrEnd = peak * 0.003f;
        for (juce::int64 i = 0; i < n; ++i)
            if (std::abs (0.5f * (l[i] + r[i])) > thrStart) { first = i; break; }
        for (juce::int64 i = n - 1; i > first; --i)
            if (std::abs (0.5f * (l[i] + r[i])) > thrEnd) { last = i; break; }

        Hit h;
        h.start = gravity::snapToZeroCrossing (s.audio, std::max<juce::int64> (0, first - 88), 200);
        h.end = std::min<juce::int64> (n, std::max (h.start + gravity::kMinHitSamples, last + 1));
        if (n > (juce::int64) (2.0 * gravity::kRate))   // cancion sin transitorios claros
            h.end = std::min<juce::int64> (n, h.start + 11025);
        finish (h);
        hits.push_back (h);
    }
    else
    {
        for (size_t k = 0; k < s.onsets.size(); ++k)
        {
            Hit h;
            h.start = gravity::snapToZeroCrossing (s.audio, std::max<juce::int64> (0, s.onsets[k] - 110), 200);
            const juce::int64 nextO = (k + 1 < s.onsets.size()) ? s.onsets[k + 1] : n;
            h.end = std::min<juce::int64> ({ n, h.start + 11025, nextO - 220 });
            if (h.end - h.start < 2000)
                h.end = std::min<juce::int64> (n, h.start + 2000);
            if (h.end - h.start < gravity::kMinHitSamples)
                continue;
            finish (h);
            hits.push_back (h);
        }
        if (hits.empty())
        {
            Hit h;
            h.start = 0;
            h.end = std::min<juce::int64> (n, 11025);
            finish (h);
            hits.push_back (h);
        }
    }

    for (auto& sl : slots)
    {
        sl.hits = hits;
        sl.cur = 0;
    }
}

//==============================================================================
Hit& GravityProcessor::currentHit()
{
    auto& sl = slots[(size_t) activeSlot];
    return sl.hits[(size_t) juce::jlimit (0, (int) sl.hits.size() - 1, sl.cur)];
}

Hit GravityProcessor::getHit() const
{
    const auto& sl = slots[(size_t) activeSlot];
    if (sl.hits.empty())
        return {};
    return sl.hits[(size_t) juce::jlimit (0, (int) sl.hits.size() - 1, sl.cur)];
}

int GravityProcessor::getHitCount() const { return (int) slots[(size_t) activeSlot].hits.size(); }
int GravityProcessor::getHitIndex() const { return slots[(size_t) activeSlot].cur; }

void GravityProcessor::setActiveSlot (int i)
{
    activeSlot = juce::jlimit (0, 2, i);
    publishClip();
    sendChangeMessage();
}

void GravityProcessor::stepHit (int delta)
{
    auto& sl = slots[(size_t) activeSlot];
    if (sl.hits.empty())
        return;
    sl.cur = juce::jlimit (0, (int) sl.hits.size() - 1, sl.cur + delta);
    publishClip();
    sendChangeMessage();
}

void GravityProcessor::setClean (float v)
{
    slots[(size_t) activeSlot].clean = juce::jlimit (0.0f, 1.0f, v);
    publishClip();
    sendChangeMessage();
}

void GravityProcessor::setDark (bool d)
{
    dark = d;
    sendChangeMessage();
}

void GravityProcessor::moveMarker (Marker m, juce::int64 pos)
{
    if (source == nullptr || slots[(size_t) activeSlot].hits.empty())
        return;

    Hit& h = currentHit();
    const juce::int64 n = source->length();

    switch (m)
    {
        case Marker::Start:
        {
            pos = gravity::snapToZeroCrossing (source->audio, pos, 441);
            pos = juce::jlimit<juce::int64> (0, std::max<juce::int64> (0, h.end - gravity::kMinHitSamples), pos);
            h.start = pos;
            h.fadeStart = juce::jlimit (h.start, h.end, h.fadeStart);
            break;
        }
        case Marker::End:
        {
            pos = gravity::snapToZeroCrossing (source->audio, pos, 441);
            const juce::int64 lo = h.start + gravity::kMinHitSamples;
            const juce::int64 hi = std::max (lo, std::min (n, h.start + gravity::kMaxHitSamples));
            pos = juce::jlimit (lo, hi, pos);
            h.end = pos;
            h.fadeStart = juce::jlimit (h.start, h.end, h.fadeStart);
            break;
        }
        case Marker::Fade:
            h.fadeStart = juce::jlimit (h.start, h.end, pos);
            break;
    }

    publishClip();
    sendChangeMessage();
}

//==============================================================================
juce::File GravityProcessor::exportCurrentHit()
{
    if (source == nullptr || slots[(size_t) activeSlot].hits.empty())
        return {};

    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Gravity");
    if (! dir.createDirectory().wasOk())
        return {};

    // limpieza de exportaciones antiguas (mas de 24 h)
    const auto limit = juce::Time::getCurrentTime() - juce::RelativeTime::hours (24.0);
    for (const auto& old : dir.findChildFiles (juce::File::findFiles, false, "*.wav"))
        if (old.getLastModificationTime() < limit)
            old.deleteFile();

    static const char* names[3] = { "Kick", "Snare", "Clap" };
    const Hit h = getHit();
    const int ms = (int) std::lround ((double) (h.end - h.start) * 1000.0 / gravity::kRate);
    const auto name = juce::String ("Gravity_") + names[activeSlot] + "_" + juce::String (getHitIndex() + 1)
                      + "_" + juce::String (ms) + "ms_" + juce::String (++exportCounter) + ".wav";
    const auto file = dir.getChildFile (name);

    const auto buf = gravity::renderHit (*source, h, slots[(size_t) activeSlot].clean, gravity::kRate);
    return gravity::writeWav24 (file, buf, gravity::kRate) ? file : juce::File();
}

//==============================================================================
void GravityProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    juce::ValueTree v ("GRAVITY");
    v.setProperty ("file", filePath, nullptr);
    v.setProperty ("slot", activeSlot, nullptr);
    v.setProperty ("dark", dark, nullptr);
    for (const auto& sl : slots)
    {
        juce::ValueTree c ("SLOT");
        c.setProperty ("clean", (double) sl.clean, nullptr);
        c.setProperty ("cur", sl.cur, nullptr);
        juce::String hs;
        for (const auto& h : sl.hits)
            hs << juce::String (h.start) << "," << juce::String (h.fadeStart) << "," << juce::String (h.end) << ";";
        c.setProperty ("hits", hs, nullptr);
        v.addChild (c, -1, nullptr);
    }
    if (auto xml = v.createXml())
        copyXmlToBinary (*xml, dest);
}

void GravityProcessor::setStateInformation (const void* data, int size)
{
    auto xml = getXmlFromBinary (data, size);
    if (xml == nullptr)
        return;
    auto v = juce::ValueTree::fromXml (*xml);
    if (! v.hasType ("GRAVITY"))
        return;

    activeSlot = juce::jlimit (0, 2, (int) v.getProperty ("slot", 0));
    dark = (bool) v.getProperty ("dark", true);
    const juce::File f (v.getProperty ("file").toString());
    if (f.existsAsFile())
    {
        restoreState = v;
        loadFile (f);
    }
    else
    {
        sendChangeMessage();
    }
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new GravityProcessor();
}
