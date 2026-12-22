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
    m.fadeStart = std::max<juce::int64> (0, m.end - (juce::int64) std::min (0.012 * w.buf.sr, 0.1 * (double) m.end));   // fundido corto antichasquido hasta el marcador final
    return m;
}

static void applyFades (AudioBuf& o, int fadeInSamples, juce::int64 fadeOutStart)
{
    const size_t n = o.size();
    const size_t fi = std::min<size_t> ((size_t) std::max (0, fadeInSamples), n / 2);
    for (size_t i = 0; i < fi; ++i)   // coseno elevado: 1 ms sin clic y sin comerse el ataque
    {
        const float g = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * (float) i / (float) fi);
        o.l[i] *= g;
        o.r[i] *= g;
    }
    const size_t fo0 = (size_t) juce::jlimit<juce::int64> ((juce::int64) fi, (juce::int64) n, fadeOutStart);
    const size_t fl = n - fo0;
    for (size_t i = 0; i < fl; ++i)
    {
        const float t = (float) (i + 1) / (float) fl;
        const float g = std::pow (std::max (0.0f, 1.0f - t), 1.6f);
        o.l[fo0 + i] *= g;
        o.r[fo0 + i] *= g;
    }
}

AudioBuf finishShot (const Wave& w, const Marks& m, float clean, int soundType)
{
    const juce::int64 n = w.length();
    AudioBuf out;
    out.sr = w.buf.sr;
    if (n < 2)
        return out;

    // corte: inicio y final en cruce por cero (solo se mueve el punto de corte, nunca las muestras)
    juce::int64 s = snapZero (w.buf, juce::jlimit<juce::int64> (0, n - 2, m.start), 48);
    juce::int64 e = snapZero (w.buf, juce::jlimit<juce::int64> (s + 1, n, m.end), 48);
    s = juce::jlimit<juce::int64> (0, n - 2, s);
    e = juce::jlimit<juce::int64> (s + 2, n, e);

    AudioBuf dry;
    dry.sr = w.buf.sr;
    dry.l.assign (w.buf.l.begin() + s, w.buf.l.begin() + e);
    dry.r.assign (w.buf.r.begin() + s, w.buf.r.begin() + e);
    const juce::int64 fadeOutStart = juce::jlimit<juce::int64> (s, e, m.fadeStart) - s;
    const int fadeIn = (int) std::lround (0.001 * dry.sr);   // micro-fade de 1 ms

    clean = juce::jlimit (0.0f, 1.0f, clean);
    if (clean <= 0.001f)   // CLEAN 0 %: recorte crudo entre dos cruces por cero. Sin filtros, EQ, ganancia ni fase;
    {                      // solo el micro-fade de entrada de 1 ms y el fade-out hasta el marcador final.
        applyFades (dry, fadeIn, fadeOutStart);
        return dry;
    }

    // CLEAN > 0: filtrado del tipo de sonido, caida limpia y puerta espectral sobre el cuerpo y la cola;
    // los primeros milisegundos (el transitorio) se conservan del original y se mezclan despues.
    ShotParams sp;
    sp.soundType = soundType;
    sp.clean = clean;
    sp.normalize = false;
    sp.fadeIn = 0.0f;
    sp.fadeOut = 0.0f;
    sp.zeroCross = false;
    AudioBuf proc = renderShot (dry, sp);
    restoreBody (proc, dry, soundType);   // el cuerpo (grave del kick, cuerpo del snare) vuelve a ser el del original
    const size_t len = std::min (dry.size(), proc.size());
    out = dry;
    out.l.resize (len);
    out.r.resize (len);
    const double keepMs = 6.0 + 10.0 * (double) (1.0f - clean), rampMs = 12.0;   // a mas CLEAN, antes empieza a actuar la puerta
    const size_t k0 = (size_t) (keepMs * 0.001 * dry.sr), kr = (size_t) (rampMs * 0.001 * dry.sr);
    for (size_t i = 0; i < len; ++i)
    {
        const float wgt = i <= k0 ? 0.0f : (i >= k0 + kr ? 1.0f : (float) (i - k0) / (float) kr);
        out.l[i] = (1.0f - wgt) * dry.l[i] + wgt * proc.l[i];
        out.r[i] = (1.0f - wgt) * dry.r[i] + wgt * proc.r[i];
    }
    applyFades (out, fadeIn, std::min<juce::int64> (fadeOutStart, (juce::int64) len));

    // el nivel del corte original se conserva (el sonido no cambia de volumen con CLEAN); solo se evita pasar de -0.1 dB
    float pk = 1.0e-9f, pkDry = 1.0e-9f;
    for (size_t i = 0; i < len; ++i) pk = std::max ({ pk, std::abs (out.l[i]), std::abs (out.r[i]) });
    for (size_t i = 0; i < len; ++i) pkDry = std::max ({ pkDry, std::abs (dry.l[i]), std::abs (dry.r[i]) });
    const float g = std::min (3.0f, std::min (pkDry, 0.989f) / pk);   // tope +9.5 dB: si el procesado deja casi nada, no se amplifica ruido
    for (size_t i = 0; i < len; ++i) { out.l[i] *= g; out.r[i] *= g; }
    return out;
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
        std::vector<float> src ((ch == 0 ? out.l : out.r));
        src.resize (src.size() + 64, 0.0f);   // relleno: el interpolador puede leer unas muestras mas alla del final
        juce::LagrangeInterpolator li;
        li.process (ratio, src.data(), c->audio.getWritePointer (ch), nOut);
    }
    return c;
}
} // namespace gravity
