#include "PluginEditor.h"

#include <algorithm>
#include <cmath>

using Marker = GravityProcessor::Marker;

namespace
{
//------------------------------------------------------------------ geometria (unidades de diseno 540 x 280)
namespace L
{
    inline juce::Rectangle<float> logo()      { return { 14.0f, 6.0f, 170.0f, 32.0f }; }
    inline juce::Rectangle<float> theme()     { return { 494.0f, 10.0f, 32.0f, 26.0f }; }
    inline juce::Rectangle<float> tab (int i) { return { 14.0f + 86.0f * (float) i, 44.0f, 78.0f, 26.0f }; }
    inline juce::Rectangle<float> info()      { return { 290.0f, 44.0f, 236.0f, 26.0f }; }
    inline juce::Rectangle<float> well()      { return { 14.0f, 78.0f, 512.0f, 118.0f }; }
    inline juce::Rectangle<float> wave()      { return well().reduced (6.0f); }
    inline juce::Rectangle<float> play()      { return { 14.0f, 206.0f, 34.0f, 34.0f }; }
    inline juce::Rectangle<float> hitLabel()  { return { 56.0f, 206.0f, 46.0f, 34.0f }; }
    inline juce::Rectangle<float> prev()      { return { 104.0f, 206.0f, 26.0f, 34.0f }; }
    inline juce::Rectangle<float> count()     { return { 130.0f, 206.0f, 30.0f, 34.0f }; }
    inline juce::Rectangle<float> next()      { return { 160.0f, 206.0f, 26.0f, 34.0f }; }
    inline juce::Rectangle<float> cleanLbl()  { return { 194.0f, 206.0f, 44.0f, 34.0f }; }
    inline juce::Rectangle<float> slider()    { return { 240.0f, 206.0f, 92.0f, 34.0f }; }
    inline juce::Rectangle<float> cleanPill() { return { 338.0f, 208.0f, 46.0f, 30.0f }; }
    inline juce::Rectangle<float> dragBtn()   { return { 392.0f, 206.0f, 134.0f, 34.0f }; }
    inline juce::Rectangle<float> hint()      { return { 14.0f, 250.0f, 512.0f, 20.0f }; }
    inline float trackL() { return slider().getX() + 8.0f; }
    inline float trackR() { return slider().getRight() - 8.0f; }
}

struct Pal { juce::Colour bg, card, text, ink, pink, neon, yellow; };

Pal palette (bool dark)
{
    if (dark)
        return { juce::Colour (0xff24164f), juce::Colour (0xff3b2a7d), juce::Colour (0xfffff5d6), juce::Colour (0xff000000),
                 juce::Colour (0xffff3ea5), juce::Colour (0xff39ff14), juce::Colour (0xffffe600) };
    return { juce::Colour (0xffffe9a8), juce::Colour (0xffffffff), juce::Colour (0xff1a1a1a), juce::Colour (0xff000000),
             juce::Colour (0xffff3ea5), juce::Colour (0xff39ff14), juce::Colour (0xffffd400) };
}

juce::Font bold (float h) { return juce::Font (juce::FontOptions (h, juce::Font::bold)); }
juce::String U (const char* s) { return juce::String::fromUTF8 (s); }

void cartoonBox (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour fill, juce::Colour ink, float radius)
{
    g.setColour (ink);
    g.fillRoundedRectangle (r.translated (2.5f, 2.5f), radius);
    g.setColour (fill);
    g.fillRoundedRectangle (r, radius);
    g.setColour (ink);
    g.drawRoundedRectangle (r.reduced (1.2f), radius, 2.5f);
}

void outlinedText (juce::Graphics& g, const juce::String& t, juce::Rectangle<float> r, float size,
                   juce::Colour fill, juce::Colour ink, juce::Justification j)
{
    g.setFont (bold (size));
    g.setColour (ink);
    for (int dx = -2; dx <= 2; dx += 2)
        for (int dy = -2; dy <= 2; dy += 2)
            if (dx != 0 || dy != 0)
                g.drawText (t, r.translated ((float) dx, (float) dy), j, false);
    g.setColour (fill);
    g.drawText (t, r, j, false);
}

bool validAudioFile (const juce::String& path)
{
    const auto ext = juce::File (path).getFileExtension().toLowerCase();
    return ext == ".wav" || ext == ".mp3" || ext == ".flac";
}
} // namespace

