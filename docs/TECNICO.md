# Notas técnicas

Cómo está hecho el port y cómo se compila a mano. Para armar tu copia y jugar basta con el [README](../README.md).

## Fases

| Fase | Qué se hace | Estado |
|---|---|---|
| 0 | Preparar el repo y leer la decomp | Hecho |
| 1 | Compilar la decomp para PS2 y probarla en PCSX2 | Compila y arranca en PCSX2 hasta el menú |
| 2 | Compilar la lógica (`src/game`) para PSP con stubs de gráficos y audio | Hecho |
| 3 | Reescribir gráficos (GU), audio y lectura de archivos para PSP | Hecho; falta velocidad en algunas pistas |
| 4 | Armar todo desde tu propio disco | Hecho (`psp/tools/armar.py`) |

## Estructura

- `decomp/`: clon de la decomp, con su propio git. No forma parte de este repo.
- `psp/compat/ps2types.h`: reemplaza la cabecera base de la decomp al compilar para PSP.
- `psp/tools/build_game.py`: compila fuentes de la decomp con psp-gcc y clasifica los errores.
- `psp/tools/link_game.py`: genera stubs, símbolos de datos y tabla de funciones, y arma el `EBOOT.PBP`.
- `psp/src/`: capa de plataforma PSP (arranque, cargador del ELF, log).
- `psp/tools/armar.py` y `psp/windows/`: el armador para jugadores.

## Requisitos

- WSL con Ubuntu (en Windows nativo no hay gcc ni make).
- Toolchain ps2dev v2.0.0 (`mips64r5900el-ps2-elf-gcc`), del release oficial de github.com/ps2dev/ps2dev.
- Python 3.11 o superior con un venv (`capstone`, `pyelftools`).
- PCSX2 para probar en PC.
- Tu dump de Rumble Racing USA en `.bin`/`.cue`.

## Compilar la decomp (fase 1)

1. Clona la decomp en `decomp/` y cópiala al disco de WSL (`/root/rumble-decomp`). El `ld` de ps2dev se rompe
   si la ruta tiene espacios, y en el disco de WSL compila en 10 s en vez de 35 s.
2. Saca `SLUS_201.74` de tu disco y revisa su SHA-256:
   `e3c2c19b5fdeeac9fb1f5a9b893346e7892e564796fa2f74fc40ae17a8ade594`.
3. Copia `config.example.toml` a `config.toml` y pon tus rutas (ELF, gcc, `.bin`).
4. `functions_csv` no es opcional: `ps2tr/binary.py` lo exige. Se genera desde `symbols/function_map.csv`
   con columnas `Name,Start,End` (End = address + size).
5. Desde WSL, dentro de la copia:

```bash
~/venvs/rumble/bin/python tools/build_full_elf.py               # work/SLUS_201.74.full
~/venvs/rumble/bin/python tools/readable.py verify --all --full
~/venvs/rumble/bin/python tools/build_iso.py --no-build --output <carpeta>/RumbleRacing_recomp.iso
```

6. Abre el ISO en PCSX2.

### Resultado de la fase 1

- Compilan las 2.172 funciones, sin errores. El ELF enlaza y arranca la heap en `0x00340000`.
- `verify --all`: 2.169 de 2.172 objetos coinciden con el baseline. Los 3 que no
  (`game_mode_init`, `frontend_init_screens`, `fx_burst_update`) son arreglos de comportamiento que el autor
  hizo en sus 2 últimos commits sin regenerar el baseline.
- Con la revisión `314021a` de la decomp, el ELF completo es idéntico byte a byte al baseline.
- Se arman dos ISO: uno con HEAD y otro de respaldo con `314021a`.
- Prueba en PCSX2 2.8.2 (portable, BIOS USA de tu consola): el ISO de HEAD carga el ELF recompilado,
  corre a 60 FPS y llega al menú principal. Falta probar una carrera completa con mando.

## Compilar para PSP (fase 2)

Requiere PSPSDK (release oficial de github.com/pspdev/pspdev) en `/usr/local/pspdev` dentro de WSL.

