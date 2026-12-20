// Gravity - aislamiento de bateria con IA (HT-Demucs, especialista en drums, formato ONNX).
// El runtime (onnxruntime.dll) y el modelo son opcionales: si faltan, el plugin usa el metodo clasico.
#pragma once
#include <functional>
#include <memory>
#include <juce_core/juce_core.h>
#include "../engine/gravity_engine.h"

namespace AiDrums {

// true si esta compilacion trae el runtime de IA y la libreria se encuentra junto al plugin.
bool runtimeAvailable();

// Estado real del motor neuronal (no basta con que exista la DLL: se comprueba que cargue y que el modelo este en disco).
enum class Status { NotCompiled, NoRuntime, NoModel, Ready };
Status status();

// Nombre del modelo local (HT-Demucs fine-tuned a bateria, ONNX, MIT). El plugin NO descarga nada al usarse.
juce::String modelFileName();
// Texto corto y exacto de lo que falta ("" si todo esta listo): runtime, modelo, o modelo incompleto.
juce::String missingInfo();

// Carpetas donde se busca el modelo, todas locales y en este orden:
//   <plugin>.vst3\Contents\Resources\models, <carpeta del plugin>\models, <carpeta del plugin>,
//   %APPDATA%\Gravity\models, %ProgramData%\Gravity\Models

// Sesion de HT-Demucs. El modelo se carga UNA vez (open) y se reutiliza para todos los bloques de la cancion.
class Separator {
public:
    ~Separator();
    // nullptr si falta el runtime o el modelo: 'err' dice cual (nunca intenta descargar).
    static std::unique_ptr<Separator> open(juce::String& err);
    // El modelo (316 MB) se carga UNA vez por proceso y se reutiliza para cada cancion nueva (sin esperar la carga otra vez).
    static std::shared_ptr<Separator> shared(juce::String& err);
    // Aisla la bateria de 'in' (44.1 kHz estereo). 'drums' sale con la misma longitud.
    // 'progress' recibe 0..1 y devuelve false para cancelar.
    bool separate(const gravity::AudioBuf& in, gravity::AudioBuf& drums, const std::function<bool(float)>& progress, juce::String& err);

private:
    Separator();
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// Etapa 2 (opcional): limpieza neuronal de un golpe suelto con un segundo modelo ONNX de mascara espectral.
// Contrato del modelo (archivo `gravity_debleed.onnx`, junto al plugin, en %APPDATA%\Gravity\models o en %ProgramData%\Gravity\Models):
//   entrada `mag`  float32 [1, 2, 2048, 512]  magnitud de la STFT (n_fft 4096, salto 1024, ventana Hann, centrada) del golpe estereo a 44.1 kHz
//   salida  `mask` float32 [1, 2, 2048, 512]  mascara suave 0..1 que se multiplica por la STFT original (se conserva la fase)
// Si el modelo no esta instalado, deBleedAvailable() es false y el plugin lo avisa; nunca se finge que se limpio.
bool deBleedAvailable();
// Devuelve false (y deja 'shot' intacto) si no hay modelo o falla; 'err' dice por que.
bool deBleed(gravity::AudioBuf& shot, juce::String& err);

}  // namespace AiDrums