//==============================================================================
MainView::MainView (GravityProcessor& p) : proc (p)
{
    setSize (kW, kH);
    setOpaque (true);
}

double MainView::xToSample (float x) const
{
    const auto w = L::wave();
    return viewStart + (double) (x - w.getX()) / (double) w.getWidth() * viewLen;
}

float MainView::sampleToX (double s) const
{
    const auto w = L::wave();
    return w.getX() + (float) ((s - viewStart) / viewLen * (double) w.getWidth());
}

void MainView::fitToHit()
{
    const auto src = proc.getSource();
    if (src == nullptr)
        return;
    const double n = (double) src->length();
    const auto h = proc.getHit();
    const double span = std::max (2000.0, (double) (h.end - h.start));
    const double pad = span * 0.3;
    viewStart = std::max (0.0, (double) h.start - pad);
    viewLen = std::min (n - viewStart, span + 2.0 * pad);
    viewLen = std::max (viewLen, std::min (n, 2000.0));
    viewStart = juce::jlimit (0.0, std::max (0.0, n - viewLen), viewStart);
}

juce::Point<float> MainView::handlePos (Marker m) const
{
    const auto w = L::wave();
    const auto h = proc.getHit();
    const juce::int64 s = (m == Marker::Start) ? h.start : (m == Marker::Fade ? h.fadeStart : h.end);
    const float x = juce::jlimit (w.getX(), w.getRight(), sampleToX ((double) s));
    const float y = (m == Marker::End) ? w.getBottom() - 12.0f : w.getY() + 12.0f;
    return { x, y };
}

bool MainView::hitTestHandle (juce::Point<float> p, Marker& which) const
{
    const Marker order[3] = { Marker::End, Marker::Fade, Marker::Start };
    float best = 12.0f;
    bool found = false;
    for (auto m : order)
    {
        const float d = p.getDistanceFrom (handlePos (m));
        if (d < best)
        {
            best = d;
            which = m;
            found = true;
        }
    }
    return found;
}