```bash
export PATH=/usr/local/pspdev/bin:$PATH
python3 psp/tools/build_game.py --decomp /root/rumble-decomp --out /root/rpb \
    --dirs src/game,src/engine/core,src/engine/math,src/engine/resource,src/engine/graphics,src/engine/stream,src/engine/platform/cdrom,src/engine/platform/pad,src/engine/audio
python3 psp/tools/link_game.py --decomp /root/rumble-decomp --out /root/rpb   # /root/rpb/gen/EBOOT.PBP
```

Variables: `PSP_TRACE` controla la traza de funciones: por defecto guarda las últimas 16 en un anillo (casi sin
costo), `1` además anota en el log las dos primeras entradas a cada función y `0` la quita. `PSP_OPT` cambia la
optimización (`-O2`).

### Diagnóstico

- Un hilo vigía escribe en `log.txt` cada 10 s el cuadro, los stubs y el estado de carga. Si el cuadro deja de
  avanzar, vuelca las últimas funciones del anillo y el estado del hilo del juego.
- Cada `while` mira el reloj: si una espera pasa de 2 segundos sin que avance el cuadro, el log dice función y línea
  (`[espera] audio_submit_cmd_buffer:35 no termina`) y la espera se corta. Tras 3 cortes de audio, el juego sigue mudo.
- `g_watch` en `main.c` lista globales del juego que se anotan al cargar y en cada línea del vigía.
- `psp_fn_lookup` anota quién pide una dirección de código que no está en la tabla.
- El log se escribe con `sceIo` directo, sin `FILE` de newlib, para que el vigía escriba aunque el juego se trabe.

Para probar, copia en `ms0:/PSP/GAME/RUMBLEPSP/` el `EBOOT.PBP` y el `SLUS_201.74` de tu disco.
El port escribe `log.txt` en esa misma carpeta.

No se copia código de la decomp. `psp/compat/ps2types.h` reemplaza las ayudas con asm de PS2
(`lq`/`sq`, COP0, VU0) por C, y los arreglos mecánicos se aplican en memoria al compilar, también sobre una copia
de `include/`:

- variables atadas a registros de PS2;
- direcciones de PS2 escritas a mano. Datos: 8 dígitos siempre; 6-7 dígitos si no es un número redondo. Código:
  inicio de función, o código fuera de toda función conocida (un callback sin mapear); una dirección a mitad de
  función (retorno guardado) queda como número. Nunca en líneas de tamaños ni junto a operaciones de bits
  (`flags |= 0x00100000` es una máscara);
- cada `while` lleva el contador de esperas (ver Diagnóstico);
- `di`/`ei`/`sync` crudos y lecturas de COP0 (`heap_alloc` esperaba a que bajara un bit de Status: cuelgue);
- marcos de pila "opacos" (`__builtin_stack_address() + n`) pasan a un buffer estático por archivo;
- la scratchpad de PS2 (`0x70000000`, 16 KB) pasa a un buffer propio;
- las esperas de fin de DMA (`D_STAT`, `0x1000E010`) leen una variable que siempre dice "terminado";
- la traza, si se pide.

Los archivos que escriben registros de hardware de PS2 (DMA, GS, VIF, IPU) o que hablan con el IOP (`sceSif*`,
`sceSd*`, carga de módulos) no se compilan y quedan como stubs, salvo los de `engine/audio` (ver "Sonido").
`psp/src/overrides.c` reemplaza funciones puntuales de la decomp por versiones propias, entre ellas el lector de
CD: las llamadas `sceCd*` leen una imagen ISO 9660 (`disc.iso`, sectores de 2048 bytes) junto al EBOOT. Sobre eso
corren sin cambios `engine/platform/cdrom` y `engine/stream`.

### Cómo funciona el enlace

- El segmento único del ELF original (`0x00100000`–`0x0024B010`, 1,3 MB) se reserva como `ps2_image` y se llena
  al arrancar desde tu `SLUS_201.74`. Cada `D_XXXXXXXX` es un símbolo dentro de ese bloque.
- Al cargar se traducen los punteros de PS2 guardados en los datos (584 a datos y 42 a funciones). Las 750
  palabras que apuntan al medio de funciones son tablas de `switch` del compilador original y no se tocan.
- Toda función que no está compilada tiene un stub que anota sus primeras llamadas y devuelve 0 (750 stubs).
  Una tabla de las 2.171 funciones traduce direcciones de PS2 a funciones de PSP.
