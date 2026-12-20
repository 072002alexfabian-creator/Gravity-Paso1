#include "Common.h"

#include <algorithm>
#include <cmath>

namespace gravity
{
juce::int64 snapToZeroCrossing (const juce::AudioBuffer<float>& b, juce::int64 pos, int radius)
{
    const juce::int64 n = b.getNumSamples();
    if (n < 2 || b.getNumChannels() < 1)
        return pos;

    pos = juce::jlimit<juce::int64> (0, n - 1, pos);
    const float* l = b.getReadPointer (0);
    const float* r = b.getReadPointer (b.getNumChannels() > 1 ? 1 : 0);
    auto mono = [&] (juce::int64 i) { return 0.5f * (l[i] + r[i]); };

    for (int d = 0; d <= radius; ++d)
    {
        for (int sgn = -1; sgn <= 1; sgn += 2)
        {
            const juce::int64 i = pos + (juce::int64) sgn * d;
            if (i < 0 || i >= n - 1)
                continue;
            const float a = mono (i), c = mono (i + 1);
            if (a == 0.0f)
                return i;
            if ((a < 0.0f) != (c < 0.0f))
                return std::abs (a) <= std::abs (c) ? i : i + 1;
        }
    }
    return pos;
}

std::vector<juce::int64> detectOnsets (const juce::AudioBuffer<float>& b, int maxCount)
{
    const int hop = 128, win = 256;
    const int n = b.getNumSamples();
    std::vector<juce::int64> result;
    if (n < win * 4 || b.getNumChannels() < 1)
        return result;

    const float* l = b.getReadPointer (0);
    const float* r = b.getReadPointer (b.getNumChannels() > 1 ? 1 : 0);
    const int frames = (n - win) / hop + 1;

    std::vector<float> e ((size_t) frames);
    float maxE = -200.0f;
    for (int f = 0; f < frames; ++f)
    {
        double acc = 0.0;
        const int s0 = f * hop;
        for (int i = 0; i < win; ++i)
        {
            const float m = 0.5f * (l[s0 + i] + r[s0 + i]);
            acc += (double) m * m;
        }
        e[(size_t) f] = 10.0f * std::log10 ((float) (acc / win) + 1.0e-9f);
        maxE = std::max (maxE, e[(size_t) f]);
    }

    std::vector<float> flux ((size_t) frames, 0.0f);
    for (int f = 4; f < frames; ++f)
    {
        const float ref = std::max ({ e[(size_t) f - 1], e[(size_t) f - 2], e[(size_t) f - 3], e[(size_t) f - 4] });
        flux[(size_t) f] = std::max (0.0f, e[(size_t) f] - ref);
    }

    struct Cand { int frame; float strength; };
    std::vector<Cand> cands;
    for (int f = 4; f < frames - 1; ++f)
    {
        const float x = flux[(size_t) f];
        if (x >= 6.0f && x >= flux[(size_t) f - 1] && x >= flux[(size_t) f + 1] && e[(size_t) f] > maxE - 40.0f)
            cands.push_back ({ f, x });
    }
    std::sort (cands.begin(), cands.end(), [] (const Cand& a, const Cand& c) { return a.strength > c.strength; });

    const int minGap = (int) (0.12 * kRate) / hop;       // 120 ms entre golpes
    std::vector<int> picked;
    for (const auto& c : cands)
    {
        bool ok = true;
        for (int p : picked)
            if (std::abs (p - c.frame) < minGap) { ok = false; break; }
        if (! ok)
            continue;
        picked.push_back (c.frame);
        if ((int) picked.size() >= maxCount)
            break;
    }
    std::sort (picked.begin(), picked.end());
    for (int f : picked)
        result.push_back ((juce::int64) f * hop);
    return result;
}

juce::AudioBuffer<float> renderHit (const Source& s, const Hit& h, float clean, double outRate)
{
    const juce::int64 srcLen = s.length();
    juce::int64 n64 = juce::jlimit<juce::int64> (0, kMaxHitSamples, h.end - h.start);
    if (h.start < 0 || h.start >= srcLen)
        n64 = 0;
    else
        n64 = std::min<juce::int64> (n64, srcLen - h.start);
    const int n = (int) n64;

    juce::AudioBuffer<float> b (2, std::max (n, 1));
    b.clear();
    if (n < 2)
        return b;

    for (int ch = 0; ch < 2; ++ch)
        b.copyFrom (ch, 0, s.audio, std::min (ch, s.audio.getNumChannels() - 1), (int) h.start, n);

    // micro-fade-in de 1.5 ms (coseno elevado)
    const int fin = std::min (n / 4, (int) std::lround (0.0015 * kRate));
    for (int i = 0; i < fin; ++i)
    {
        const float g = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * (float) i / (float) fin);
        b.setSample (0, i, b.getSample (0, i) * g);
        b.setSample (1, i, b.getSample (1, i) * g);
    }

    // fade-out: potencia (1-t)^p, p = 1 (lineal) .. 4 (exponencial)
    const int fs = (int) juce::jlimit<juce::int64> (0, n - 1, h.fadeStart - h.start);
    const int tail = n - fs;
    const float p = 1.0f + 3.0f * juce::jlimit (0.0f, 1.0f, clean);
    for (int i = fs; i < n; ++i)
    {
        const float t = (float) (i - fs) / (float) tail;
        const float g = std::pow (1.0f - t, p);
        b.setSample (0, i, b.getSample (0, i) * g);
        b.setSample (1, i, b.getSample (1, i) * g);
    }
    b.setSample (0, n - 1, 0.0f);
    b.setSample (1, n - 1, 0.0f);

    if (std::abs (outRate - kRate) < 1.0 || outRate <= 0.0)
        return b;

    // remuestreo a la frecuencia del anfitrion (solo para audicion)
    const double ratio = kRate / outRate;
    const int nOut = std::max (1, (int) std::ceil ((double) n / ratio));
    juce::AudioBuffer<float> out (2, nOut);
    out.clear();
    for (int ch = 0; ch < 2; ++ch)
    {
        juce::LagrangeInterpolator li;
        li.process (ratio, b.getReadPointer (ch), out.getWritePointer (ch), nOut);
    }
    return out;
}

bool writeWav24 (const juce::File& file, const juce::AudioBuffer<float>& b, double rate)
{
    file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> os (file.createOutputStream());
    if (os == nullptr)
        return false;

    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer (
        wav.createWriterFor (os.get(), rate, (unsigned int) b.getNumChannels(), 24, juce::StringPairArray(), 0));
    if (writer == nullptr)
        return false;

    os.release();   // el escritor es ahora el dueño del flujo
    const bool ok = writer->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
    writer.reset(); // cierra y vuelca a disco
    return ok;
}
} // namespace gravity