//==============================================================================
void MainView::paintWave (juce::Graphics& g)
{
    const auto pal = palette (proc.isDark());
    const auto well = L::well();
    const auto in = L::wave();

    g.setColour (pal.ink);
    g.fillRoundedRectangle (well.translated (2.5f, 2.5f), 10.0f);
    g.setColour (juce::Colour (0xff0b0b12));
    g.fillRoundedRectangle (well, 10.0f);
    g.setColour (dragOver ? pal.neon : pal.ink);
    g.drawRoundedRectangle (well.reduced (1.5f), 10.0f, dragOver ? 3.5f : 3.0f);

    const auto src = proc.getSource();

    if (src == nullptr)
    {
        juce::Path rect, dashed;
        rect.addRoundedRectangle (well.reduced (12.0f), 8.0f);
        const float dashes[2] = { 6.0f, 5.0f };
        juce::PathStrokeType (1.6f).createDashedStroke (dashed, rect, dashes, 2);
        g.setColour (pal.neon.withAlpha (0.55f));
        g.fillPath (dashed);

        juce::String msg;
        if (proc.isLoading())
            msg = juce::String ("CARGANDO") + juce::String ("...").substring (0, 1 + loadingPhase / 10);
        else if (proc.getError().isNotEmpty())
            msg = proc.getError();
        else
            msg = U ("ARRASTRA UN AUDIO AQU\xC3\x8D");

        g.setColour (proc.getError().isNotEmpty() && ! proc.isLoading() ? pal.pink : pal.neon);
        g.setFont (bold (proc.getError().isNotEmpty() ? 12.0f : 17.0f));
        g.drawFittedText (msg, well.reduced (20.0f, 30.0f).toNearestInt(), juce::Justification::centred, 2);
        if (! proc.isLoading() && proc.getError().isEmpty())
        {
            g.setColour (pal.neon.withAlpha (0.6f));
            g.setFont (bold (10.0f));
            g.drawText (U ("WAV  \xC2\xB7  MP3  \xC2\xB7  FLAC"), well.withTrimmedTop (82.0f), juce::Justification::centredTop, false);
        }
        return;
    }

    const auto n = src->length();
    const int cols = std::max (1, (int) in.getWidth());
    std::vector<float> mn ((size_t) cols, 0.0f), mx ((size_t) cols, 0.0f);
    float pk = 0.02f;
    const float* l = src->audio.getReadPointer (0);
    const float* r = src->audio.getReadPointer (1);
    const int nb = (int) src->pkMin.size();

    for (int c = 0; c < cols; ++c)
    {
        const double s0 = viewStart + (double) c * viewLen / (double) cols;
        const double s1 = viewStart + (double) (c + 1) * viewLen / (double) cols;
        const juce::int64 i0 = juce::jlimit<juce::int64> (0, n, (juce::int64) std::floor (s0));
        juce::int64 i1 = juce::jlimit<juce::int64> (0, n, (juce::int64) std::ceil (s1));
        if (i1 <= i0)
            i1 = std::min<juce::int64> (n, i0 + 1);
        if (i0 >= n)
            continue;

        float lo = 1.0e9f, hi = -1.0e9f;
        if (i1 - i0 >= (juce::int64) gravity::kPeakBin * 2)
        {
            const int b0 = (int) (i0 / gravity::kPeakBin);
            const int b1 = std::min (nb, (int) (i1 / gravity::kPeakBin) + 1);
            for (int b = b0; b < b1; ++b)
            {
                lo = std::min (lo, src->pkMin[(size_t) b]);
                hi = std::max (hi, src->pkMax[(size_t) b]);
            }
        }
        else
        {
            for (juce::int64 i = i0; i < i1; ++i)
            {
                const float m = 0.5f * (l[i] + r[i]);
                lo = std::min (lo, m);
                hi = std::max (hi, m);
            }
        }
        if (lo > hi)
            continue;
        mn[(size_t) c] = lo;
        mx[(size_t) c] = hi;
        pk = std::max ({ pk, std::abs (lo), std::abs (hi) });
    }

    const float yc = in.getCentreY();
    const float scale = (in.getHeight() * 0.5f - 20.0f) / pk;

    g.setColour (pal.neon.withAlpha (0.18f));
    g.fillRect (in.getX(), yc - 0.5f, in.getWidth(), 1.0f);

    for (int pass = 0; pass < 2; ++pass)
    {
        g.setColour (pass == 0 ? pal.neon.withAlpha (0.22f) : pal.neon);
        const float thick = pass == 0 ? 4.4f : 1.9f;
        for (int c = 0; c < cols; ++c)
        {
            const float yTop = yc - mx[(size_t) c] * scale;
            const float yBot = yc - mn[(size_t) c] * scale;
            g.fillRect (in.getX() + (float) c - (thick - 1.0f) * 0.5f, yTop - (pass == 0 ? 1.0f : 0.0f),
                        thick, std::max (thick, yBot - yTop));
        }
    }

    // zonas fuera del recorte, atenuadas
    const auto h = proc.getHit();
    const float xs = juce::jlimit (in.getX(), in.getRight(), sampleToX ((double) h.start));
    const float xe = juce::jlimit (in.getX(), in.getRight(), sampleToX ((double) h.end));
    g.setColour (juce::Colours::black.withAlpha (0.6f));
    g.fillRect (in.getX(), in.getY(), xs - in.getX(), in.getHeight());
    g.fillRect (xe, in.getY(), in.getRight() - xe, in.getHeight());

    // lineas y puntos
    const auto pStart = handlePos (Marker::Start), pFade = handlePos (Marker::Fade), pEnd = handlePos (Marker::End);
    g.setColour (juce::Colours::white.withAlpha (0.45f));
    g.drawLine (pStart.x, in.getY() + 4.0f, pStart.x, in.getBottom() - 4.0f, 1.0f);
    g.drawLine (pEnd.x, in.getY() + 4.0f, pEnd.x, in.getBottom() - 4.0f, 1.0f);
    g.setColour (juce::Colours::white);
    g.drawLine (pFade.x, pFade.y, pEnd.x, pEnd.y, 1.8f);

    for (const auto& p : { pStart, pFade, pEnd })
    {
        g.setColour (juce::Colours::black);
        g.fillEllipse (p.x - 6.5f, p.y - 6.5f, 13.0f, 13.0f);
        g.setColour (juce::Colours::white);
        g.fillEllipse (p.x - 4.5f, p.y - 4.5f, 9.0f, 9.0f);
    }

    // cabezal de reproduccion
    const int pp = proc.getPlayPos();
    if (pp >= 0)
    {
        const double sample = (double) h.start + (double) pp * gravity::kRate / std::max (1.0, proc.getHostRate());
        const float x = sampleToX (sample);
        if (x >= in.getX() && x <= in.getRight())
        {
            g.setColour (pal.yellow);
            g.drawLine (x, in.getY() + 2.0f, x, in.getBottom() - 2.0f, 1.6f);
        }
    }

    // duracion
    const int ms = (int) std::lround ((double) (h.end - h.start) * 1000.0 / gravity::kRate);
    const auto pill = juce::Rectangle<float> (in.getRight() - 66.0f, in.getBottom() - 22.0f, 62.0f, 18.0f);
    g.setColour (juce::Colours::black.withAlpha (0.85f));
    g.fillRoundedRectangle (pill, 9.0f);
    g.setColour (pal.neon);
    g.setFont (bold (10.5f));
    g.drawText (juce::String (ms) + " MS", pill, juce::Justification::centred, false);
}