- Un `D_` que en realidad es código (un callback) pasa a ser alias de la función o un stub; nunca apunta al
  código MIPS de PS2 cargado.
- Código de PS2 que la decomp no tiene se reescribe en `psp/src` con la marca `/* ps2 0x001C0440 */` antes de la
  función: entra a la tabla con esa dirección y los `D_` que apuntan ahí pasan a ser alias suyos.
- Los `D_0000xxxx` son offsets de 16 bits con signo desde `$gp` (`D_000099B8` es `gp - 0x6648`).

### Estado de la fase 2

- Compilan `src/game` y `engine/core`, `math`, `resource`, `graphics`, `stream`, `platform/cdrom` y `audio` (ver
  "Sonido"). `video`, la memory card y el pad quedan como stubs.
- En PPSSPP, con `-O2` y sin traza: arranca, lee del disco el stream del frontend (`FE2.TRK`) y `GLBLDATA.PS2`,
  carga texturas, modelos y fuentes, y queda estable en el bucle del menú principal. La pantalla sigue en negro:
  todavía no hay render para PSP (fase 3).
- El "cuelgue sin traza" de antes eran crashes ocultos: punteros nulos de stubs, la espera de `heap_alloc` por COP0,
  direcciones cortas sin traducir, un callback mal ubicado y marcos de pila pisados. Todos corregidos.

### Fase 3: gráficos en PSP 

El juego arma cada cuadro como una cadena DMA hacia VIF1 de la PS2. `psp/src/gs_psp.c` reemplaza `gs_ot_kick`:
recorre la cadena en software, lee los códigos VIF y pasa los paquetes GIF (`DIRECT`) a un intérprete del GS que
dibuja con `sceGu`, escalando el cuadro de PS2 (512x224, o 512x448 en las pantallas de carga) a 480x272. `SCISSOR_1`
solo recorta.

`psp/src/vu1.c` es un intérprete de VU1 en C: memoria de datos de 16 KB (`0x1100C000`) y de microcódigo, los 66
opcodes que usa el juego (mitades superior e inferior en paralelo, latencias de Q y P, flags MAC y clip con 4
instrucciones de retraso, ranura de retardo y bit E), y la máquina de estados de VIF1 (`UNPACK` con máscaras y
modos, `MPG`, `MSCAL`/`MSCNT`, doble buffer con `BASE`/`OFFSET`). `XGKICK` pasa los paquetes GIF al mismo intérprete
del GS. El microcódigo (1.440 instrucciones, 19 programas) se sube desde `0x001D8730`.

- Hecho: pantalla PSP, ritmo por vblank, primitivas del GS (puntos, líneas, triángulos, tiras, abanicos, sprites),
  mezcla alfa común, VU1. El menú se dibuja a 60 FPS (unas 15.000 instrucciones de VU1 por cuadro). La carrera de
  demostración carga y corre (unos 110 programas de VU1 y 5.000 tiras por cuadro), a unos 7 FPS en PPSSPP.
- Texturas: `psp/src/gs_mem.c` emula los 4 MB de memoria del GS con el orden real de páginas, bloques y columnas
  (CT32/24/16/16S, T8, T4, T8H, T4HL/HH), las transferencias (`sceGsExecLoadImage`, paquetes IMAGE, local a local) y
  decodifica TEX0 con su CLUT a texturas RGBA de PSP guardadas en caché. Se respetan PRMODE/PRMODECONT y los dos
  contextos. En el menú ya salen las fuentes, los paneles y los íconos.
- La lista de sceGu (1 MB, también guarda los vértices) se vacía a mitad de cuadro si se llena: en la carrera
  pasaba de 1 MB y pisaba la caché de texturas.
- El 3D de la carrera ya se ve (cielo, pista y terreno con texturas). Hacía falta:
  - `vf0` de VU1 vale (0,0,0,1) fijo; estaba en cero y todo `DIV Q, vf0w, …` daba 0, así que los vértices caían
    en (0,0).
  - La cámara montada en el auto (`0x0015A5F0`, sin decompilar) está reescrita en `psp/src/overrides.c`. Sin ella la
    matriz de vista quedaba en cero.
  - Mezcla completa del GS, `(A-B)*C+D` con `FIX`, traducida a `sceGuBlendFunc`.
  - `TEST` y `ZBUF` (prueba de Z y de alfa) y `FRAME.FBMSK` con `sceGuPixelMask`. El juego borra solo el canal
    alfa con un sprite negro de pantalla completa; sin la máscara tapaba todo.
