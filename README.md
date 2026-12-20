# Gravity (Paso 2)

Arrastras una canción (WAV, MP3, FLAC) y Gravity:

1. elige los tramos con más batería,
2. aísla la batería (HT-Demucs vía ONNX si la IA está activa; si no, separación percusiva clásica),
3. detecta cada golpe, lo clasifica (kick / snare / clap) y puntúa su limpieza,
4. deja en cada pestaña los 5 más limpios, con el filtrado, la caída, el fundido y la normalización (-1 dB) de una librería de samples.

Botones: GOLPE ◀ ▶ cambia entre los 5, CLEAN limpia más o menos, las manijas de la onda (inicio / fundido / final) recortan,
y arrastrar la onda o ARRASTRAR A FL suelta un WAV de 24 bits / 44.1 kHz en la Playlist. Cualquier nota MIDI reproduce el golpe.

Compilar: sube el repositorio a GitHub; la acción `build` genera `Gravity-VST3-Windows`.
IA: la primera vez descarga el modelo (unos 316 MB). Si falta el runtime o el modelo, el pie del plugin dice "IA: NO DISPONIBLE" y se usa el método clásico.