void MainView::paint (juce::Graphics& g)
{
    const bool dark = proc.isDark();
    const auto pal = palette (dark);
    g.fillAll (pal.bg);

    // logo
    outlinedText (g, "GRAVITY", L::logo(), 27.0f, pal.yellow, pal.ink, juce::Justification::centredLeft);

    // interruptor de tema
    {
        const auto r = L::theme();
        cartoonBox (g, r, pal.card, pal.ink, 7.0f);
        const auto c = r.getCentre();
        g.setColour (pal.yellow);
        g.fillEllipse (c.x - 7.0f, c.y - 7.0f, 14.0f, 14.0f);
        if (dark)
        {
            g.setColour (pal.card);
            g.fillEllipse (c.x - 3.0f, c.y - 9.0f, 12.0f, 12.0f);
        }
        g.setColour (pal.ink);
        g.drawEllipse (c.x - 7.0f, c.y - 7.0f, 14.0f, 14.0f, 1.6f);
    }

    // pestanas
    static const char* names[3] = { "KICK", "SNARE", "CLAP" };
    for (int i = 0; i < 3; ++i)
    {
        const bool on = (i == proc.getSlotIndex());
        cartoonBox (g, L::tab (i), on ? pal.pink : pal.card, pal.ink, 8.0f);
        g.setColour (on ? juce::Colours::black : pal.text);
        g.setFont (bold (13.0f));
        g.drawText (names[i], L::tab (i), juce::Justification::centred, false);
    }

    // contador de golpes de la categoria activa
    if (proc.getSource() != nullptr)
    {
        g.setColour (pal.text);
        g.setFont (bold (11.0f));
        g.drawText (juce::String (proc.getHitCount()) + (proc.getHitCount() == 1 ? " GOLPE" : " GOLPES")
                        + " EN " + names[proc.getSlotIndex()],
                    L::info(), juce::Justification::centredRight, false);
    }

    paintWave (g);

    // boton de audicion
    {
        const auto r = L::play();
        cartoonBox (g, r, pal.neon, pal.ink, 8.0f);
        juce::Path tri;
        const auto c = r.getCentre();
        tri.addTriangle (c.x - 5.0f, c.y - 8.0f, c.x - 5.0f, c.y + 8.0f, c.x + 8.0f, c.y);
        g.setColour (pal.ink);
        g.fillPath (tri);
    }

    // selector de golpe
    g.setColour (pal.text);
    g.setFont (bold (11.0f));
    g.drawText ("GOLPE", L::hitLabel(), juce::Justification::centredLeft, false);
    for (int k = 0; k < 2; ++k)
    {
        const auto r = k == 0 ? L::prev() : L::next();
        cartoonBox (g, r, pal.card, pal.ink, 7.0f);
        const auto c = r.getCentre();
        juce::Path tri;
        if (k == 0) tri.addTriangle (c.x + 4.0f, c.y - 6.0f, c.x + 4.0f, c.y + 6.0f, c.x - 5.0f, c.y);
        else        tri.addTriangle (c.x - 4.0f, c.y - 6.0f, c.x - 4.0f, c.y + 6.0f, c.x + 5.0f, c.y);
        g.setColour (pal.text);
        g.fillPath (tri);
    }
    g.setColour (pal.text);
    g.setFont (bold (12.0f));
    g.drawText (juce::String (proc.getSource() ? proc.getHitIndex() + 1 : 0) + "/" + juce::String (proc.getHitCount()),
                L::count(), juce::Justification::centred, false);

    // CLEAN
    g.setColour (pal.text);
    g.setFont (bold (11.0f));
    g.drawText ("CLEAN", L::cleanLbl(), juce::Justification::centredLeft, false);
    {
        const float tl = L::trackL(), tr = L::trackR(), cy = L::slider().getCentreY();
        const auto track = juce::Rectangle<float> (tl - 4.0f, cy - 6.0f, tr - tl + 8.0f, 12.0f);
        const float v = proc.getClean();
        const float kx = tl + v * (tr - tl);
        g.setColour (pal.ink);
        g.fillRoundedRectangle (track, 6.0f);
        g.setColour (pal.pink);
        g.fillRoundedRectangle (track.withRight (kx).reduced (1.5f), 4.5f);
        g.setColour (pal.ink);
        g.drawRoundedRectangle (track, 6.0f, 2.0f);
        g.setColour (juce::Colours::white);
        g.fillEllipse (kx - 8.0f, cy - 8.0f, 16.0f, 16.0f);
        g.setColour (pal.ink);
        g.drawEllipse (kx - 8.0f, cy - 8.0f, 16.0f, 16.0f, 2.5f);
    }
    cartoonBox (g, L::cleanPill(), pal.card, pal.ink, 8.0f);
    g.setColour (pal.text);
    g.setFont (bold (11.0f));
    g.drawText (juce::String (juce::roundToInt (proc.getClean() * 100.0f)) + " %", L::cleanPill(),
                juce::Justification::centred, false);

    // ARRASTRAR A FL
    cartoonBox (g, L::dragBtn(), pal.neon, pal.ink, 9.0f);
    g.setColour (pal.ink);
    g.setFont (bold (12.0f));
    g.drawText ("ARRASTRAR A FL", L::dragBtn(), juce::Justification::centred, false);

    // pista inferior
    g.setColour (pal.text.withAlpha (0.75f));
    g.setFont (bold (9.5f));
    g.drawText (proc.getSource() != nullptr
                    ? U ("ARRASTRA LA ONDA A LA PLAYLIST  \xC2\xB7  CLIC = AUDICI\xC3\x93N  \xC2\xB7  RUEDA = ZOOM  \xC2\xB7  DOBLE CLIC = ENCUADRAR")
                    : U ("SUELTA UN WAV, MP3 O FLAC EN LA VENTANA  \xC2\xB7  TAMBI\xC3\x89N SE TOCA POR MIDI"),
                L::hint(), juce::Justification::centredLeft, false);
}

