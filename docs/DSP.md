# Análisis de la canción completa

```
archivo → decode (44.1 kHz estéreo, original intacto)
        → tempo       BPM de toda la canción (flujo grave+agudo con juce::dsp::FFT, autocorrelación en rejilla de corcheas)
        → planTiles   bloques: núcleo 6.6 s + 0.6 s de contexto a cada lado (= 7.8 s, un segmento de HT-Demucs)
        → tileOrder   los bloques con más bombo+caja a la vez van primero (juce::dsp::FFT orden 10, Hann, mono)
        → fase clásica   TODOS los bloques, en un juce::ThreadPool (núcleos - 1, máx. 8). El primer bloque se hace en el
                         hilo del análisis: candidatos en pantalla en < 1 s. Cada bloque listo mejora los candidatos.
        → fase IA        (solo si hay runtime + modelo LOCALES) HT-Demucs, solo el stem de batería, un bloque cada vez.
                         La sesión del modelo se abre UNA vez por canción (AiDrums::Separator). Un bloque de 7.8 s = una
                         sola pasada. Cada bloque listo reemplaza al clásico en el HitPool; el resto sigue siendo clásico.
        → caché          resultado completo en disco por hash del archivo + modo (IA sí/no) + versión.
```

* **Sin recortar la canción**: `planTiles` cubre del segundo 0 al final (un resto < 1.5 s se une al último bloque).
* **Solape con propiedad**: cada golpe pertenece al bloque cuyo núcleo contiene su inicio (`analyzeTile`). El contexto de 0.6 s
  permite medir limpieza y cola de los golpes cercanos a una costura con audio real a ambos lados. No se suman stems en las
  uniones (no hay costura que oír) y ningún golpe se cuenta dos veces.
* **Resultado independiente del orden y de los hilos**: `HitPool` guarda el resultado por bloque; con 1 o con 2 hilos
  salen exactamente los mismos golpes (comprobado con `tests/fulltrack_test.cpp`).
* **Reordenación en vivo**: tras cada bloque se recalculan los 5 mejores de cada tipo de **toda** la canción analizada hasta
  ese momento. Si el usuario ya eligió o editó un golpe, ese mismo golpe (se reconoce por su segundo en la canción) se
  mantiene aunque cambie el orden.
* **Memoria**: de cada tipo solo se conserva el audio de los 16 mejores por capa (clásica / IA); del resto solo los datos.
* **Sin descargas al usar**: `AiDrums` no contiene ningún código de red. Busca `htdemucs_ft_drums.onnx` en
  `<bundle>\Contents\Resources\models`, `<plugin>\models`, la carpeta del plugin, `%APPDATA%\Gravity\models` y
  `%ProgramData%\Gravity\Models`. Un archivo de menos de 250 MB se trata como incompleto.
* **BPM**: informativo (pie del plugin). Hay ambigüedad de octava (un tema a 150 puede salir como 75).
* **Cancelar** (clic en la píldora de progreso): se conserva lo ya analizado y la interfaz dice qué % de la canción cubre.
  Una IA cancelada o fallida **no** cuenta como IA: se descartan sus bloques y vuelven los candidatos clásicos.

# Dónde vive la FFT y el downmix

| Qué | Archivo | Detalle |
|---|---|---|
| FFT radix-2 (`dsp::FFT`), ventana Hann, biquads, remuestreo | `engine/dsp.h` | C++17 puro, sin JUCE |
| Downmix a mono para detección | `AudioBuf::mono()` en `engine/gravity_engine.h` | (L+R)/2. El buffer estéreo original no se modifica |
| Orden de bloques por actividad percusiva | `Source/AudioAnalyzer.cpp` (`tileOrder`) | `juce::dsp::FFT` orden 10 + Hann sobre el mono |
| Flujo espectral por bandas (N=1024, salto 256, umbral adaptativo) | `engine/oneshot.cpp` (`fluxBand`, `onsetsOf`) | trabaja sobre el mono |
| Espectro del golpe (4096 pts) y clasificación kick/snare/clap | `engine/oneshot.cpp` (`spectrumOf`, `typeFit`) | bandas 40-120, 150-260 Hz y >3 kHz |
| Bloques, golpes propios, `HitPool` | `engine/fulltrack.h/.cpp` | C++17 puro, sin JUCE |
| Fase clásica multihilo y fase IA | `Source/AudioAnalyzer.cpp` (`analyzeClassic`, `analyzeAi`) | `juce::ThreadPool` |
| Separación percusiva clásica (HPSS) | `engine/separate.cpp` | usa `dsp::FFT` |
| Puerta espectral de CLEAN | `engine/render.cpp` (`spectralGate`) | N=1024, salto 256; solo se usa con CLEAN > 0 |
| Recorte, CLEAN, exportación | `Source/Common.cpp` (`finishShot`) | trabaja sobre el estéreo original |