- Física: el chasis del auto, la colisión de la caja con el terreno, las paredes, la altura del suelo y
  `math_euler_to_matrix` ya compilan. La decomp pasa registros de VU0 de una función a otra con asm
  (`lqc2`/`sqc2`/`qmfc2`/`qmtc2`); la transformación `vu0_regs` de `build_game.py` los cambia por un banco global
  `psp_vu0_vf[32][4]`. Con eso se ve la pista completa (tribunas, línea de partida, luces).
- Velocidad (medida con el reloj de la PSP en PPSSPP; en la misma parte de la carrera, de unos 280 ms a unos 55 ms
  por cuadro):
  - `psp/tools/vu1_recomp.py` traduce el microcódigo de VU1 a C al enlazar (`vu1_rec.inc`, sale del ELF del usuario y
    no va al repo). Cada instrucción es un bloque de C con sus carriles fijos y los saltos son `goto`. Un análisis
    de flujo deja los flags MAC y el historial de flags solo donde una instrucción `FM*`/`FC*` puede leerlos.
    `vu1.c` lo usa mientras el microcódigo cargado sea igual al compilado; si no, sigue con el intérprete.
    `vu1_host -c` corre un volcado con los dos y compara memoria, registros y salida GIF (los 18 programas
    volcados dan igual).
  - Texturas con paleta: los índices se guardan como T8 de PSP (1 byte por píxel) y la paleta aparte. La PSP los
    dibuja con CLUT; antes cada textura se pasaba a RGBA y la caché de 3 MB se vaciaba en cada cuadro.
  - `UNPACK` de VIF con ruta rápida (sin máscara y escritura continua).
  - CPU a 333 MHz (`scePowerSetClockFrequency`).
  - El VU1 recompilado tiene los registros VF, VI, ACC y Q/P en variables locales (de unos 100 a unos 85 ns por
    instrucción en PPSSPP) y no satura cada carril.
  - Perfil por programa de VU1 (`vu1 prog <pc>`: llamadas, instrucciones y ms por cuadro). En carrera, `0x2c3`
    (tiras con perspectiva y recorte) es casi dos tercios de VU1: es el primero a pasar al GE.
  - Perfil en el log cada 120 cuadros: lógica, cadena DMA, VU1, GIF/GS, texturas, GPU y vblank.
- Arreglo: `fix_pointers` (`main.c`) traducía como punteros 7 instrucciones del microcódigo de VU1 que parecían
  direcciones; ahora salta esa zona (`0x1D8730`, 724 quadwords).
- Arreglo: los autos perdían las llantas y desaparecían. El juego mide cuánto tarda el cuadro y, si se pasa, descarta
  objetos chicos y baja el detalle; aquí siempre se pasaba. `build_game.py` topa esa medida y fija el
  detalle: los modelos lejanos pasan antes a su versión simple y se descarta lo que mide menos de 1,5 píxeles.
- Arreglo: haces de luz que cruzaban la pantalla (programa `0x1b6`, destellos). `WAITQ` y `DIV` no detenían la VU, así
  que la mitad superior usaba el 1/w del vértice anterior. Corregido en `vu1.c` y en `vu1_recomp.py`.
- Los programas de VU1 que más pesan (`0x2c3`, `0x285`, `0x080`, `0x108`, `0x167`, `0x1b6`) tienen versión propia en C y
  VFPU, `psp/src/vu1_native.inc`. Las mallas van al GE en modo 3D con índices: texturas con perspectiva correcta y menos
  trabajo por vértice. Los demás programas siguen recompilados.
- Los programas nativos leen los vértices directo del paquete de la cadena, sin copiarlos a la memoria de VU1 (UNPACK
  diferidos, `vu1.c`). El recompilador genera una función por programa. `vu1_host -u` prueba los UNPACK diferidos.
- Mipmaps (`MIPTBP1`), minimapa, humo, destellos y marcas en el suelo (paquetes que el juego arma en la scratchpad y
  manda por el canal 8 de DMA).
