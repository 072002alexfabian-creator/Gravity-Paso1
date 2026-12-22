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
constexpr float kWy0 = 128.f, kWy1 = 238.f;   // altura de las manijas dentro del pozo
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
GravityEditor::Rc GravityEditor::rWell() { return { 18.f, 108.f, 524.f, 148.f }; }
GravityEditor::Rc GravityEditor::rPrev() { return { 66.f, 271.f, 28.f, 28.f }; }
GravityEditor::Rc GravityEditor::rNext() { return { 144.f, 271.f, 28.f, 28.f }; }
GravityEditor::Rc GravityEditor::rTrack() { return { 232.f, 279.f, 104.f, 12.f }; }
GravityEditor::Rc GravityEditor::rExport() { return { 394.f, 264.f, 148.f, 42.f }; }
GravityEditor::Rc GravityEditor::rAi() { return { 406.f, 14.f, 52.f, 28.f }; }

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
#if ! GRAVITY_LITE
    if (rAi().contains (p)) return Hit::AiPill;
#endif
    if (v.status != St::Working && juce::Rectangle<float> (190.f, 12.f, 260.f, 32.f).contains (p) && v.status == St::Ready) return Hit::Drop;
    const bool ready = v.status == St::Ready && v.wave != nullptr;
    if (ready)
    {
        if (rPrev().contains (p)) return Hit::Prev;
        if (rNext().contains (p)) return Hit::Next;
        if (rTrack().expanded (8.f, 12.f).contains (p)) return Hit::Clean;
        if (rExport().contains (p)) return Hit::Export;
        if (v.refining && juce::Rectangle<float> (rWell().getCentreX() - 160.f, rWell().getY() + 4.f, 320.f, 20.f).contains (p)) return Hit::Cancel;   // solo la pastilla cancela: la onda se puede arrastrar mientras se afina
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
    paintWell (g, s, v);
    paintControls (g, s, v);
}