## FFT unificada
Toda la FFT del análisis es `juce::dsp::FFT` (orden 10 para el flujo espectral, orden 12 para el espectro de cada golpe),
con ventana Hann y sobre un downmix mono hecho solo para detectar. El estéreo original no se modifica.

- `Source/AudioAnalyzer.cpp` → `AudioAnalyzer::installFft()` instala `juceFftMag` como backend (`setFftBackend`, en `engine/oneshot.h`).
  Lo llama el constructor del procesador. `juceFftMag` usa un objeto `juce::dsp::FFT` por tamaño **y por hilo** (no es reentrante).
- `engine/oneshot.cpp` pide sus magnitudes a ese backend (`fftMag`). Sin backend instalado (test de Ubuntu, `engine-test`)
  usa la FFT propia de `engine/dsp.h`, con resultados equivalentes. Así `engine/` sigue compilando sin JUCE.

## Garantía de CLEAN = 0 %
`finishShot` (Source/Common.cpp) devuelve las muestras originales entre dos cruces por cero: sin filtros, sin EQ, sin ganancia
y sin tocar la fase. Lo único que se aplica es un micro-fundido de entrada de 1 ms (coseno alzado) y el fundido de salida hasta
el marcador final (por defecto, los últimos 12 ms del corte). Con CLEAN > 0 los primeros 6-16 ms son del original;
nunca hay síntesis.

## Modo de separación (siempre visible)
Pie del plugin y rótulo de la onda indican el modo real:

| Pie | Significa |
|---|---|
| `IA: APAGADA · CLÁSICO` | el usuario apagó la IA |
| `IA: SIN RUNTIME · CLÁSICO` | este build / equipo no trae ONNX Runtime (el pie dice qué falta) |
| `IA: FALTA EL MODELO · CLÁSICO` | hay runtime pero falta o está incompleto `htdemucs_ft_drums.onnx` (el pie dice dónde ponerlo) |
| `IA: EN COLA · CLÁSICO POR AHORA` | hay IA disponible pero la fase clásica aún no terminó |
| `IA: AISLANDO…` / `IA: n % AISLADO · RESTO CLÁSICO` | HT-Demucs está procesando bloques; los que no pasaron por ella siguen siendo clásicos |
| `IA: ACTIVA (DEMUCS)` | **todos** los bloques salen de HT-Demucs |
| `IA: FALLÓ · CLÁSICO` | la IA falló o se canceló (el motivo va en el pie); se muestran los candidatos clásicos |

## Cambios 20-dic (kick, seleccion, velocidad, onda)
- Kick: la limpieza del bombo suma un termino `heft` (20 %): peso 30-90 Hz medido 15 ms despues del clic y ausencia de ruido >400 Hz. El limitador de caida del bombo es 2.5x mas permisivo (cuerpo grave mas largo).
- Seleccion: con 4 o mas bloques de IA listos, los candidatos salen solo de bloques de IA (no se mezclan puntuaciones clasicas y de IA).
- Velocidad: la IA procesa hasta 10 bloques con mas percusion (`kAiMaxTiles`) y se detiene antes si ya hay 5 candidatos limpios (clean >= 0.62) de cada tipo; el resto queda clasico y la interfaz lo dice (`IA: ACTIVA · PARTE PERCUSIVA`, `GOLPES · IA PARCIAL`). Hilos de ONNX Runtime: max(2, min(16, nucleos-1)). La cache parcial usa la clave `_ai1_v5p`.
- Onda: picos cada 32 muestras, contorno suavizado de 5 puntos con relleno claro.
- Fidelidad (`maskFromMix`): el stem de Demucs se usa como guia, no como audio. Mascara suave por bin |stem|/|mezcla| (STFT 2048, salto 512, Hann, suavizado en frecuencia) aplicada a la mezcla ORIGINAL del bloque; el golpe conserva el grave, el ataque y la fase reales de la cancion. En la prueba con un bloque de la cancion: el primer kick pasa de clean 0.48 / heft 0.52 a clean 0.51 / heft 0.63.
- CLEAN sin adelgazar (`restoreBody`): tras limpiar, el cuerpo del golpe (kick < 160 Hz, snare 120-450 Hz, clap 700-3500 Hz al 60 %) se toma otra vez del corte original; con CLEAN al 100 % el grave del kick cambia -0.1...-0.3 dB (antes -1...-2 dB). El nivel del corte original se conserva (ya no se normaliza a -1 dB).
- Seleccion robusta (20-dic): `decayFactor` penaliza kick, snare y clap que siguen sonando tras el ataque (potencia 100-250 ms y 150-300 ms vs primeros 40 ms: shaker, hi-hat abierto, platillo, otra nota), con piso 0.55 para no vaciar la lista; un snare o clap cortado antes de 140 ms tambien baja; `HitPool::best` toma los mejores 3n y descarta los que no se parecen espectralmente al resto (consenso por mediana de 6 bandas) antes de quedarse con n; `maskFromMix` deja pasar el grave ORIGINAL (20-150 Hz) en los instantes donde el golpe domina el grave (el tono del kick sale de la mezcla, no del stem recortado).
- Cancion nueva al instante: el analisis anterior se avisa de que pare y termina solo en segundo plano (ya no se espera a su bloque de IA ni escribe en pantalla); el modelo de IA se carga una vez por proceso (`Separator::shared`) y se reutiliza.