//==============================================================================
void MainView::setCleanFromX (float x)
{
    const float v = (x - L::trackL()) / (L::trackR() - L::trackL());
    proc.setClean (juce::jlimit (0.0f, 1.0f, v));
}

void MainView::startExternalDrag()
{
    const auto f = proc.exportCurrentHit();
    if (f.existsAsFile())
        juce::DragAndDropContainer::performExternalDragDropOfFiles (juce::StringArray (f.getFullPathName()), false, this);
}

void MainView::mouseDown (const juce::MouseEvent& e)
{
    const auto p = e.position;
    mode = Mode::None;
    dragStarted = false;

    if (L::theme().contains (p))
    {
        proc.setDark (! proc.isDark());
        return;
    }
    for (int i = 0; i < 3; ++i)
        if (L::tab (i).contains (p))
        {
            proc.setActiveSlot (i);
            return;
        }
    if (L::play().contains (p))
    {
        mode = Mode::Play;
        proc.preview();
        return;
    }
    if (L::prev().contains (p)) { proc.stepHit (-1); return; }
    if (L::next().contains (p)) { proc.stepHit (+1); return; }
    if (L::slider().contains (p))
    {
        mode = Mode::Clean;
        setCleanFromX (p.x);
        return;
    }
    if (L::dragBtn().contains (p))
    {
        mode = Mode::ButtonArm;
        return;
    }
    if (L::well().contains (p) && proc.getSource() != nullptr)
    {
        Marker m = Marker::Start;
        if (hitTestHandle (p, m))
            mode = m == Marker::Start ? Mode::Start : (m == Marker::Fade ? Mode::Fade : Mode::End);
        else
            mode = Mode::WaveArm;
    }
}

