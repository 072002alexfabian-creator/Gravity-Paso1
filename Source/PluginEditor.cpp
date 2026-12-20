#include "PluginEditor.h"

#include <cmath>

#if GRAVITY_HAS_FONTS
#include <BinaryData.h>
#endif

using namespace gravity;

#define U8(s) juce::String::fromUTF8 (s)

namespace
{
constexpr float kW = 560.f, kH = 360.f;
const juce::Colour kLime (0xFFCCFF00), kInk (0xFF0A0A0A), kPaper (0xFFF1F1EC), kDark (0xFF111214), kSlate (0xFF2A2D32), kTrack (0xFFE4E4DD);
constexpr float kWy0 = 124.f, kWy1 = 214.f;   // altura de las manijas dentro del pozo
constexpr float kWx0 = 32.f, kWx1 = 528.f;    // tramo horizontal de la onda
}

// ======================================================================= construccion
GravityEditor::GravityEditor (GravityProcessor& p) : AudioProcessorEditor (&p), proc (p)
{
#if GRAVITY_HAS_FONTS
    titleFace = juce::Typeface::createSystemTypefaceFor (BinaryData::TitanOne_ttf, BinaryData::TitanOne_ttfSize);
    bodyFace = juce::Typeface::createSystemTypefaceFor (BinaryData::LilitaOne_ttf, BinaryData::LilitaOne_ttfSize);
#endif
    setResizable (true, true);
    setResizeLimits (400, 257, 1120, 720);
    getConstrainer()->setFixedAspectRatio ((double) kW / (double) kH);
    setSize (560, 360);
    view = proc.getView();
    startTimerHz (30);
}

GravityEditor::~GravityEditor() { stopTimer(); }

void GravityEditor::timerCallback()
{
    const auto v = proc.getView();
    const bool busy = v.status == GravityProcessor::Status::Working;
    if (busy || v.status != view.status || v.count != view.count || v.wave != view.wave || v.text != view.text)
        repaint();
    view = v;
}

void GravityEditor::resized() { scale = (float) getWidth() / kW; }

// ======================================================================= utilidades
juce::Font GravityEditor::titleFont (float h) const
{
    if (titleFace != nullptr) return juce::Font (juce::FontOptions (titleFace).withHeight (h));
    return juce::Font (juce::FontOptions (juce::String ("Arial Black"), h, juce::Font::bold));
}
juce::Font GravityEditor::bodyFont (float h) const
{
    if (bodyFace != nullptr) return juce::Font (juce::FontOptions (bodyFace).withHeight (h));
    return juce::Font (juce::FontOptions (juce::String ("Arial Rounded MT Bold"), h, juce::Font::bold));
}
float GravityEditor::textWidth (const juce::Font& f, const juce::String& t)
{
    juce::GlyphArrangement ga;
    ga.addLineOfText (f, t, 0.f, 0.f);
    return ga.getBoundingBox (0, -1, true).getWidth();
}

void GravityEditor::pill (juce::Graphics& g, Rc r, juce::Colour fill, juce::Colour border, float bw, const juce::String& text, float fh, juce::Colour tc)
{
    if (fill.getAlpha() > 0)
    {
        g.setColour (fill);
        g.fillRoundedRectangle (r, r.getHeight() / 2);
    }
    if (bw > 0)
    {
        g.setColour (border);
        g.drawRoundedRectangle (r.reduced (bw / 2), r.getHeight() / 2 - bw / 2, bw);
    }
    g.setColour (tc);
    auto f = bodyFont (fh);
    const float w = textWidth (f, text), avail = r.getWidth() - 2 * bw - 8;
    if (w > avail && w > 0) f = bodyFont (fh * avail / w);
    g.setFont (f);
    g.drawText (text, r.reduced (bw + 2, 0), juce::Justification::centred, false);
}