## Velocidad de la IA y rescate de graves (diciembre 2026)

- **Precarga del modelo**: al crear el procesador se carga HT-Demucs en un hilo aparte (`Separator::shared`), asi la primera cancion no espera la carga (~8 s medidos en FL Studio).
- **Tope de tiempo real**: `analyzeAi` para tras `kAiBudgetSec` (18 s de IA, minimo 2 bloques) y como mucho `kAiMaxTiles = 6` bloques. La parada temprana exige 5 candidatos de IA por tipo con limpieza >= 0.55 tras 3 bloques. Lo no cubierto queda en modo clasico (etiqueta "IA PARCIAL").
- **Rescate de graves (`rescueLowEnd`, `analyzeTileClassic`)**: el HPSS manda al canal armonico el cuerpo tonal del bombo; en 3 de 6 canciones de prueba (Feid, LE SSERAFIM, ATEEZ) el stem percusivo no tenia kicks. Se detectan ataques de grave (< 150 Hz, subida >= 5 dB en 9 ms) y se devuelve al stem la banda grave solo ~220 ms alrededor de cada uno. Ese stem se usa **solo para kicks**; snare y clap salen del stem original (usarlo para todo hundia los snares).
- Resultados (clasico, 2 hilos, ~28x tiempo real): 8 canciones, 5 candidatos por tipo en todas salvo snares en baladas (Justin Bieber: 7 snares detectados, 3 elegidos).

## Consolidacion de golpes iguales (promediado coherente)

Las herramientas publicas de este tipo describen el resultado como "limpiado a partir de N golpes" y "agrupa cada golpe por sonido". La idea (tecnica publica de promediado coherente): en musica hecha con samples el mismo kick/snare/clap se repite identico muchas veces y lo que suena encima (voz, bajo, hi-hat) cambia en cada golpe.

`consolidateInto` (engine/fulltrack.cpp), al elegir los 5 de cada pestana:
1. busca en el pool los golpes del mismo tipo con firma espectral parecida (L1 de 6 bandas <= 0.30);
2. los alinea con el elegido (correlacion normalizada en los primeros 80 ms, +-4 ms) y exige correlacion >= 0.90 (si no es el mismo sonido no se mezcla);
3. iguala niveles por minimos cuadrados y toma la MEDIANA muestra a muestra (estereo, por canal);
4. si no hay al menos 2 golpes iguales ademas del elegido, devuelve el golpe tal cual; donde quedan menos de 3 muestras (cola) se deja el original.

Coste: ~0.05 s por llamada a `best`. Medido en 4 canciones, la cola 100-250 ms cambia 0-1 dB (la seleccion ya descartaba los sucios); la ventaja esperable es contra interferencias que no se repiten (voz, bajo): no medida con IA en este entorno. `DrumHit::merged` dice de cuantos golpes sale cada one-shot.

## Auditoria interna (21 dic 2026): fallos corregidos

