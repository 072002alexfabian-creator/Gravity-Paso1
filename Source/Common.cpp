#include "Common.h"

#include <algorithm>
#include <cmath>

namespace gravity
{
void Wave::build()
{
    const int n = (int) buf.size();
    const int nb = (n + kPeakBin - 1) / kPeakBin;
    pkMin.assign ((size_t) nb, 0.0f);
    pkMax.assign ((size_t) nb, 0.0f);
    for (int b = 0; b < nb; ++b)
    {
        float lo = 1.0e9f, hi = -1.0e9f;
        const int i1 = std::min (n, (b + 1) * kPeakBin);
        for (int i = b * kPeakBin; i < i1; ++i)
        {
            const float m = 0.5f * (buf.l[(size_t) i] + buf.r[(size_t) i]);
            lo = std::min (lo, m);
            hi = std::max (hi, m);
        }
        pkMin[(size_t) b] = lo;
        pkMax[(size_t) b] = hi;
    }
}

juce::int64 snapZero (const AudioBuf& b, juce::int64 pos, int radius)
{
    const juce::int64 n = (juce::int64) b.size();
    if (n < 2)
        return pos;
    pos = juce::jlimit<juce::int64> (0, n - 1, pos);
    auto mono = [&] (juce::int64 i) { return 0.5f * (b.l[(size_t) i] + b.r[(size_t) i]); };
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

Marks defaultMarks (const Wave& w)
{
    Marks m;
    m.start = 0;
    m.end = w.length();
    m.fadeStart = (juce::int64) (0.8 * (double) m.end);
    return m;
}

AudioBuf finishShot (const Wave& w, const Marks& m, float clean, int soundType)
{
    const juce::int64 n = w.length();
    AudioBuf out;
    out.sr = w.buf.sr;
    if (n < 2)
        return out;

    const juce::int64 s = juce::jlimit<juce::int64> (0, n - 2, m.start);
    const juce::int64 e = juce::jlimit<juce::int64> (s + 1, n, m.end);

    AudioBuf region;
    region.sr = w.buf.sr;
    region.l.assign (w.buf.l.begin() + s, w.buf.l.begin() + e);
    region.r.assign (w.buf.r.begin() + s, w.buf.r.begin() + e);

    const double len = (double) (e - s);
    ShotParams sp;
    sp.soundType = soundType;
    sp.clean = juce::jlimit (0.0f, 1.0f, clean);
    sp.normalize = true;
    sp.normDb = -1.0f;
    sp.fadeIn = (float) std::min (0.5, 0.0015 * region.sr / std::max (1.0, len));
    const juce::int64 fs = juce::jlimit<juce::int64> (s, e, m.fadeStart);
    sp.fadeOut = (float) juce::jlimit (0.02, 1.0, (double) (e - fs) / std::max (1.0, len));
    sp.fadeCurve = 0.6f;
    return renderShot (region, sp);
}

std::unique_ptr<Clip> makeClip (const AudioBuf& out, double hostRate)
{
    auto c = std::make_unique<Clip>();
    const int n = (int) out.size();
    if (n < 2)
    {
        c->audio.setSize (2, 1);
        c->audio.clear();
        return c;
    }
    if (hostRate <= 0.0 || std::abs (hostRate - (double) out.sr) < 1.0)
    {
        c->audio.setSize (2, n);
        c->audio.copyFrom (0, 0, out.l.data(), n);
        c->audio.copyFrom (1, 0, out.r.data(), n);
        return c;
    }
    const double ratio = (double) out.sr / hostRate;
    const int nOut = std::max (1, (int) std::ceil ((double) n / ratio));
    c->audio.setSize (2, nOut);
    c->audio.clear();
    for (int ch = 0; ch < 2; ++ch)
    {
        juce::LagrangeInterpolator li;
        li.process (ratio, (ch == 0 ? out.l : out.r).data(), c->audio.getWritePointer (ch), nOut);
    }
    return c;
}
} // namespace gravity