- Sombra de los autos: la silueta se dibuja en un buffer de 128x128 detrás del Z y se usa como textura.
- Imágenes de menús, miniaturas y pantallas de carga: `psp/src/ipu.c` decodifica el formato `ipum` (MPEG-2 intra), que en
  PS2 hacía el IPU. `psp/tools/ipu_host.c` lo prueba en la PC con un archivo suelto.
- Prototipos cruzados: algunos archivos de la decomp declaran de 64 bits un valor que la función real maneja en 32.
  `build_game.py` los corrige (`proto_ret64`, `proto_str64`); por eso salían íconos encima de los textos.
- Mallas estáticas (`psp/src/geo.inc`): la pista, el paisaje y los autos llegan cada cuadro como los mismos paquetes VIF.
  Cuando uno se vio igual 4 cuadros, se convierte en su mismo lugar al formato de la PSP y desde ahí lo transforma, ilumina y
  recorta el GE. De unos 40.000 vértices por cuadro, a la CPU le quedan unos 7.500 (los que cruzan el borde de la zona de
  dibujo, el reflejo del auto y los efectos). La línea `geo:` del log lleva la cuenta; `GEO_CHECK=1` al enlazar avisa si
  el juego escribe en una malla ya convertida.
- VU1 respeta las esperas por datos de la tubería (4 ciclos): sin ellas, la estela del auto usa la división anterior y sale
  como un rayo. Luces, humo, estelas y texturas móviles tienen su versión en C (`vu1_native.inc`). Un programa sin función
  propia sale en el log. `vu1_host -i` corre el intérprete.
- Los sprites anchos se parten en franjas de 32 píxeles, para que cada una quepa en la caché de textura del GE.
- La línea `partes:` del log reparte el tiempo de la cadena: tags, VIF, VU1, GIF, mallas, estado y recorte.
- Presentación (`psp/src/presenta.inc`): la CPU sigue con la lógica del cuadro siguiente mientras el GE pinta, y tres buffers
  se muestran por interrupción de vblank. Antes de liberar o reescribir memoria que el GE puede estar leyendo, se lo espera.
  `GE_ESPERA=1` vuelve al modo anterior, `GE_REVISA=1` avisa si algo cambia mientras el GE lo lee y `CUADRO_LENTO=20,45`
  simula cuadros disparejos.
- La lista del GE se escribe con caché y se baja a la memoria al avisarle al GE. Las mallas van en grupos con sus órdenes ya
  armadas dentro del bloque. `psp/tools/orden.txt` (lo escribe `orden.py`) y `calientes.txt` ordenan las funciones para la caché de instrucciones.
- Compilación guiada por carreras (PGO): `psp/tools/pgo.zip` guarda cuántas veces corrió cada rama en seis pistas y GCC deja
  junto lo que corre siempre. Se rehace con `PGO=gen` y `psp/tools/pgo.py`; `PGO=0` lo ignora. Después conviene rehacer `orden.txt`.
- La línea `cpu:` del log trae los contadores del procesador de la consola (los lee `rumble_crash.prx`): qué parte de los ciclos
  se va en esperar a la memoria, y cuántos fallos de caché de código y de datos hay por segundo.
- Números de la PS2: su FPU no conoce infinito ni NaN. `build_game.py` cambia cada `div.s` y `sqrt.s` del juego por una versión
  con esos topes, y `psp/src/finitos.c` anota en el log (`finitos:`) las divisiones entre cero. Si un cuerpo de la física
  termina con un número inválido, vuelve a su última posición buena. `NAN_PRUEBA=1` los estropea a propósito para probarlo.
- MODULATE del GS (textura x color / 0x80) lo hace el GE duplicando el resultado, así no se pierden los colores de más de 0x80.
- Estado del GS diferido: los registros solo se anotan y se aplican al dibujar (`state_sync`). Las texturas resueltas
  quedan en una tabla (`g_bind`, `gs_mem.c`). Con `GS_COUNT` en 1 (`gs_psp.c`) sale una línea `cuenta:` cada 60 cuadros.
