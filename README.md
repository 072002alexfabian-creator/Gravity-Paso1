# GRAVITY - Paso 1 (MVP)

Flujo base: archivo -> recorte -> reproduccion -> arrastrar a la DAW. Sin ONNX ni IA.

## Compilar (Windows, VS 2022, CMake 3.22+)
    cmake -S . -B build
    cmake --build build --config Release --target Gravity_VST3
El VST3 queda en `build/Gravity_artefacts/Release/VST3/Gravity.vst3`.
JUCE 8.0.8 se descarga solo (FetchContent). El workflow de GitHub Actions hace lo mismo.

## Uso
- Suelta un WAV, MP3 o FLAC en la ventana (se decodifica en un hilo aparte).
- Puntos blancos: inicio, inicio del fade-out y fin. Inicio y fin saltan al cruce por cero mas cercano.
- CLEAN: forma del fade-out (0 % lineal, 100 % exponencial). Micro-fade-in fijo de 1.5 ms.
- Clic en la onda o en el boton play: audicion. Tambien suena con cualquier nota MIDI.
- Arrastrar la onda o "ARRASTRAR A FL": escribe un WAV 24 bits / 44.1 kHz en la carpeta temporal y lo arrastra a la DAW.
- Rueda: zoom. Shift + rueda: desplazar. Doble clic: encuadrar el golpe.
- Ventana reescalable con proporcion fija (por defecto 540 x 280).