void GravityEditor::strokedText (juce::Graphics& g, const juce::String& t, juce::Font f, float x, float baseline, juce::Colour fill, juce::Colour stroke, float sw)
{
    juce::GlyphArrangement ga;
    ga.addLineOfText (f, t, x, baseline);
    juce::Path p;
    ga.createPath (p);
    g.setColour (stroke);
    g.strokePath (p, juce::PathStrokeType (sw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour (fill);
    g.fillPath (p);
}

GravityEditor::Skin GravityEditor::makeSkin (bool dark) const
{
    Skin s;
    s.ink = kInk;
    s.dash = dark ? kPaper : kInk;
    if (! dark)
    {
        s.bg = kPaper; s.text = kInk; s.well = kDark; s.wave = kLime; s.handle = kPaper;
        s.tabOff = kPaper; s.tabOffText = kInk; s.footBg = kDark; s.footText = kPaper;
        s.skinBg = kDark; s.skinFg = kPaper; s.track = kTrack; s.logoB = kPaper;
    }
    else
    {
        s.bg = kDark; s.text = kPaper; s.well = kPaper; s.wave = kInk; s.handle = kInk;
        s.tabOff = kSlate; s.tabOffText = kPaper; s.footBg = kPaper; s.footText = kInk;
        s.skinBg = kPaper; s.skinFg = kInk; s.track = kSlate; s.logoB = kPaper;
    }
    return s;
}

// ======================================================================= geometria (coordenadas de diseno 560x360)
GravityEditor::Rc GravityEditor::rSkin() { return { 466.f, 14.f, 76.f, 28.f }; }
GravityEditor::Rc GravityEditor::rTab (int i) { return { 18.f + (float) i * 178.f, 56.f, 168.f, 44.f }; }
GravityEditor::Rc GravityEditor::rWell() { return { 18.f, 110.f, 524.f, 118.f }; }
GravityEditor::Rc GravityEditor::rPrev() { return { 66.f, 247.f, 28.f, 28.f }; }
GravityEditor::Rc GravityEditor::rNext() { return { 144.f, 247.f, 28.f, 28.f }; }
GravityEditor::Rc GravityEditor::rTrack() { return { 232.f, 255.f, 104.f, 12.f }; }
GravityEditor::Rc GravityEditor::rExport() { return { 394.f, 240.f, 148.f, 42.f }; }
GravityEditor::Rc GravityEditor::rAi() { return { 292.f, 332.f, 250.f, 18.f }; }

float GravityEditor::xOf (juce::int64 s, const Wave& w) const
{
    return kWx0 + (kWx1 - kWx0) * (float) s / (float) std::max<juce::int64> (1, w.length());
}
juce::int64 GravityEditor::sampleAt (float x, const Wave& w) const
{
    const float t = juce::jlimit (0.f, 1.f, (x - kWx0) / (kWx1 - kWx0));
    return (juce::int64) std::llround ((double) t * (double) w.length());
}

GravityEditor::Hit GravityEditor::hitTest (juce::Point<float> p, const GravityProcessor::View& v) const
{
    using St = GravityProcessor::Status;
    if (rSkin().contains (p)) return Hit::Skin;
    if (rAi().contains (p)) return Hit::AiPill;
    if (v.status != St::Working && juce::Rectangle<float> (190.f, 12.f, 260.f, 32.f).contains (p) && v.status == St::Ready) return Hit::Drop;
    for (int i = 0; i < 3; ++i)
        if (rTab (i).contains (p)) return (Hit) ((int) Hit::Tab0 + i);
    const bool ready = v.status == St::Ready && v.wave != nullptr;
    if (ready)
    {
        if (rPrev().contains (p)) return Hit::Prev;
        if (rNext().contains (p)) return Hit::Next;
        if (rTrack().expanded (8.f, 12.f).contains (p)) return Hit::Clean;
        if (rExport().contains (p)) return Hit::Export;
        if (v.refining && rWell().contains (p)) return Hit::Cancel;   // la tarjeta de progreso ocupa todo el pozo
        const auto& m = v.marks;
        const auto& w = *v.wave;
        const float xs = xOf (m.start, w), xf = xOf (m.fadeStart, w), xe = xOf (m.end, w);
        if (p.getDistanceFrom ({ xf, kWy0 }) < 11.f) return Hit::Fade;
        if (p.getDistanceFrom ({ xe, kWy1 }) < 12.f) return Hit::End;
        if (std::abs (p.x - xs) < 8.f && p.y > kWy0 - 8.f && p.y < kWy1 + 6.f) return Hit::Start;
    }
    if (rWell().contains (p))
        return ready ? Hit::Well : Hit::Drop;
    return Hit::None;
}

// ======================================================================= dibujo
void GravityEditor::paint (juce::Graphics& g)
{
    const auto v = proc.getView();
    const auto s = makeSkin (v.dark);
    g.addTransform (juce::AffineTransform::scale (scale));

    const Rc outer (0.f, 0.f, kW, kH);
    g.setColour (kInk);
    g.fillRoundedRectangle (outer, 20.f);
    const Rc inner = outer.reduced (4.f);
    g.setColour (s.bg);
    g.fillRoundedRectangle (inner, 16.f);

    g.saveState();
    juce::Path clip;
    clip.addRoundedRectangle (inner, 16.f);
    g.reduceClipRegion (clip);
    paintFooter (g, s, v);
    g.restoreState();

    paintHeader (g, s, v);
    paintTabs (g, s, v);
    paintWell (g, s, v);
    paintControls (g, s, v);
}

void GravityEditor::paintHeader (juce::Graphics& g, const Skin& s, const GravityProcessor::View& v)
{
    g.saveState();
    g.addTransform (juce::AffineTransform::rotation (-0.0524f, 30.f, 36.f));
    const auto f = titleFont (34.f);
    const juce::String word = "GRAVITY";
    float x = 22.f;
    for (int i = 0; i < word.length(); ++i)
    {
        const auto ch = word.substring (i, i + 1);
        if (v.dark)   // sobre fondo oscuro el contorno negro no se ve: se le añade un aro claro por fuera
            strokedText (g, ch, f, x, 46.f, kInk, kPaper, 10.f);
        strokedText (g, ch, f, x, 46.f, i % 2 == 0 ? kLime : s.logoB, kInk, 5.f);
        x += textWidth (f, ch) + 2.f;
    }
    g.restoreState();

    if (v.song.isNotEmpty())
    {
        g.setColour (s.text.withAlpha (0.75f));
        g.setFont (bodyFont (12.f));
        g.drawText (v.song.toUpperCase(), juce::Rectangle<float> (190.f, 14.f, 260.f, 28.f), juce::Justification::centred, true);
    }
    pill (g, rSkin(), s.skinBg, kInk, 3.f, v.dark ? "CLARO" : "NEGRO", 12.f, s.skinFg);
}

void GravityEditor::paintTabs (juce::Graphics& g, const Skin& s, const GravityProcessor::View& v)
{
    static const char* names[3] = { "KICK", "SNARE", "CLAP" };
    for (int i = 0; i < 3; ++i)
    {
        const bool has = v.status == GravityProcessor::Status::Ready && v.found[i] > 0;
        const bool on = v.tab == i && v.status == GravityProcessor::Status::Ready;
        g.beginTransparencyLayer (has ? 1.0f : 0.4f);
        Rc r = rTab (i);
        if (on)
        {
            r = r.translated (-1.f, -1.f);
            g.setColour (kInk);
            g.fillRoundedRectangle (r.translated (3.f, 3.f), 12.f);
        }
        g.setColour (on ? kLime : s.tabOff);
        g.fillRoundedRectangle (r, 12.f);
        g.setColour (kInk);
        g.drawRoundedRectangle (r.reduced (1.5f), 10.5f, 3.f);
        g.setColour (on ? kInk : s.tabOffText);
        g.setFont (bodyFont (18.f));
        g.drawText (names[i], r.withTrimmedBottom (14.f).withTrimmedTop (3.f), juce::Justification::centred, false);
        g.setFont (bodyFont (10.f));
        const juce::String cnt = (v.status == GravityProcessor::Status::Ready) ? juce::String (v.found[i]) + " golpes" : U8 ("— golpes");
        g.drawText (cnt, r.withTrimmedTop (26.f).withTrimmedBottom (3.f), juce::Justification::centred, false);
        g.endTransparencyLayer();
    }
}

void GravityEditor::paintWell (juce::Graphics& g, const Skin& s, const GravityProcessor::View& v)
{
    using St = GravityProcessor::Status;
    const Rc r = rWell();
    const bool ready = v.status == St::Ready && v.wave != nullptr;

    auto dropZone = [&] (const juce::String& title, const juce::String& sub)
    {
        juce::Path rr, dashed;
        rr.addRoundedRectangle (r.reduced (1.5f), 12.5f);
        const float dl[2] = { 9.f, 6.f };
        juce::PathStrokeType (3.f).createDashedStroke (dashed, rr, dl, 2);
        g.setColour (s.dash);
        g.fillPath (dashed);
        const float cx = r.getCentreX();
        // flecha de descarga
        juce::Path a;
        a.startNewSubPath (cx, r.getY() + 16.f); a.lineTo (cx, r.getY() + 38.f);
        a.startNewSubPath (cx - 8.f, r.getY() + 30.f); a.lineTo (cx, r.getY() + 39.f); a.lineTo (cx + 8.f, r.getY() + 30.f);
        a.startNewSubPath (cx - 13.f, r.getY() + 45.f); a.lineTo (cx + 13.f, r.getY() + 45.f);
        g.setColour (s.text);
        g.strokePath (a, juce::PathStrokeType (3.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setFont (titleFont (20.f));
        g.drawText (title, Rc (r.getX(), r.getY() + 52.f, r.getWidth(), 26.f), juce::Justification::centred, false);
        g.setFont (bodyFont (12.f));
        g.setColour (s.text.withAlpha (0.8f));
        g.drawText (sub, Rc (r.getX() + 10.f, r.getY() + 80.f, r.getWidth() - 20.f, 20.f), juce::Justification::centred, true);
    };

    if (v.status == St::Empty)
    {
        dropZone (U8 ("SUELTA UNA CANCIÓN"), U8 ("o haz clic para elegir un archivo · WAV · MP3 · FLAC"));
        return;
    }
    if (v.status == St::Error)
    {
        dropZone (U8 ("NO SE PUDO ANALIZAR"), v.text + U8 ("  ·  clic para elegir otro archivo"));
        return;
    }
    if (v.status == St::Ready && v.wave == nullptr)
    {
        static const char* nm[3] = { "KICK", "SNARE", "CLAP" };
        dropZone (U8 ("SIN GOLPES LIMPIOS DE ") + nm[v.tab], U8 ("prueba con otra pestaña o suelta otra canción"));
        return;
    }

    g.setColour (s.well);
    g.fillRoundedRectangle (r, 14.f);

    if (v.status == St::Working || (v.status == St::Ready && v.refining))   // analizando: tarjeta grande con barra, tambien con candidatos ya listos
    {
        g.setColour (kLime);
        g.setFont (titleFont (20.f));
        g.drawText ((v.text.isEmpty() ? U8 ("ANALIZANDO") : v.text) + " " + juce::String ((int) std::round (v.progress * 100.f)) + " %", Rc (r.getX(), r.getY() + 22.f, r.getWidth(), 30.f), juce::Justification::centred, true);
        const Rc bar (r.getCentreX() - 150.f, r.getY() + 62.f, 300.f, 14.f);
        g.setColour (s.dash == kInk ? kSlate : kTrack);
        g.fillRoundedRectangle (bar, 7.f);
        g.setColour (kLime);
        g.fillRoundedRectangle (bar.withWidth (std::max (14.f, bar.getWidth() * juce::jlimit (0.f, 1.f, v.progress))), 7.f);
        g.setColour (s.handle);
        g.drawRoundedRectangle (bar.reduced (1.f), 6.f, 2.f);
        g.setFont (bodyFont (11.f));
        g.setColour (s.handle.withAlpha (0.7f));
        g.drawText (v.status == St::Ready ? U8 ("ya hay golpes · clic para cancelar y quedarte con lo analizado") : U8 ("clic para cancelar"), Rc (r.getX(), r.getY() + 86.f, r.getWidth(), 18.f), juce::Justification::centred, false);
    }
    else
    {
        const auto& w = *v.wave;
        const float mid = (kWy0 + kWy1) * 0.5f, amp = (kWy1 - kWy0) * 0.5f - 2.f;
        float pk = 1e-6f;
        for (size_t i = 0; i < w.pkMax.size(); ++i) pk = std::max ({ pk, w.pkMax[i], -w.pkMin[i] });
        g.setColour (s.handle.withAlpha (0.35f));
        g.drawLine (kWx0, mid, kWx1, mid, 1.5f);

        // contorno suave: una columna cada 1.5 px, picos de 32 muestras, suavizado de 5 puntos y curva continua
        const int nb = (int) w.pkMax.size();
        const float step = 1.5f;
        const int nc = std::max (2, (int) ((kWx1 - kWx0) / step) + 1);
        std::vector<float> top ((size_t) nc), bot ((size_t) nc);
        for (int c = 0; c < nc; ++c)
        {
            const float x0 = kWx0 + (float) c * step;
            const int b0 = juce::jlimit (0, nb - 1, (int) ((x0 - kWx0) / (kWx1 - kWx0) * (float) nb));
            const int b1 = juce::jlimit (b0, nb - 1, (int) ((x0 + step - kWx0) / (kWx1 - kWx0) * (float) nb));
            float hi = -1e9f, lo = 1e9f;
            for (int b = b0; b <= b1; ++b) { hi = std::max (hi, w.pkMax[(size_t) b]); lo = std::min (lo, w.pkMin[(size_t) b]); }
            top[(size_t) c] = std::max (0.f, hi) / pk;      // la parte de arriba nunca baja de la linea central
            bot[(size_t) c] = std::min (0.f, lo) / pk;
        }
        auto smooth = [nc] (std::vector<float>& v)
        {
            static const float k[5] = { 0.1f, 0.2f, 0.4f, 0.2f, 0.1f };
            std::vector<float> o (v.size());
            for (int c = 0; c < nc; ++c)
            {
                float a = 0.f;
                for (int t = -2; t <= 2; ++t) a += k[t + 2] * v[(size_t) juce::jlimit (0, nc - 1, c + t)];
                o[(size_t) c] = a;
            }
            v = o;
        };
        smooth (top); smooth (bot);
        // una sola linea que oscila (como el boceto): en cada columna, el extremo de mayor magnitud con su signo
        std::vector<float> line ((size_t) nc);
        for (int c = 0; c < nc; ++c) line[(size_t) c] = top[(size_t) c] >= -bot[(size_t) c] ? top[(size_t) c] : bot[(size_t) c];
        smooth (line);
        juce::Path wave;
        wave.startNewSubPath (kWx0, mid - line[0] * amp);
        for (int c = 1; c < nc; ++c) wave.lineTo (kWx0 + (float) c * step, mid - line[(size_t) c] * amp);
        g.setColour (s.wave);
        g.strokePath (wave.createPathWithRoundedCorners (6.f), juce::PathStrokeType (3.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        // lo que queda fuera del recorte se atenua
        const float xs = xOf (v.marks.start, w), xf = xOf (v.marks.fadeStart, w), xe = xOf (v.marks.end, w);
        g.setColour (s.well.withAlpha (0.72f));
        if (xs > kWx0) g.fillRect (Rc (kWx0 - 2.f, r.getY() + 3.f, xs - kWx0 + 2.f, r.getHeight() - 6.f));
        if (xe < kWx1) g.fillRect (Rc (xe, r.getY() + 3.f, kWx1 - xe + 2.f, r.getHeight() - 6.f));

        // manijas: inicio (linea vertical) y fundido (punto arriba, pendiente hasta el final)
        g.setColour (s.handle);
        g.drawLine (xs, kWy0, xs, kWy1, 2.f);
        g.drawLine (xf, kWy0, xe, kWy1, 2.f);
        for (float hx : { xs, xf })
        {
            g.setColour (s.handle);
            g.fillEllipse (hx - 6.f, kWy0 - 6.f, 12.f, 12.f);
            g.setColour (kLime);
            g.drawEllipse (hx - 6.f, kWy0 - 6.f, 12.f, 12.f, 2.f);
        }

        if (v.refining)   // sigue analizando el resto de la cancion: progreso real de la fase en curso, cancelable con un clic
            pill (g, Rc (r.getCentreX() - 160.f, r.getY() + 4.f, 320.f, 20.f), kLime, kInk, 2.f,
                  (v.text.isEmpty() ? U8 ("ANALIZANDO") : v.text) + " " + juce::String ((int) std::round (v.progress * 100.f)) + U8 (" % · CLIC PARA CANCELAR"), 10.f, kInk);
        else
            pill (g, Rc (r.getCentreX() - 118.f, r.getY() + 5.f, 236.f, 18.f), juce::Colours::transparentBlack, s.handle, 2.f, U8 ("ARRASTRA LA ONDA A LA PLAYLIST"), 10.f, s.handle);
        // el rotulo dice de donde salen los candidatos: solo "IA" si de verdad los aislo Demucs
        const bool ai = v.mode == GravityProcessor::Mode::AiDone || v.mode == GravityProcessor::Mode::AiPartial;
        const bool mixed = v.mode == GravityProcessor::Mode::AiRunning && v.aiPct > 0;
        juce::String src = v.mode == GravityProcessor::Mode::AiPartial ? U8 (" GOLPES · IA PARCIAL") : ai ? U8 (" GOLPES · AISLADOS CON IA") : (mixed ? U8 (" GOLPES · MEZCLA IA / CLÁSICO") : U8 (" GOLPES · MODO CLÁSICO"));
        if (! v.refining && v.coverage < 0.999f)   // se cancelo: lo que se ve es solo la parte ya analizada
            src = U8 (" GOLPES · ") + juce::String ((int) std::round (v.coverage * 100.f)) + U8 (" % ANALIZADO");
        pill (g, Rc (r.getX() + 8.f, r.getBottom() - 25.f, 196.f, 18.f), ai ? kLime : kPaper, kInk, 2.f,
              juce::String (v.found[v.tab]) + src, 10.f, kInk);
        pill (g, Rc (r.getRight() - 78.f, r.getBottom() - 25.f, 70.f, 18.f), kLime, kInk, 2.f, juce::String ((int) std::round (v.shotMs)) + " ms", 10.f, kInk);
    }
    g.setColour (kInk);
    g.drawRoundedRectangle (r.reduced (1.5f), 12.5f, 3.f);
}

void GravityEditor::paintControls (juce::Graphics& g, const Skin& s, const GravityProcessor::View& v)
{
    const bool ready = v.status == GravityProcessor::Status::Ready && v.wave != nullptr;
    g.beginTransparencyLayer (ready ? 1.0f : 0.35f);
    g.setColour (s.text);
    g.setFont (bodyFont (12.f));
    g.drawText ("GOLPE", Rc (18.f, 247.f, 46.f, 28.f), juce::Justification::centredLeft, false);

    auto round = [&] (Rc r, bool right)
    {
        g.setColour (kLime);
        g.fillEllipse (r);
        g.setColour (kInk);
        g.drawEllipse (r.reduced (1.5f), 3.f);
        juce::Path c;
        const float cx = r.getCentreX(), cy = r.getCentreY(), d = right ? 1.f : -1.f;
        c.startNewSubPath (cx - 2.5f * d, cy - 5.f); c.lineTo (cx + 2.5f * d, cy); c.lineTo (cx - 2.5f * d, cy + 5.f);
        g.strokePath (c, juce::PathStrokeType (2.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };
    round (rPrev(), false);
    round (rNext(), true);
    g.setColour (s.text);
    g.setFont (bodyFont (13.f));
    g.drawText (ready ? juce::String (v.cur + 1) + " / " + juce::String (v.count) : juce::String (U8 ("– / –")), Rc (96.f, 247.f, 48.f, 28.f), juce::Justification::centred, false);

    g.setFont (bodyFont (12.f));
    g.drawText ("CLEAN", Rc (184.f, 247.f, 46.f, 28.f), juce::Justification::centredLeft, false);
    const Rc tr = rTrack();
    g.setColour (s.track);
    g.fillRoundedRectangle (tr, 6.f);
    g.setColour (kLime);
    g.fillRoundedRectangle (tr.withWidth (std::max (6.f, tr.getWidth() * v.clean)), 6.f);
    g.setColour (kInk);
    g.drawRoundedRectangle (tr.reduced (1.5f), 4.5f, 3.f);
    const float kx = tr.getX() + tr.getWidth() * v.clean;
    g.setColour (kPaper);
    g.fillEllipse (kx - 10.f, tr.getCentreY() - 10.f, 20.f, 20.f);
    g.setColour (kInk);
    g.drawEllipse (kx - 9.f, tr.getCentreY() - 9.f, 18.f, 18.f, 3.f);
    pill (g, Rc (344.f, 251.f, 42.f, 20.f), kLime, kInk, 2.f, ready ? juce::String ((int) std::round (v.clean * 100.f)) + " %" : juce::String (U8 ("— %")), 11.f, kInk);

    const Rc b = rExport();
    g.setColour (kInk);
    g.fillRoundedRectangle (b.translated (3.f, 3.f), 12.f);
    g.setColour (kLime);
    g.fillRoundedRectangle (b, 12.f);
    g.setColour (kInk);
    g.drawRoundedRectangle (b.reduced (1.5f), 10.5f, 3.f);
    for (int i = 0; i < 6; ++i)   // agarre de 6 puntos
        g.fillEllipse (b.getX() + 14.f + (float) (i % 2) * 7.f, b.getCentreY() - 9.f + (float) (i / 2) * 7.f, 3.6f, 3.6f);
    auto f = bodyFont (14.f);
    const juce::String t = "ARRASTRAR A FL";
    const float tw = textWidth (f, t), avail = b.getWidth() - 48.f;
    if (tw > avail) f = bodyFont (14.f * avail / tw);
    g.setFont (f);
    g.drawText (t, Rc (b.getX() + 34.f, b.getY(), avail + 8.f, b.getHeight()), juce::Justification::centredLeft, false);
    g.endTransparencyLayer();
}

void GravityEditor::paintFooter (juce::Graphics& g, const Skin& s, const GravityProcessor::View& v)
{
    g.setColour (s.footBg);
    g.fillRect (Rc (4.f, 326.f, kW - 8.f, 30.f));
    g.setColour (kLime);
    g.fillRect (Rc (4.f, 326.f, kW - 8.f, 3.f));
    using M = GravityProcessor::Mode;
    juce::String t;
    juce::Colour fill = kLime, tc = kInk;
    const bool empty = v.status == GravityProcessor::Status::Empty;
    switch (v.mode)
    {
        case M::Classic:   t = U8 ("IA: APAGADA · CLÁSICO"); fill = kSlate; tc = kPaper; break;
        case M::NoRuntime: t = U8 ("IA: SIN RUNTIME · CLÁSICO"); fill = kPaper; break;
        case M::NoModel:   t = U8 ("IA: FALTA EL MODELO · CLÁSICO"); fill = kPaper; break;
        case M::AiQueued:  t = U8 ("IA: EN COLA · CLÁSICO POR AHORA"); fill = kPaper; break;
        case M::AiRunning: t = v.aiPct > 0 ? U8 ("IA: ") + juce::String (v.aiPct) + U8 (" % AISLADO · RESTO CLÁSICO") : U8 ("IA: AISLANDO… (CLÁSICO POR AHORA)"); fill = kPaper; break;
        case M::AiDone:    t = U8 ("IA: ACTIVA (DEMUCS)"); break;
        case M::AiPartial: t = U8 ("IA: ACTIVA · PARTE PERCUSIVA"); break;
        case M::AiFailed:  t = U8 ("IA: FALLÓ · CLÁSICO"); fill = kPaper; break;
    }
    if (empty)   // antes de cargar nada: el estado real del motor neuronal, sin disfrazarlo
    {
        if (! v.aiWanted) { t = U8 ("IA: APAGADA · CLÁSICO"); fill = kSlate; tc = kPaper; }
        else if (v.aiStatus == AiDrums::Status::NotCompiled || v.aiStatus == AiDrums::Status::NoRuntime) { t = U8 ("IA: SIN RUNTIME · CLÁSICO"); fill = kPaper; tc = kInk; }
        else if (v.aiStatus == AiDrums::Status::Ready) { t = U8 ("IA: LISTA (DEMUCS)"); fill = kLime; tc = kInk; }
        else { t = U8 ("IA: FALTA EL MODELO · CLÁSICO"); fill = kPaper; tc = kInk; }
    }
    if (empty)
    {
        g.setColour (s.footText);
        g.setFont (bodyFont (12.f));
        const bool aiMissing = v.aiWanted && v.aiStatus != AiDrums::Status::Ready && v.aiInfo.isNotEmpty();
        g.drawText (aiMissing ? v.aiInfo : U8 ("Arrastra una canción para empezar"), Rc (18.f, 329.f, 270.f, 27.f), juce::Justification::centredLeft, true);
    }
    else if ((v.mode == M::AiFailed || v.mode == M::NoModel || v.mode == M::NoRuntime) && v.aiError.isNotEmpty())   // el motivo (y el archivo que falta), en el pie, para no ocultarlo
    {
        g.setColour (s.footText);
        g.setFont (bodyFont (11.f));
        g.drawText (v.aiError.substring (0, 80), Rc (18.f, 329.f, 270.f, 27.f), juce::Justification::centredLeft, true);
    }
    else
    {
        g.setColour (s.footText);
        const juce::String hint = (v.bpm > 0 ? juce::String ((int) std::lround (v.bpm)) + " BPM · " : juce::String())
                                  + U8 ("Arrastra el WAV a la Playlist · 24 bits / 44.1 kHz");
        juce::Font f = bodyFont (12.f);
        const float tw = textWidth (f, hint);
        if (tw > 266.f) f = bodyFont (12.f * 266.f / tw);   // el BPM no empuja el texto fuera del pie
        g.setFont (f);
        g.drawText (hint, Rc (18.f, 329.f, 270.f, 27.f), juce::Justification::centredLeft, true);
    }
    pill (g, rAi(), fill, kInk, 2.f, t, 10.f, tc);
}

// ======================================================================= ratón
void GravityEditor::chooseFile()
{
    chooser = std::make_unique<juce::FileChooser> (U8 ("Elige una canción"), juce::File(), "*.wav;*.mp3;*.flac;*.aif;*.aiff;*.ogg");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this] (const juce::FileChooser& fc)
    {
        const auto f = fc.getResult();
        if (f.existsAsFile()) proc.loadSong (f);
        repaint();
    });
}

void GravityEditor::setCleanFromX (float x)
{
    const auto t = rTrack();
    proc.setClean ((x - t.getX()) / t.getWidth());
}

bool GravityEditor::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (juce::File (f).hasFileExtension ("wav;mp3;flac;aif;aiff;ogg")) return true;
    return false;
}

void GravityEditor::filesDropped (const juce::StringArray& files, int, int)
{
    for (const auto& f : files)
        if (juce::File (f).hasFileExtension ("wav;mp3;flac;aif;aiff;ogg")) { proc.loadSong (juce::File (f)); break; }
    repaint();
}

void GravityEditor::mouseMove (const juce::MouseEvent& e)
{
    const auto v = proc.getView();
    const auto h = hitTest (e.position / scale, v);
    switch (h)
    {
        case Hit::Start: case Hit::Fade: case Hit::End: setMouseCursor (juce::MouseCursor::LeftRightResizeCursor); break;
        case Hit::Well: case Hit::Export: setMouseCursor (juce::MouseCursor::DraggingHandCursor); break;
        case Hit::None: setMouseCursor (juce::MouseCursor::NormalCursor); break;
        default: setMouseCursor (juce::MouseCursor::PointingHandCursor); break;
    }
}

void GravityEditor::mouseDown (const juce::MouseEvent& e)
{
    const auto v = proc.getView();
    const auto p = e.position / scale;
    dragHit = hitTest (p, v);
    downPos = p;
    exported = false;
    dragMarks = v.marks;
    switch (dragHit)
    {
        case Hit::Skin: proc.setDark (! v.dark); break;
        case Hit::AiPill: proc.setAiWanted (! v.aiWanted); break;
        case Hit::Tab0: case Hit::Tab1: case Hit::Tab2:
            if (v.status == GravityProcessor::Status::Ready) proc.setTab ((int) dragHit - (int) Hit::Tab0);
            break;
        case Hit::Prev: proc.stepCand (-1); break;
        case Hit::Next: proc.stepCand (+1); break;
        case Hit::Clean: setCleanFromX (p.x); break;
        case Hit::Cancel: proc.cancelWork(); break;
        case Hit::Drop:
            if (v.status == GravityProcessor::Status::Working) proc.cancelWork();
            else chooseFile();
            break;
        default: break;
    }
    if (dragHit == Hit::None && v.status == GravityProcessor::Status::Working && rWell().contains (p)) proc.cancelWork();
    repaint();
}

void GravityEditor::mouseDrag (const juce::MouseEvent& e)
{
    const auto p = e.position / scale;
    const auto v = proc.getView();
    switch (dragHit)
    {
        case Hit::Clean: setCleanFromX (p.x); break;
        case Hit::Start: case Hit::Fade: case Hit::End:
        {
            if (v.wave == nullptr) break;
            auto m = dragMarks;
            const auto s = sampleAt (p.x, *v.wave);
            if (dragHit == Hit::Start) { m.start = std::min (s, m.end - kMinHitSamples); m.fadeStart = std::max (m.fadeStart, m.start); }
            else if (dragHit == Hit::Fade) m.fadeStart = juce::jlimit (m.start, m.end, s);
            else { m.end = std::max (s, m.start + kMinHitSamples); m.fadeStart = std::min (m.fadeStart, m.end); }
            dragMarks = m;
            proc.setMarks (m);
            break;
        }
        case Hit::Well: case Hit::Export:
            if (! exported && p.getDistanceFrom (downPos) > 6.f)
            {
                exported = true;
                const auto f = proc.exportCurrent();
                if (f.existsAsFile())
                    juce::DragAndDropContainer::performExternalDragDropOfFiles (juce::StringArray (f.getFullPathName()), false, this);
            }
            break;
        default: break;
    }
    repaint();
}

void GravityEditor::mouseUp (const juce::MouseEvent&)
{
    const auto v = proc.getView();
    if ((dragHit == Hit::Start || dragHit == Hit::End) && v.wave != nullptr)
    {
        auto m = dragMarks;   // el inicio y el final caen en un cruce por cero: sin clics
        m.start = snapZero (v.wave->buf, m.start, 96);
        m.end = std::max (snapZero (v.wave->buf, m.end, 96), m.start + kMinHitSamples);
        proc.setMarks (m);
    }
    if ((dragHit == Hit::Well || dragHit == Hit::Export) && ! exported)
        proc.preview();
    if (dragHit == Hit::Clean || dragHit == Hit::Start || dragHit == Hit::Fade || dragHit == Hit::End)
        proc.preview();
    dragHit = Hit::None;
    repaint();
}
