#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "PluginProcessor.h"

// Toda la interfaz vive en una vista de 540 x 280 "unidades de diseno".
// El editor la escala con una transformacion afin, asi que la ventana es
// reescalable (proporcion fija) sin que nada se deforme.
class MainView : public juce::Component,
                 public juce::FileDragAndDropTarget
{
public:
    static constexpr int kW = 540;
    static constexpr int kH = 280;

    explicit MainView (GravityProcessor& p);

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;
    void fileDragEnter (const juce::StringArray&, int, int) override;
    void fileDragExit (const juce::StringArray&) override;

    void tick();                 // llamado por el temporizador del editor
    void processorChanged();     // llamado cuando el procesador avisa de cambios

private:
    enum class Mode { None, Start, Fade, End, Clean, WaveArm, ButtonArm, Play };

    double xToSample (float x) const;
    float sampleToX (double s) const;
    void fitToHit();
    void setCleanFromX (float x);
    void startExternalDrag();
    bool hitTestHandle (juce::Point<float> p, GravityProcessor::Marker& which) const;
    juce::Point<float> handlePos (GravityProcessor::Marker m) const;
    void paintWave (juce::Graphics& g);

    GravityProcessor& proc;
    Mode mode = Mode::None;
    bool dragStarted = false;
    bool dragOver = false;

    double viewStart = 0.0, viewLen = 1.0;
    const gravity::Source* lastSource = nullptr;
    int lastSlot = -1, lastHit = -1;
    int lastPlay = -1;
    int loadingPhase = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainView)
};

class GravityEditor : public juce::AudioProcessorEditor,
                      public juce::DragAndDropContainer,
                      private juce::ChangeListener,
                      private juce::Timer
{
public:
    explicit GravityEditor (GravityProcessor&);
    ~GravityEditor() override;

    void resized() override;

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    GravityProcessor& proc;
    MainView view;
    juce::ComponentBoundsConstrainer constrainer;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GravityEditor)
};