| Fallo | Riesgo | Correccion |
|---|---|---|
| Hilo de precarga del modelo `detach()`ado | Si FL descarga el plugin mientras carga, el hilo ejecuta codigo de una DLL ya descargada (cuelgue) | Hilo propio del procesador (`preloadThread`), se espera en el destructor |
| `onnxruntime.dll` cerrada por el destructor estatico | Sus hilos siguen vivos al cerrar/descargar | `Ort` en el heap, nunca se cierra |
| Detector de ataques de grave con ventana de 5.8 ms (< 1 ciclo de 55 Hz) | Un bajo/tono sostenido daba ~400 "kicks" falsos | Seguidor de picos con caida de 60 ms; ataque = subida >= 5 dB en 12 ms |
| Residuo del separador contado como golpe | Un bajo sostenido o un tono generaba golpes | Se descarta el golpe si el stem percusivo es < 1 % de la mezcla (-20 dB) |
| Interpoladores Lagrange (decodificar a 44.1 kHz y `makeClip` a la tasa del host) | Lectura unas muestras mas alla del final del buffer | Relleno de 64 ceros |
| `processBlock`: clip nuevo mas corto que la posicion de reproduccion | Numero de muestras negativo | Se detiene la reproduccion |
| `finishShot`: ganancia = pico seco / pico procesado sin tope | Si el procesado deja casi nada, amplifica ruido | Tope x3 (+9.5 dB) |
| Cache en disco: escritura directa, `sr` sin validar | Archivo a medias (dos instancias / cierre brusco) o `sr`=0 | Se escribe a un temporal y se renombra; `sr` entre 8 kHz y 192 kHz |

Pruebas de borde del motor (sin cuelgues ni NaN): silencio 30 s, ruido blanco, tono de 55 Hz, cancion de 1.2 s y de 9 s, clicks, onda cuadrada a plena escala.

## Gravity KICK (version solo kick)

- El plugin extrae unicamente KICK: sin pestañas, 20 muestras (`kKickCount`) de toda la cancion; `AudioAnalyzer::snapshot` solo llena la ranura 0.
- `HitPool::best(type, n, consolidate)`: la parada temprana de la IA mira 20 kicks limpios (>= 0.55) sin consolidar (rapido); la consolidacion por promedio coherente solo se aplica a los 20 elegidos.
- `kKeepShotsPerType = 32` (antes 16) para tener de donde elegir 20.
- Fundido: curva (1 - t)^1.6 (casi recta), dibujada igual en la onda.
- Interfaz: titulo GRAVITY / KICK (KICK verde con contorno negro), pie sin textos fijos (lineas diagonales en el tema negro); solo se muestra el motivo si la IA falla. `kCacheVersion = 10`.

### Boton IA (analisis profundo) y consumo de recursos

- Al soltar una cancion: analisis rapido (primer kick en < 1 s, IA en 2-4 bloques con tope de 9 s). Es el modo por defecto.
- Boton **IA** (arriba, junto a NEGRO/CLARO): `GravityProcessor::deepAnalyze()` lanza un segundo analisis con la IA sobre TODA la cancion (`analyzeAi(..., deep=true)`: sin tope de tiempo ni parada temprana). Corre con prioridad de hilo baja, no borra los kicks que ya estan en pantalla, se cancela con la pastilla de progreso y su resultado se guarda en cache (`keyAi + "d"`).
- Recursos: ONNX Runtime usa como maximo 4 hilos (`min(4, nucleos/2)`) y el analisis clasico como maximo 4.
- Variedad: `HitPool::best` elige primero el kick mas limpio de cada sonido distinto (distancia de firma espectral >= 0.06) y rellena por limpieza si faltan.

## Consolidacion y pegada del kick
Al combinar golpes iguales por mediana, los primeros 12 ms (el clic de ataque) se conservan SIEMPRE del golpe real elegido,
con un cruce de 4 ms hacia la mediana. Alinear por el cuerpo grave desalineaba el clic y lo borraba (kick sin pegada).

## Pulido automatico del kick (polishKick)
Solo en el resultado final: quita continua y subsonicos (<25 Hz), deja el subgrave (<120 Hz) en mono y aplica un pasa-bajos
de 7 kHz a la COLA (entra entre 14 y 24 ms; el clic inicial no se toca). Todo en fase cero.

## Apertura rapida del plugin
El constructor no toca disco ni DLLs: el estado de la IA se comprueba en un hilo y el modelo de 316 MB solo se carga
(warmModel) cuando llega una cancion que usa IA, en paralelo a la fase clasica.

## Orden de kicks: preferencia por cola completa
En pickBest, para kicks, la puntuacion es `clean * (0.85 + 0.15 * min(1, duracion/0.35 s))`: a igual limpieza, gana el kick
que suena completo (los cortados a ~170 ms por el siguiente golpe pierden el cuerpo grave de la cola).
