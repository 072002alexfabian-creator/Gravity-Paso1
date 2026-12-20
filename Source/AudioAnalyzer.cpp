#include "AudioAnalyzer.h"

#include <algorithm>
#include <cmath>

#include "AiDrums.h"
#include "../engine/internal.h"
#include "../engine/oneshot.h"

using namespace gravity;

static constexpr int kCacheVersion = 4;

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
    juce::AudioBuffer<float> in (2, (int) n);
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
        progress (0.08f * (float) pos / (float) n, juce::String::fromUTF8 ("LEYENDO CANCIÓN"));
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

std::array<Slot, 3> AudioAnalyzer::pick (const std::vector<DrumHit>& all)
{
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
    return fresh;
}

static AudioBuf slice (const AudioBuf& song, double t0, double dur)
{
    AudioBuf seg;
    seg.sr = song.sr;
    const size_t a = std::min (song.l.size(), (size_t) (t0 * song.sr));
    const size_t n = std::min ((size_t) (dur * song.sr), song.l.size() - a);
    seg.l.assign (song.l.begin() + (long) a, song.l.begin() + (long) (a + n));
    seg.r.assign (song.r.begin() + (long) a, song.r.begin() + (long) (a + n));
    return seg;
}

std::array<Slot, 3> AudioAnalyzer::fastPass (const AudioBuf& song, double seconds)
{
    const auto wins = chooseDrumWindows (song, 1, seconds);
    std::vector<DrumHit> all;
    for (const auto& w : wins)
    {
        const AudioBuf seg = slice (song, w.first, w.second);
        const AudioBuf stem = separateHPSS (seg, nullptr).perc;
        auto h = analyzeDrumHits (stem, w.first);
        for (auto& x : h) all.push_back (std::move (x));
    }
    return pick (all);
}

bool AudioAnalyzer::refine (const AudioBuf& song, std::array<Slot, 3>& out, const Cancel& cancel, const Progress& progress, juce::String& note)
{
    if (! AiDrums::runtimeAvailable())
    {
        note = "ONNX Runtime no disponible en este build";
        return false;
    }
    const auto wins = chooseDrumWindows (song, 3, 8.0);
    std::vector<DrumHit> all;
    for (size_t w = 0; w < wins.size(); ++w)
    {
        if (cancel()) return false;
        const float base = 0.10f + 0.85f * (float) w / (float) wins.size(), span = 0.85f / (float) wins.size();
        const AudioBuf seg = slice (song, wins[w].first, wins[w].second);
        AudioBuf stem;
        juce::String err;
        progress (base, juce::String::fromUTF8 ("AISLANDO BATERÍA"));
        const bool ok = AiDrums::separate (seg, stem, [&] (float v)
        {
            progress (base + span * v, juce::String::fromUTF8 ("AISLANDO BATERÍA"));
            return ! cancel();
        }, err);
        if (cancel()) return false;
        if (! ok)
        {
            note = err;
            return false;
        }
        auto h = analyzeDrumHits (stem, wins[w].first);
        for (auto& x : h) all.push_back (std::move (x));
    }
    out = pick (all);
    return out[0].c.size() + out[1].c.size() + out[2].c.size() > 0;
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
    const juce::MD5 h (f);   // MD5 vive en juce_core (SHA256 pide el modulo juce_cryptography)
    return h.toHexString() + "_" + juce::String (f.getSize()) + "_ai" + juce::String (ai ? 1 : 0) + "_v" + juce::String (kCacheVersion);
}

void AudioAnalyzer::saveCache (const juce::String& key, const std::array<Slot, 3>& slots)
{
    const auto f = cacheDir().getChildFile (key + ".gcache");
    f.deleteFile();
    juce::FileOutputStream os (f);
    if (! os.openedOk()) return;
    os.writeInt (0x47524131);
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
}

bool AudioAnalyzer::loadCache (const juce::String& key, std::array<Slot, 3>& out)
{
    const auto f = cacheDir().getChildFile (key + ".gcache");
    if (! f.existsAsFile()) return false;
    juce::FileInputStream is (f);
    if (! is.openedOk() || is.readInt() != 0x47524131) return false;
    std::array<Slot, 3> tmp;
    for (auto& s : tmp)
    {
        s.found = is.readInt();
        const int n = is.readInt();
        if (n < 0 || n > 16) return false;
        for (int i = 0; i < n; ++i)
        {
            Cand c;
            c.timeSec = is.readDouble();
            c.score = is.readFloat();
            c.raw = std::make_shared<Wave>();
            c.raw->buf.sr = is.readInt();
            const juce::int64 len = is.readInt64();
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
    return true;
}
