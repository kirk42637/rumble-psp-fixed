# Cómo ayudar

*English is welcome in issues and pull requests.*

## Mandar registros (no hace falta programar)

El juego anota solo lo que pasa. Los archivos quedan en `PSP/GAME/RUMBLEPSP` de tu Memory Stick:

| Archivo | Qué tiene |
|---|---|
| `log.txt` | La última vez que abriste el juego: versión, FPS por pista y avisos |
| `log_anterior.txt` | La vez anterior. Si el juego se cerró y lo volviste a abrir, es el que sirve |
| `crash.log` | Dónde falló, si se cerró |
| `registro.txt` | Del armador, en `C:\rumble-psp-trabajo`, si no se pudo armar |

1. Conecta la PSP por USB y copia esos archivos a tu computadora.
2. En GitHub entra a **Issues > New issue** y elige **Falla** o **Velocidad**.
3. Arrastra los archivos al formulario.

Los registros no llevan tu nombre ni datos de tu cuenta: solo la versión de firmware, la batería y lo que hizo el juego. Son texto, así
que puedes leerlos antes de subirlos; lo que adjuntes queda público.

**Nunca subas** el `EBOOT.PBP`, `SLUS_201.74`, `disc.iso`, `pantallas*.bin`, los videos ni la carpeta entera. Llevan partes del juego y
el Issue se borraría.

## Mandar código

1. Haz un fork y una rama por cada cambio.
2. Para compilar, usa el armador o los pasos de [docs/TECNICO.md](docs/TECNICO.md). Ahí también está cómo depurar.
3. Prueba al menos una carrera completa. Si es un cambio de velocidad, mide en una PSP real: PPSSPP no imita sus tiempos.
   `python3 psp/tools/resumen.py log.txt` saca los FPS por pista.
4. Corre `python3 psp/tools/revisar.py`, que busca archivos que no deben ir en el repo. GitHub también la corre.
5. Abre el pull request y cuenta qué probaste.

Reglas:

- Nada del juego: ni ejecutables, ni imágenes, ni sonido, ni textos originales.
- No copies código de la decompilación. Los arreglos a sus fuentes van como reemplazos en `psp/tools/build_game.py`, o reescritos con tus
  palabras en `psp/src/`.
- Si traes código de otro proyecto, su licencia tiene que ser compatible con MIT y hay que dar el crédito.
- Cambios pequeños y de un solo tema se revisan más rápido.

## Por dónde empezar

- Velocidad general, sobre todo con ocho autos en pantalla.
- Los tirones al empezar cada carrera.
- Traducciones a otros idiomas: el español está en `psp/src/textos_es.inc`.