void MainView::mouseDrag (const juce::MouseEvent& e)
{
    switch (mode)
    {
        case Mode::Start: proc.moveMarker (Marker::Start, (juce::int64) std::llround (xToSample (e.position.x))); break;
        case Mode::Fade:  proc.moveMarker (Marker::Fade,  (juce::int64) std::llround (xToSample (e.position.x))); break;
        case Mode::End:   proc.moveMarker (Marker::End,   (juce::int64) std::llround (xToSample (e.position.x))); break;
        case Mode::Clean: setCleanFromX (e.position.x); break;
        case Mode::WaveArm:
        case Mode::ButtonArm:
            if (! dragStarted && e.getDistanceFromDragStart() > 6)
            {
                dragStarted = true;
                startExternalDrag();
            }
            break;
        default: break;
    }
}

void MainView::mouseUp (const juce::MouseEvent&)
{
    if (mode == Mode::WaveArm && ! dragStarted)
        proc.preview();
    mode = Mode::None;
    dragStarted = false;
}

void MainView::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (L::well().contains (e.position) && proc.getSource() != nullptr)
    {
        fitToHit();
        repaint();
    }
}

void MainView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    const auto src = proc.getSource();
    if (src == nullptr || ! L::well().contains (e.position))
        return;

    const double n = (double) src->length();
    const double minLen = std::min (n, 2000.0);

    if (e.mods.isShiftDown() || wheel.deltaX != 0.0f)
    {
        const double d = wheel.deltaX != 0.0f ? (double) wheel.deltaX : (double) wheel.deltaY;
        viewStart = juce::jlimit (0.0, std::max (0.0, n - viewLen), viewStart - d * viewLen * 0.25);
    }
    else
    {
        const double frac = (double) (e.position.x - L::wave().getX()) / (double) L::wave().getWidth();
        const double anchor = xToSample (e.position.x);
        const double newLen = juce::jlimit (minLen, n, viewLen * std::exp (-(double) wheel.deltaY * 1.2));
        viewLen = newLen;
        viewStart = juce::jlimit (0.0, std::max (0.0, n - viewLen), anchor - frac * newLen);
    }
    repaint (L::well().expanded (4.0f).toNearestInt());
}

//==============================================================================
bool MainView::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (validAudioFile (f))
            return true;
    return false;
}

void MainView::filesDropped (const juce::StringArray& files, int, int)
{
    dragOver = false;
    for (const auto& f : files)
        if (validAudioFile (f))
        {
            proc.loadFile (juce::File (f));
            break;
        }
    repaint();
}

void MainView::fileDragEnter (const juce::StringArray&, int, int) { dragOver = true; repaint(); }
void MainView::fileDragExit (const juce::StringArray&)             { dragOver = false; repaint(); }

//==============================================================================
void MainView::processorChanged()
{
    const auto* src = proc.getSource().get();
    if (src != lastSource || proc.getSlotIndex() != lastSlot || proc.getHitIndex() != lastHit)
    {
        lastSource = src;
        lastSlot = proc.getSlotIndex();
        lastHit = proc.getHitIndex();
        fitToHit();
    }
    repaint();
}

void MainView::tick()
{
    proc.drainRetired();

    const int pp = proc.getPlayPos();
    if (proc.isLoading())
    {
        loadingPhase = (loadingPhase + 1) % 30;
        repaint (L::well().expanded (4.0f).toNearestInt());
    }
    else if (pp >= 0 || lastPlay >= 0)
    {
        repaint (L::well().expanded (4.0f).toNearestInt());
    }
    lastPlay = pp;
}

//==============================================================================
GravityEditor::GravityEditor (GravityProcessor& p)
    : juce::AudioProcessorEditor (&p), proc (p), view (p)
{
    addAndMakeVisible (view);

    constrainer.setFixedAspectRatio ((double) MainView::kW / (double) MainView::kH);
    constrainer.setSizeLimits (400, 207, 1400, 726);
    setConstrainer (&constrainer);
    setResizable (true, true);
    setSize (MainView::kW, MainView::kH);

    proc.addChangeListener (this);
    view.processorChanged();
    startTimerHz (30);
}

GravityEditor::~GravityEditor()
{
    stopTimer();
    setConstrainer (nullptr);
    proc.removeChangeListener (this);
}

void GravityEditor::resized()
{
    const float s = (float) getWidth() / (float) MainView::kW;
    view.setBounds (0, 0, MainView::kW, MainView::kH);
    view.setTransform (juce::AffineTransform::scale (s));
}

void GravityEditor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    view.processorChanged();
}

void GravityEditor::timerCallback()
{
    view.tick();
}