void GravityEditor::paintHeader (juce::Graphics& g, const Skin& s, const GravityProcessor::View& v)
{
    g.saveState();
    g.addTransform (juce::AffineTransform::rotation (-0.0524f, 30.f, 60.f));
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
    // KICK debajo, mas grande: verde con contorno negro (en el tema negro, ademas, sombra clara para que se despegue del fondo)
    const auto fk = titleFont (46.f);
    const juce::String kick = "KICK";
    float kx = 54.f;
    for (int i = 0; i < kick.length(); ++i)
    {
        const auto ch = kick.substring (i, i + 1);
        if (v.dark)
            strokedText (g, ch, fk, kx + 3.f, 97.f, kPaper, kPaper, 6.f);
        strokedText (g, ch, fk, kx, 94.f, kLime, kInk, 6.f);
        kx += textWidth (fk, ch) + 3.f;
    }
    g.restoreState();

    if (v.song.isNotEmpty())
    {
        g.setColour (s.text.withAlpha (0.75f));
        g.setFont (bodyFont (12.f));
        g.drawText (v.song.toUpperCase(), juce::Rectangle<float> (190.f, 14.f, 210.f, 28.f), juce::Justification::centred, true);
    }
#if ! GRAVITY_LITE
    {   // boton IA: analisis profundo. Apagado hasta que hay cancion; verde mientras trabaja o cuando ya termino
        const bool can = v.status == GravityProcessor::Status::Ready && v.aiRuntime && v.aiStatus == AiDrums::Status::Ready;
        g.beginTransparencyLayer (can || v.deepRunning ? 1.0f : 0.4f);
        const bool lit = v.deepRunning || v.deepDone;
        pill (g, rAi(), lit ? kLime : s.skinBg, kInk, 3.f, v.deepRunning ? U8 ("IA…") : juce::String ("IA"), 13.f, lit ? kInk : s.skinFg);
        g.endTransparencyLayer();
    }
#endif
    pill (g, rSkin(), s.skinBg, kInk, 3.f, v.dark ? "CLARO" : "NEGRO", 12.f, s.skinFg);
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
        dropZone (U8 ("SIN KICKS LIMPIOS"), U8 ("prueba suelta otra canción"));
        return;
    }

    g.setColour (s.well);
    g.fillRoundedRectangle (r, 14.f);

    if (v.status == St::Working || (v.status == St::Ready && v.refining))   // analizando: tarjeta grande con barra, tambien con candidatos ya listos
    {
        {   // verde con contorno negro: se lee igual sobre el pozo claro y sobre el oscuro
            const auto ft = titleFont (20.f);
            const juce::String label = (v.text.isEmpty() ? U8 ("ANALIZANDO") : v.text) + " " + juce::String ((int) std::round (v.progress * 100.f)) + " %";
            strokedText (g, label, ft, r.getCentreX() - textWidth (ft, label) * 0.5f, r.getY() + 43.f, kLime, kInk, 4.f);
        }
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

        // onda real: una columna por pixel, min/max exactos de las muestras (mezcla mono); linea fina como en los bocetos.
        // Un kick (grave) se ve como una sinusoide que decae; un snare (ruido) como una franja densa.
        const int ns = (int) w.buf.size();
        const int nc = std::max (2, (int) (kWx1 - kWx0));
        juce::Path wave;
        for (int c = 0; c < nc; ++c)
        {
            const int i0 = (int) ((long long) c * ns / nc), i1 = std::max (i0 + 1, (int) ((long long) (c + 1) * ns / nc));
            float hi = -1e9f, lo = 1e9f;
            for (int i = i0; i < std::min (i1 + 1, ns); ++i)   // +1: la columna comparte la muestra del borde y la linea no se corta
            {
                const float m = 0.5f * (w.buf.l[(size_t) i] + w.buf.r[(size_t) i]);
                hi = std::max (hi, m); lo = std::min (lo, m);
            }
            const float x = kWx0 + (float) c;
            const float yh = mid - hi / pk * amp, yl = mid - lo / pk * amp;
            if (c == 0) wave.startNewSubPath (x, yh); else wave.lineTo (x, yh);
            if (yl - yh > 0.6f) wave.lineTo (x + 0.5f, yl);
        }
        g.setColour (s.wave);
        g.strokePath (wave, juce::PathStrokeType (1.9f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        // lo que queda fuera del recorte se atenua
        const float xs = xOf (v.marks.start, w), xf = xOf (v.marks.fadeStart, w), xe = xOf (v.marks.end, w);
        g.setColour (s.well.withAlpha (0.72f));
        if (xs > kWx0) g.fillRect (Rc (kWx0 - 2.f, r.getY() + 3.f, xs - kWx0 + 2.f, r.getHeight() - 6.f));
        if (xe < kWx1) g.fillRect (Rc (xe, r.getY() + 3.f, kWx1 - xe + 2.f, r.getHeight() - 6.f));

        // manijas: inicio (linea vertical) y fundido (punto arriba, pendiente hasta el final)
        g.setColour (s.handle);
        g.drawLine (xs, kWy0, xs, kWy1, 2.f);
        {   // el fundido se dibuja con la misma curva suave que se aplica al audio: (1 - t)^1.6, casi recta
            juce::Path fade;
            for (int k = 0; k <= 24; ++k)
            {
                const float t = (float) k / 24.f;
                const float gain = std::pow (1.f - t, 1.6f);
                const float px = xf + (xe - xf) * t, py = kWy0 + (kWy1 - kWy0) * (1.f - gain);
                if (k == 0) fade.startNewSubPath (px, py); else fade.lineTo (px, py);
            }
            g.strokePath (fade, juce::PathStrokeType (2.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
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
              juce::String (v.found[0]) + src, 10.f, kInk);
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
    g.drawText ("GOLPE", Rc (18.f, 271.f, 46.f, 28.f), juce::Justification::centredLeft, false);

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
    g.drawText (ready ? juce::String (v.cur + 1) + " / " + juce::String (v.count) : juce::String (U8 ("– / –")), Rc (96.f, 271.f, 48.f, 28.f), juce::Justification::centred, false);

    g.setFont (bodyFont (12.f));
    g.drawText ("CLEAN", Rc (184.f, 271.f, 46.f, 28.f), juce::Justification::centredLeft, false);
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
    pill (g, Rc (344.f, 275.f, 42.f, 20.f), kLime, kInk, 2.f, ready ? juce::String ((int) std::round (v.clean * 100.f)) + " %" : juce::String (U8 ("— %")), 11.f, kInk);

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
    const Rc fr (4.f, 326.f, kW - 8.f, 30.f);
    g.setColour (s.footBg);
    g.fillRect (fr);
    if (v.dark)   // tema negro: el pie lleva lineas diagonales en vez de blanco liso
    {
        g.saveState();
        g.reduceClipRegion (fr.toNearestInt());
        g.setColour (kInk);
        for (float x = fr.getX() - fr.getHeight(); x < fr.getRight() + fr.getHeight(); x += 8.f)
        {
            juce::Path ln;
            ln.startNewSubPath (x, fr.getBottom());
            ln.lineTo (x + fr.getHeight(), fr.getY());
            g.strokePath (ln, juce::PathStrokeType (2.f));
        }
        g.restoreState();
    }
    g.setColour (v.dark ? kInk : kLime);
    g.fillRect (Rc (4.f, 326.f, kW - 8.f, 3.f));
    using M = GravityProcessor::Mode;
    // sin textos fijos; solo si la IA falla se dice el motivo (el motor no se disfraza)
    if ((v.mode == M::AiFailed || v.mode == M::NoModel || v.mode == M::NoRuntime) && v.aiError.isNotEmpty())
    {
        const Rc tb (14.f, 331.f, kW - 28.f, 22.f);
        g.setColour (kInk.withAlpha (0.85f));
        g.fillRoundedRectangle (tb, 11.f);
        g.setColour (kPaper);
        g.setFont (bodyFont (11.f));
        g.drawText (U8 ("IA: ") + v.aiError.substring (0, 90), tb.reduced (10.f, 0.f), juce::Justification::centredLeft, true);
    }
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
        case Hit::AiPill: proc.deepAnalyze(); break;   // IA: analisis profundo de toda la cancion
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
