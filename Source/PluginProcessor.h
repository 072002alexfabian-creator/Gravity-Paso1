#pragma once
#include <thread>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>

#include "AiDrums.h"
#include "Common.h"

class GravityProcessor : public juce::AudioProcessor
{
public:
    enum class Status { Empty, Working, Ready, Error };
    // De donde salen los candidatos que se ven ahora (nunca se presenta la via clasica como si fuera IA)
    enum class Mode
    {
        Classic,     // IA apagada por el usuario: separacion percusiva clasica
        NoRuntime,   // la IA esta pedida pero este build / equipo no trae ONNX Runtime: clasica
        NoModel,     // hay runtime pero falta (o esta incompleto) el modelo .onnx local: clasica; el pie dice cual falta
        AiQueued,    // la IA esta pedida y disponible, pero aun no empezo: se analiza la cancion con la via clasica
        AiRunning,   // la IA esta aislando bloques; los que aun no pasaron por ella siguen siendo clasicos
        AiDone,      // candidatos aislados por HT-Demucs (toda la cancion)
        AiPartial,   // HT-Demucs solo en los bloques con mas percusion; el resto, clasico
        AiFailed     // la IA fallo o falta el modelo (el motivo va en aiError): clasica
    };

    struct View
    {
        Status status = Status::Empty;
        float progress = 0;
        Mode mode = Mode::Classic;
        AiDrums::Status aiStatus = AiDrums::Status::NotCompiled;   // estado real del runtime / modelo
        juce::String aiError;
        bool refining = false;   // sigue analizando en segundo plano (ya hay candidatos de lo analizado hasta ahora)
        float coverage = 1.0f;   // parte de la cancion ya analizada (0..1)
        double bpm = 0;          // pulso detectado (0 = sin pulso claro)
        juce::String aiInfo;     // que falta para la IA (runtime / modelo), tal cual la ve el usuario
        int aiPct = 0;           // % de la cancion cuyos candidatos salen de la IA
        juce::String text;       // lo que esta haciendo / el error
        juce::String song;
        int tab = 0;
        int cur = 0, count = 0;  // golpe actual y cuantos hay en la pestana
        int found[3] = { 0, 0, 0 };
        float clean = 1.0f;
        bool dark = false;
        bool aiWanted = true, aiRuntime = false;
        bool deepRunning = false, deepDone = false;   // boton IA: analisis profundo en curso / terminado
        std::shared_ptr<const gravity::Wave> wave;   // golpe actual (sin marcar) para dibujar
        gravity::Marks marks;
        double shotMs = 0;
    };

    GravityProcessor();
    ~GravityProcessor() override;

    // ---- acciones de la interfaz (hilo de mensajes)
    void loadSong (const juce::File& f);
    void cancelWork();
    void setTab (int t);
    void stepCand (int dir);
    void setClean (float v);
    void setMarks (const gravity::Marks& m);
    void setDark (bool d);
    void setAiWanted (bool b);
    void deepAnalyze();           // boton IA: IA sobre toda la cancion
    void preview (float velocity = 1.0f);
    juce::File exportCurrent();   // WAV 24 bits / 44.1 kHz listo para arrastrar
    View getView() const;
    std::function<void()> onChanged;   // se llama desde cualquier hilo

    // ---- AudioProcessor
    const juce::String getName() const override { return "Gravity"; }
    void prepareToPlay (double sampleRate, int) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override { return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo() || l.getMainOutputChannelSet() == juce::AudioChannelSet::mono(); }
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

private:
    class Worker;
    friend class Worker;

    void refreshAiStatus();             // comprueba de verdad runtime y modelo (no se llama desde paint)
    void warmModel();                   // carga el modelo de IA en segundo plano (una vez); lo llama el analisis, no la apertura
    void publishClip();                 // recorta + limpia el golpe actual y lo deja listo para el audio
    void notify() { if (onChanged) onChanged(); }
    static juce::String typeName (int t);

    mutable juce::CriticalSection lock;
    std::array<gravity::Slot, 3> slots;
    int tab = 0;
    float clean = 1.0f;
    bool dark = false, aiWanted = true;
    bool deepRunning = false, deepDone = false;
    juce::File currentFile;
    Status status = Status::Empty;
    bool refining = false;
    bool userTouched = false;           // el usuario ya eligio / edito un golpe: se conserva aunque cambie el orden
    float coverage = 1.0f;
    int aiPct = 0;
    double bpm = 0;
    juce::String aiInfoCached;
    Mode mode = Mode::Classic;
    AiDrums::Status aiStatusCached = AiDrums::Status::NotCompiled;
    juce::String aiError;
    float progress = 0;
    juce::String text, songName;
    gravity::AudioBuf lastOut;          // el golpe terminado (lo que se exporta)
    std::unique_ptr<Worker> worker;
    std::vector<std::unique_ptr<Worker>> retiredWorkers;   // analisis de canciones reemplazadas, terminando en segundo plano
    std::atomic<const void*> activeWorker { nullptr };
    std::thread statusThread;            // comprueba runtime/modelo sin bloquear la apertura
    juce::CriticalSection preloadLock;
    std::thread preloadThread;           // carga el modelo de IA en segundo plano; se espera al destruir el plugin (no puede sobrevivir a la DLL)

    // camino del audio sin bloqueos
    std::atomic<gravity::Clip*> pending { nullptr };
    gravity::Clip* active = nullptr;    // solo lo toca el hilo de audio
    static constexpr int kRetire = 16;
    juce::AbstractFifo retireFifo { kRetire };
    std::array<gravity::Clip*, kRetire> retired {};
    std::atomic<bool> trigger { false };
    std::atomic<float> triggerGain { 1.0f };
    std::atomic<double> hostRate { 44100.0 };
    int playPos = 0;
    float playGain = 1.0f;
    bool playing = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GravityProcessor)
};