- Prueba de alfa del GS con `AFAIL = FB_ONLY` (el píxel transparente pinta pero no escribe Z): dos pasadas del GE.
- Z de 16 bits con 16 veces más detalle (`Z_GAIN`): antes las capas pegadas, como sombra, reflejo y piso, se peleaban.
- Textos con forma de dirección: `fix_pointers` tomaba "%s!" por un puntero de PS2 y cerraba el juego al puntuar una
  acrobacia. Ahora los salta (`main.c`).
- Lógica (`psp/src/logica.c`, `math_vfpu.c`): las funciones más pesadas de la carrera están reescritas, las matrices van en la
  VFPU y las variables que eran registros pasan a locales. `PSP_PERFIL=a,b` cuenta pasadas por bloque entre esos cuadros y
  `psp/tools/perfil.py` saca la lista `calientes.txt`, que ordena el enlace.
- Textos (`psp/src/texto.c`): miden cada frase una vez y arman el paquete directo en su destino. El disco se lee en un
  hilo aparte.
- `AUTO_TRACE=1 link_game.py` anota qué se dibuja de cada auto cercano (`auto f…`) y los triángulos largos y flacos
  con el programa que los manda (`gigante f…`).
- Arreglo: `track_collide_obb_terrain` leía fuera de la grilla de colisión cuando el auto salía de ella (en PS2 da
  basura, en PSP se cae). `build_game.py` acota las celdas a la grilla.
- Se saltan los dibujos que usan un framebuffer como textura (`tbp < 0x1500`): aquí la memoria del GS no tiene el
  cuadro dibujado y salía basura encima.
- Diagnóstico gráfico. En la carrera se vuelca un cuadro completo del GS a `gsdump.bin`, junto al EBOOT;
  `psp/tools/gsdump.py` lo agrupa por estado (contexto, TEX0, ALPHA, TEST, ZBUF) con rangos de pantalla, z y
  color. También se vuelca la memoria de VU1 al entrar a cada programa (`vu1mem_XXX.bin`).
  `psp/tools/vu1_host.c` corre el mismo intérprete de VU1 en la PC sobre ese volcado y traza registros y XGKICK.
- El cielo se dibuja con las mismas matrices en todos sus grupos: con un desplazamiento por grupo, el redondeo del GE dejaba puntos
  entre ellos. En las pistas probadas el juego no usó la niebla del GS ni los modos `REGION` de `CLAMP`.
- Los destellos se dibujan directo del paquete del juego. Las texturas de 8 y 4 bits se reordenan de a palabras. Al empezar la
  carrera o saltar la cámara, la escena se convierte en unos tres cuadros.
- Las búsquedas de paredes de autos y cámara solo leen celdas del mapa, y una cámara con números inválidos vuelve a su última
  posición buena (`finitos.c`). `NAN_PRUEBA=1` al enlazar estropea autos y cámara a propósito para probarlo.
- El reloj de un poder tiene lugar para 12 gajos y a veces el juego pide 13: en la PSP pisaba la pila y se cerraba. Se topa en 12
  (`overrides.c`).
- `AUTOPILOTO=1` al enlazar (solo pruebas): la IA conduce y recorre pistas según `piloto.txt`; opciones en `psp/src/piloto.c`.
- Ritmo en el log: `ritmo` (FPS y cuadros de más de 33 ms cada 300 cuadros de carrera) y `lento` (desglose de los
  cuadros que se pasan). En PPSSPP la carrera va a 30 FPS.
- Falta:
  - Velocidad en una PSP-2000 real: una pista normal midió 28,7 FPS de media (mínimo 19,4) y la más pesada, con una versión
    anterior, 19,9. Falta medir la versión actual.
  - 30 FPS estables: el arranque de la carrera decodifica muchas texturas en un cuadro; ahora toma cerca de un tercio, falta medirlo en la consola.
  - Memory card del original (las partidas se guardan aparte, ver "Guardar partida").
  - Los tramos con mucho paisaje dibujan hasta 72.000 vértices y ahí los FPS bajan a la mitad.
  - Los efectos que leen el cuadro anterior como textura y la sombra de los objetos de la pista.

## Sonido

- El módulo de audio del disco (`MODULES/AUDIO.IRX`) se carga de la `disc.iso` del usuario y su código MIPS corre directo
  en la PSP, dentro de un IOP mínimo (`psp/src/snd_irx.c`). Bancos, prioridades, motores, música y voz los decide él.
