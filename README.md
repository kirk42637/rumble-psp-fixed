# Rumble Racing para PSP

Port no oficial de **Rumble Racing** (PS2, 2001) para PSP. Corre directo en la consola, sin emulador, y se arma a partir de tu propio
disco.

**Este repositorio no trae el juego.** No incluye el ejecutable, música, imágenes de disco ni un `EBOOT.PBP` listo. El programa que
hay aquí lee tu disco y arma tu copia en tu computadora.

## Qué necesitas

- Una **PSP-2000 o posterior** con custom firmware. La PSP-1000 no tiene memoria suficiente. Probado en una PSP-2000 con ARK (6.61).
- Unos 600 MB libres en la Memory Stick.
- Tu disco de **Rumble Racing, versión USA (SLUS-20174)**, en `.iso`, `.bin` o `.cue`. Otras versiones no sirven.
- Windows de 64 bits (probado en Windows 11) o Linux.

## Cómo armarlo

### Windows

1. Descarga este repositorio (Code > Download ZIP) y descomprímelo.
2. Abre `Preparar Rumble.bat`.
3. Elige la imagen de tu disco y la carpeta donde quieres el resultado.
4. Copia la carpeta `RUMBLEPSP` a `PSP/GAME` de tu Memory Stick.

La primera vez baja unos 190 MB de herramientas a `C:\rumble-psp-trabajo` y necesita unos 1,5 GB libres. Son versiones fijas y se
comprueba que cada descarga sea la correcta. No instala nada en Windows, y al terminar puedes borrar esa carpeta.

### Linux o WSL

Con Python 3.11 o posterior, Pillow y [PSPDEV](https://github.com/pspdev/pspdev):

```bash
python3 psp/tools/armar.py "Rumble Racing.cue" salida --pspdev /usr/local/pspdev
```

Los videos del juego se incluyen solo si tienes `ffmpeg` instalado. Si algo falla, mira `registro.txt` en la carpeta de trabajo.

La carpeta `RUMBLEPSP` lleva partes de tu disco: **no la compartas**.

## ¿Es seguro?

Todo el código está aquí y lo puedes leer antes de abrirlo. No hay ningún `.exe` en el
repositorio; los que se usan (Python y el compilador) se bajan de sus páginas públicas.

- `Preparar Rumble.bat` solo abre `psp/windows/preparar.ps1`, que baja las herramientas y llama a `psp/tools/armar.py`.
- Las descargas salen de python.org, PyPI y GitHub. Cada una se compara con una huella SHA-256 fija y, si no coincide, no se usa.
- No pide permisos de administrador, no instala nada y no envía datos. Tu disco no sale de tu computadora.
- Windows puede mostrar un aviso azul (SmartScreen) porque el `.bat` viene de internet y no está firmado.
- Descárgalo solo desde este repositorio. Si alguien te pasa un `EBOOT.PBP` ya armado, no salió de aquí.

## Controles

| Botón | En carrera | En menús |
|---|---|---|
| Stick o cruceta izquierda/derecha | Girar | Moverse |
| X | Acelerar | Aceptar |
| Cuadrado | Freno y reversa | Según la pantalla |
| Círculo | Freno de mano | Según la pantalla |
| Triángulo | Poder 2 | Volver |
| L | Poder 1 | Grupo anterior |
| R | Acrobacia: mantener en el aire y dar una dirección | Grupo siguiente |
| Cruceta arriba | Un toque cambia la cámara; mantenida, bocina | Moverse |
| Cruceta abajo | Mirar atrás | Moverse |
| Select | Reponer el auto | |
| Start | Pausa | |
| L + R + Select | Muestra u oculta los FPS | Igual |
| L + Select | Guarda una foto en `capturas/` | Igual |

Es la configuración 1. En la 2, L es la acrobacia y R el poder 1; en la 3, Triángulo es la acrobacia y R el poder 2.

## Qué funciona

- Las 16 pistas, los poderes, las acrobacias, la música y los efectos. Todas las pistas se probaron en PPSSPP y cinco en la consola.
- Español e inglés: arranca en el idioma de la consola y se cambia en Game Options > Idioma.
- La partida se guarda sola en los menús (`guardado.bin`, con una copia en `guardado.bak`).
- Para abrir todos los autos, pistas y copas, crea `opciones.txt` junto al `EBOOT.PBP` con la línea `todo=si`. Queda guardado en la
  partida, así que copia antes `guardado.bin`.

## Qué falta

- **Velocidad:** la meta es 30 FPS. De las cinco pistas medidas en la consola, cuatro promedian entre 28 y 30, con bajones, y True
  Grits entre 23 y 24.
- Los primeros instantes de cada carrera van a tirones.
- "2 Players" no funciona: pide un segundo mando.
- Un campeonato a medias no se guarda, igual que en el original.

## Cómo ayudar

No hace falta saber programar: juega y manda tus registros. En **Issues > New issue** hay un formulario para fallas y otro para contar
qué tan rápido corre en tu PSP. Quien programe puede mandar un pull request. Todo está explicado en [CONTRIBUTING.md](CONTRIBUTING.md).

Adjunta solo registros (`log.txt`, `log_anterior.txt`, `crash.log`): los demás archivos de la carpeta llevan partes del juego.

## Cómo está hecho

Parte de la decompilación pública
[ChrisCoy/rumble-racing-ps2-decomp](https://github.com/ChrisCoy/rumble-racing-ps2-decomp), que se descarga aparte al armar. Aquí está
lo que la hace correr en PSP: gráficos, sonido, controles, guardado y las herramientas para compilar. Los detalles están en
[docs/TECNICO.md](docs/TECNICO.md).

## Licencia y aviso

El código de este repositorio está bajo la licencia [MIT](LICENSE). Esa licencia no cubre el juego ni la decompilación, que no se
incluyen y son de sus dueños.

Rumble Racing y sus marcas son de Electronic Arts. Este proyecto no tiene relación con Electronic Arts ni con Sony y nadie de ellas lo
aprobó. Es gratuito, no se vende y no acepta donaciones.

No se comparten aquí copias armadas, imágenes de disco ni enlaces a ellas, tampoco en los Issues: se borran. Si tienes derechos sobre
algo de este repositorio y quieres que se retire, abre un Issue y se atenderá.
