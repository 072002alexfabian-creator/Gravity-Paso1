#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <memory>

#include "Common.h"

// Reglas de hilos:
//  - "Hilo de mensajes": todo lo marcado (UI, estado, render del clip).
//  - Hilo de audio: processBlock solo toca 'active', 'pending' y la cola 'retireFifo'.
//    No reserva ni libera memoria: los clips nuevos llegan por un puntero atomico
//    y los viejos vuelven al hilo de mensajes por una cola sin bloqueos (AbstractFifo).
class GravityProcessor : public juce::AudioProcessor,
                         public juce::ChangeBroadcaster
{
public:
    enum class Marker { Start, Fade, End };

    GravityProcessor();
    ~GravityProcessor() override;

    // ---- AudioProcessor
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // ---- API del hilo de mensajes
    void loadFile (const juce::File& file);
    void finishLoad (std::shared_ptr<gravity::Source> src, int generation, const juce::String& error);

    std::shared_ptr<const gravity::Source> getSource() const { return source; }
    bool isLoading() const { return loading; }
    juce::String getError() const { return lastError; }

    int getSlotIndex() const { return activeSlot; }
    void setActiveSlot (int i);
    int getHitCount() const;
    int getHitIndex() const;
    void stepHit (int delta);
    gravity::Hit getHit() const;
    void moveMarker (Marker m, juce::int64 samplePos);

    float getClean() const { return slots[(size_t) activeSlot].clean; }
    void setClean (float v);

    bool isDark() const { return dark; }
    void setDark (bool d);

    void preview() { previewFlag.store (true); }
    int getPlayPos() const { return playPosShown.load (std::memory_order_relaxed); }
    double getHostRate() const { return hostRate.load(); }

    juce::File exportCurrentHit();
    void drainRetired();

private:
    class LoadJob;

    void buildDefaultHits();
    void publishClip();
    gravity::Hit& currentHit();

    // --- estado del hilo de mensajes
    std::shared_ptr<gravity::Source> source;
    gravity::Slot slots[3];
    int activeSlot = 0;
    bool dark = true;
    bool loading = false;
    juce::String lastError;
    juce::String filePath;
    juce::ValueTree restoreState;
    int exportCounter = 0;

    juce::ThreadPool pool { 1 };
    std::atomic<int> loadGen { 0 };
    std::shared_ptr<std::atomic<bool>> alive { std::make_shared<std::atomic<bool>> (true) };

    // --- puente hacia el hilo de audio
    std::atomic<gravity::Clip*> pending { nullptr };
    juce::AbstractFifo retireFifo { 16 };
    gravity::Clip* retireSlots[16] {};
    std::atomic<bool> previewFlag { false };
    std::atomic<double> hostRate { 44100.0 };
    std::atomic<int> playPosShown { -1 };

    // --- solo hilo de audio
    gravity::Clip* active = nullptr;
    int playPos = 0;
    bool playing = false;
    float voiceGain = 1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GravityProcessor)
};