- `snd_spu.c` hace de SPU2: voces ADPCM con envolvente, mezcladas a 22050 Hz y subidas a 44100. `snd_psp.c` tiene el hilo
  mezclador y las funciones SIF que usa el juego.
- El módulo trabaja a unos 60 cuadros por segundo aunque el juego vaya lento: el hilo mezclador le da cuadros propios e
  interpola autos y cámaras. Sin eso el tono de los motores saltaba con cada cuadro del juego.
- Las voces graves pasan por un filtro equivalente al del SPU2; con interpolación lineal los motores zumbaban en ralentí.
  Las muestras decodificadas se guardan en 832 KB de la memoria volátil.
- `SND_DUMP=1` al enlazar graba `sonido.raw` y `sonido.rec`, y `SND_LENTO=N` simula un juego lento. `snd_host` repite la
  grabación en PC.
- El módulo de audio original le quita voces a un sonido sin avisarle, y el dueño lee la dirección 0: en PS2 es RAM, en PSP
  una excepción. También empieza notas en una voz que ya perdió. `fix_module` (`snd_irx.c`) lo parcha en memoria. Si el módulo falla por otra causa se abandona esa
  llamada; con 4 fallos en un minuto, el juego sigue mudo. En `snd_host` lo provocan `SND_PRESION`, `SND_BAJAS`,
  `SND_ESTIRA`, `SND_ATRAPA` y `-DSND_ORIGINAL`. La mezcla usa la memoria interna 0x11C00-0x13FFF.
- Reverberación: el juego pone una por pista y zona (eco al aire libre, más fuerte en túneles y puentes). El eco va a 22050 Hz y
  los modos de sala a 5512 Hz, dentro del final de la RAM del SPU, sin memoria extra. La música va seca, como en PS2.
  `SND_REVERB=0` al enlazar la quita y `SND_REVERB=2` sube los modos de sala a 11025 Hz. El log anota el modo y su costo por bloque.
- `snd_host` con `SND_REG=1` lista los registros del SPU2 que escribe el módulo; `SND_PISTA` y `SND_ZONA` prueban otros ajustes.
  El juego no usa modulación de tono ni ruido.
- Usa los 4 MB de memoria volátil de la consola. Si falta el módulo, la memoria o el canal, el juego sigue mudo.
- El log anota cada 10 s el costo de la mezcla, las voces, los cortes y los cuadros propios (`sonido:`).
- `psp/tools/snd_host.c` corre el mismo módulo en PC y guarda un WAV; el uso está al inicio del archivo.

## Probar en una PSP real

Hace falta una PSP con 64 MB (2000 en adelante) y custom firmware. Copiar a `ms0:/PSP/GAME/RUMBLEPSP/`:

- `EBOOT.PBP`, el que genera `link_game.py`;
- `SLUS_201.74`, el ejecutable de tu disco;
- `disc.iso`, la imagen de tu disco con sectores de 2048 bytes;
- `rumble_crash.prx` (opcional), que también genera `link_game.py`. Si el juego falla, deja en `crash.log` la
  instrucción, los registros y las últimas funciones. Para traducir un `EPC`: base = `ps2_image` del log menos el de
  `psp-nm rumble.elf`, y luego `psp-addr2line -f -e rumble.elf <EPC - base>`.

