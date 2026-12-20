# Dónde vive la FFT y el downmix

| Qué | Archivo | Detalle |
|---|---|---|
| FFT radix-2 (`dsp::FFT`), ventana Hann, biquads, remuestreo | `engine/dsp.h` | C++17 puro, sin JUCE |
| Downmix a mono para detección | `AudioBuf::mono()` en `engine/gravity_engine.h` | (L+R)/2. El buffer estéreo original no se modifica |
| Flujo espectral por bandas (N=1024, salto 256, umbral adaptativo) | `engine/oneshot.cpp` (`fluxBand`, `onsetsOf`) | trabaja sobre el mono |
| Espectro del golpe (4096 pts) y clasificación kick/snare/clap | `engine/oneshot.cpp` (`spectrumOf`, `typeFit`) | bandas 40-120, 150-260 Hz y >3 kHz |
| Separación percusiva clásica (HPSS) | `engine/separate.cpp` | usa `dsp::FFT` |
| Puerta espectral de CLEAN | `engine/render.cpp` (`spectralGate`) | N=1024, salto 256; solo se usa con CLEAN > 0 |
| Recorte, CLEAN, exportación | `Source/Common.cpp` (`finishShot`) | trabaja sobre el estéreo original |

## FFT unificada
Toda la FFT del análisis es `juce::dsp::FFT` (orden 10 para el flujo espectral, orden 12 para el espectro de cada golpe),
con ventana Hann y sobre un downmix mono hecho solo para detectar. El estéreo original no se modifica.

- `Source/AudioAnalyzer.cpp` → `AudioAnalyzer::installFft()` instala `juceFftMag` como backend (`setFftBackend`, en `engine/oneshot.h`).
  Lo llama el constructor del procesador. También elige los tramos con `juce::dsp::FFT` (`chooseWindows`).
- `engine/oneshot.cpp` pide sus magnitudes a ese backend (`fftMag`). Sin backend instalado (test de Ubuntu, `engine-test`)
  usa la FFT propia de `engine/dsp.h`, con resultados equivalentes. Así `engine/` sigue compilando sin JUCE.

## Garantía de CLEAN = 0 %
`finishShot` (Source/Common.cpp) devuelve las muestras originales entre dos cruces por cero: sin filtros, sin ganancia,
sin fundido de entrada y sin tocar la cola. El fundido de salida solo existe si el usuario mueve su marcador
(por defecto está en el final del corte). Con CLEAN > 0 los primeros 6-16 ms son del original; nunca hay síntesis.

## Modo de separación (siempre visible)
Pie del plugin y rótulo de la onda indican el modo: `IA: ACTIVA (DEMUCS)` solo cuando los candidatos salen de HT-Demucs.
Si la IA está apagada, falta ONNX Runtime o el modelo, o falla, dice `CLÁSICO` y el motivo.
