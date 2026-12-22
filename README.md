# Gravity (Paso 2)

Arrastras una canción (WAV, MP3, FLAC) y Gravity, **todo en tu ordenador**:

1. decodifica y detecta el pulso (BPM),
2. divide la canción COMPLETA en bloques con contexto y aísla la batería (HT-Demucs local si está disponible; si no, separación percusiva clásica, rotulada como tal),
3. detecta cada golpe, lo clasifica (kick / snare / clap) y puntúa su limpieza,
4. deja en cada pestaña los 5 más limpios de toda la canción, que van mejorando mientras avanza el análisis.

Botones: GOLPE ◀ ▶ cambia entre los 5, CLEAN limpia más o menos (0 % = el recorte fiel de la fuente), las manijas de la onda
(inicio / fundido / final) recortan, y arrastrar la onda o ARRASTRAR A FL suelta un WAV de 24 bits / 44.1 kHz en la Playlist.
Cualquier nota MIDI reproduce el golpe. Un clic en la píldora de progreso cancela el análisis.

## IA 100 % local (sin descargas al usar el plugin)

El plugin **no descarga nada** cuando lo usas. La IA necesita dos archivos locales:

| Archivo | Dónde |
|---|---|
| `onnxruntime.dll` | junto al plugin (la compilación lo copia) |
| `htdemucs_ft_drums.onnx` (316 MB, licencia MIT) | dentro del bundle (`<plugin>.vst3\Contents\Resources\models`), o en `%APPDATA%\Gravity\models`, o en `%ProgramData%\Gravity\Models` |

Si falta alguno, el pie dice qué (`IA: SIN RUNTIME` / `IA: FALTA EL MODELO` y el archivo exacto) y el análisis se hace con la
separación percusiva clásica, indicada como `CLÁSICO`. `IA: ACTIVA (DEMUCS)` aparece solo cuando todos los bloques salieron del modelo.

## Compilar

Sube el repositorio a GitHub; la acción `build` genera `Gravity-VST3-Windows`. Al **compilar** (no al usar), el CI intenta traer
`htdemucs_ft_drums.onnx` y lo empaqueta dentro del bundle; si esa descarga falla, el build sale igual, sin el modelo dentro, y el
plugin lo dice. ONNX Runtime también se baja en la configuración de CMake (3 intentos); sin él el build sale sin IA y lo indica.

Detalles del motor: `docs/DSP.md`.

## Dos versiones

- **Gravity Kick Lite** (unos 8-10 MB): sin IA ni modelo. Analisis rapido: primer kick en menos de 1 s. Sin boton IA.
- **Gravity Kick** (Full, ~330 MB por el modelo): con IA y boton IA (analisis profundo de toda la cancion).

El CI compila las dos (`matrix` en `.github/workflows/build.yml`) y publica un artefacto por version.