Para que en el menú de la consola salga con ícono, fondo y música, `psp/tools/caratula.py` los arma con el arte de tu disco
(la música necesita un WAV de `snd_host` y [atracdenc](https://github.com/dcherednik/atracdenc)). Luego se enlaza con
`CARATULA=<carpeta>`:

```bash
python3 psp/tools/caratula.py disc.iso work/caratula --musica musica.wav --atracdenc atracdenc
CARATULA=$PWD/work/caratula python3 psp/tools/link_game.py ...
```

Las pantallas que dibujaban el control de PS2 muestran una PSP. Esas imágenes salen de tu disco y van junto al EBOOT:

```bash
python3 psp/tools/pantallas.py disc.iso pantallas.bin
python3 psp/tools/pantallas_es.py disc.iso pantallas_es.bin   # lo mismo en español
```

Sin `pantallas.bin` el juego funciona, pero las ayudas de carga muestran el control original.

### Videos

El logo, la intro, los créditos y el final son MPEG-2, demasiado pesado para la CPU de la PSP. Se convierten en la PC desde tu disco
y van junto al EBOOT:

```bash
python3 psp/tools/videos.py disc.iso videos   # necesita ffmpeg y Pillow; unos 91 MB
```

Con `--solo EAGAMES,INTRO` salen solo los del arranque (23 MB) y con `--calidad` se ajusta el tamaño. `psp/src/video.c` los
reproduce a 30 FPS con el decodificador JPEG de la consola y el sonido original. START o X los salta. Sin la carpeta `videos` el
juego arranca sin ellos. Probado solo en PPSSPP.

`log.txt` queda en la misma carpeta, y el de la vez anterior en `log_anterior.txt`. La primera línea dice la versión (`psp/VERSION`), y
`psp/tools/resumen.py log.txt` saca los FPS por pista. Se guarda cada 2 segundos, así que tras un cuelgue muestra lo que pasó hasta casi
el final. Al arrancar anota firmware, reloj y memoria. PPSSPP no imita todo: en la consola el port apaga las
excepciones de FPU y vacía la caché antes de crear la lista de `sceGu`.

PPSSPP también deja pasar instrucciones que apagan la consola (un `mfc0` en `timer_init` tumbaba el arranque).
`link_game.py` revisa el código final y rechaza el EBOOT si queda alguna. Para buscar accesos desalineados, compilar y
enlazar en otra carpeta con `PSP_OPT="-O2 -fsanitize=alignment"`: cada sitio sale en el log como `DESALINEADO`.

La primera vez que se abre en una consola, el port provoca un error a propósito para comprobar que `crash.log` funciona
(el juego sigue y el log dice `la caja negra funciona`). Deja `prueba_caja3.txt` y no se repite. El log anota los FPS cada
5 segundos (`fps:`). Variables de `link_game.py` para diagnóstico: `GU_CHECK=1` revisa los datos que lee el GE y
`GE_SERIE=1` hace trabajar a la CPU y al GE por turnos.

El port guarda en `capturas/` una imagen cada 10 s (`aNN.bmp`, las últimas 60) y las fotos que pidas con L + Select
(`fNNN.bmp`). El log anota el cuadro de cada una.

Si se congela la consola entera no queda ni `crash.log` ni el final de `log.txt`. Para eso está `caja.bin`: en carrera,
cada segundo guarda cuadro, etapa, programa de VU1, últimas funciones y batería. Se lee con `psp/tools/caja.py caja.bin`.
Si falla un hilo auxiliar (sonido, disco, vigía), queda en `crash.log` y el juego sigue sin él.

La decomp captura con un `asm` vacío valores que el original leía de un registro sin escribirlo. En el port eran basura
distinta en cada compilación (física, colisiones, HUD, partículas): `build_game.py` los pone en 0 (`live_in`).

Los controles están en el README.

### Idioma

El juego está en español y en inglés. Arranca en el idioma de la consola y se cambia en Game Options > Idioma. Las traducciones
están en `psp/src/textos_es.inc`; `psp/src/idioma.c` compone las letras con tilde que la fuente no trae y descarta una
traducción si sus formatos (`%s`, `%d`) no coinciden con los del original. `python3 psp/tools/idioma.py disc.iso SLUS_201.74`
revisa que no falte ninguna y que quepan.

### Guardar partida

Se carga sola al abrir el juego y se guarda sola en los menús cuando algo cambia: récords, desbloqueos, copas ganadas, nombres,
opciones y botones. Un campeonato a medias no se conserva, igual que en el original. "Load and Save" funciona a mano.

- `guardado.bin` es la partida y `guardado.bak` la versión anterior. Si la primera está dañada, se usa la copia.
- `opciones.txt` tiene las opciones propias del port (`clave=valor`). `todo=si` abre todos los autos, pistas y copas al entrar
  al menú; queda guardado en la partida, así que conviene copiar antes `guardado.bin`.
- Para empezar de cero, borrar `guardado.bin`, `guardado.bak` y `guardado.tmp`. El código está en `psp/src/guardar.c`.

## Reglas

- El repo es público y genérico: sin datos personales ni rutas de nadie.
- No se commitea ningún archivo del juego (ELF, ISO, BIN, CUE) ni salidas de compilación.
- `config.toml` va en `.gitignore`.
