#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "PluginProcessor.h"

class GravityEditor : public juce::AudioProcessorEditor,
                      public juce::FileDragAndDropTarget,
                      private juce::Timer
{
public:
    explicit GravityEditor (GravityProcessor&);
    ~GravityEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int, int) override;

private:
    using Rc = juce::Rectangle<float>;
    struct Skin
    {
        juce::Colour bg, ink, text, well, wave, handle, tabOff, tabOffText, footBg, footText, skinBg, skinFg, track, logoB, dash;
    };
    enum class Hit { None, Skin, Tab0, Tab1, Tab2, Prev, Next, Clean, Export, Drop, Well, Start, Fade, End, AiPill, Cancel };

    void timerCallback() override;
    Skin makeSkin (bool dark) const;
    juce::Font titleFont (float h) const;
    juce::Font bodyFont (float h) const;
    static float textWidth (const juce::Font&, const juce::String&);
    void pill (juce::Graphics&, Rc, juce::Colour fill, juce::Colour border, float bw, const juce::String&, float fh, juce::Colour tc);
    void strokedText (juce::Graphics&, const juce::String&, juce::Font, float x, float baseline, juce::Colour fill, juce::Colour stroke, float sw);

    void paintHeader (juce::Graphics&, const Skin&, const GravityProcessor::View&);
    void paintTabs (juce::Graphics&, const Skin&, const GravityProcessor::View&);
    void paintWell (juce::Graphics&, const Skin&, const GravityProcessor::View&);
    void paintControls (juce::Graphics&, const Skin&, const GravityProcessor::View&);
    void paintFooter (juce::Graphics&, const Skin&, const GravityProcessor::View&);

    static Rc rSkin();
    static Rc rTab (int i);
    static Rc rWell();
    static Rc rPrev();
    static Rc rNext();
    static Rc rTrack();
    static Rc rExport();
    static Rc rAi();
    float xOf (juce::int64 sample, const gravity::Wave&) const;
    juce::int64 sampleAt (float x, const gravity::Wave&) const;
    Hit hitTest (juce::Point<float> p, const GravityProcessor::View&) const;
    void chooseFile();
    void setCleanFromX (float x);

    GravityProcessor& proc;
    juce::Typeface::Ptr titleFace, bodyFace;
    float scale = 1.0f;
    Hit dragHit = Hit::None;
    juce::Point<float> downPos;
    bool exported = false;
    gravity::Marks dragMarks;
    std::unique_ptr<juce::FileChooser> chooser;
    GravityProcessor::View view;
    bool wasBusy = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GravityEditor)
};
