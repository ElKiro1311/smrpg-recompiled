# SMRPG Recomp

[English](README.md) · **Español**

Port no oficial de **Super Mario RPG** (Nintendo Switch, 2023, versiones 1.0.0 y 1.0.1) a **Windows** y **Linux** (beta) por recompilación
estática: el programa del juego se traduce a C, se compila para el procesador de tu PC y corre sobre el runtime de
[LASRecomp](https://github.com/peiikai/LASRecomp) (servicios del sistema, kernel y NVN → Vulkan).

El port de **Android** tiene su propio repositorio y sus releases:
[**smrpg-recompiled-android**](https://github.com/ElKiro1311/smrpg-recompiled-android).

> **Aviso legal.** Proyecto de aficionados, sin ánimo de lucro, **sin relación con Nintendo ni con Square Enix** y sin
> su respaldo. *Super Mario RPG* y *Mario* son marcas de Nintendo; el juego es © Nintendo / SQUARE ENIX. Ni este
> repositorio ni sus releases contienen archivos, código, gráficos, música o textos del juego. Para jugar hacen falta
> los archivos de **tu propia copia** del juego, ya extraídos (las carpetas `exefs` y `romfs` de la versión 1.0.0 o 1.0.1); no
> se dan instrucciones para obtenerlos. No compartas tu instalación ni las texturas que vuelque el juego: son del juego.

## Estado

Se juega de principio a fin en lo probado: vídeos, título, menús, partida, combates, guardar y cargar, y zonas de todo
el mapa. Pantalla ancha (21:9 y más), resolución interna hasta 8K, HDR, hasta 240 FPS, AMD FSR 4 / 3.1 / 2.3 con
generación de fotogramas, 3D estereoscópico (lado a lado, también a ancho completo, arriba y abajo, pantallas LeiaSR), texturas HD y menús en
inglés y en español.

La versión actual es una beta. Lo que cambia en cada una: [`CHANGELOG.txt`](CHANGELOG.txt) (en inglés).

## Jugar

Descarga `SMRPG-Recomp-Installer-<versión>.exe` de la
[última release](https://github.com/ElKiro1311/smrpg-recompiled/releases/latest). En su ventana eliges la carpeta de tu
copia del juego ya extraída (la que trae `exefs` y `romfs`; la carpeta de justo encima también sirve) y dónde instalar. El instalador comprueba que es una copia
completa de la versión 1.0.0 o 1.0.1, la pone en la instalación (con enlaces duros si está en la misma unidad, sin ocupar el doble) y
construye allí el código del juego: unos 15 minutos en un PC rápido, más en uno antiguo (los archivos grandes van primero,
así que la barra acelera después). Pide Windows 10 u 11 de 64 bits y una tarjeta gráfica con
Vulkan 1.3. Las Radeon R9 200/300 y anteriores no sirven en Windows: su último controlador se queda en Vulkan 1.2. Con Windows en español, el instalador sale en español.

Guía, controles y ajustes recomendados: [`GUIDE.es.md`](GUIDE.es.md). El menú sale en español si el idioma del juego
(Menú > Vídeo) es el español.

O instálalo con [RecompLauncher](https://recomplauncher.com): descarga el zip portátil de la release (el programa tal
cual, sin instalador), te pide la misma carpeta extraída, hace la misma preparación sin ventana
(`smrpg-recomp.exe --prepare`) y guarda copias de tus partidas. Nunca pide llaves ni copias empaquetadas (`.xci`/`.nsp`).
Si bajaste el juego a mano desde GitHub y lo añades a RecompLauncher, elige la carpeta de arriba (no `game/`); si no te ofrece la actualización, instala la última desde el lanzador.

En **Linux** (beta; glibc 2.35 o posterior, Vulkan 1.3, x86-64 con AVX2): descarga `SMRPG-Recomp-<versión>-Linux-x64.AppImage`
(o el `.tar.xz` de la misma carpeta y su `AppRun`) y ábrelo con doble clic. La primera vez, una ventana te pide tu copia
del juego ya extraída (la carpeta con `exefs` y `romfs`), la comprueba y compila el código del juego en tu PC (desde
unos 15 minutos en un PC rápido hasta 80-90 minutos en una Steam Deck; los archivos grandes van primero, así que la
barra avanza despacio al principio y acelera después), y el juego empieza. Si el doble clic no lo abre, permite ejecutar
el archivo como programa en sus Propiedades. Steam Deck, actualizar y quitarlo: [`LEEME-linux.txt`](tools/linux/LEEME-linux.txt).
RecompLauncher lo prepara por ti. Tus archivos van a `~/.local/share/smrpg-recomp` (`$RECOMPLAUNCHER_DATA` con
RecompLauncher). AMD FSR, la generación de fotogramas de AMD y NVIDIA DLSS son solo para Windows.

Los mods de los archivos del juego (RomFS) funcionan tal como vienen para emuladores: cada uno en su propia carpeta dentro
de `mods/`, junto a `smrpg-recomp.exe` (o al `.AppImage` en Linux). Mira [Mods](GUIDE.es.md#mods) en la guía.

<a href="https://recomplauncher.com/game/smrpg-recompiled"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

La generación de fotogramas de Lossless Scaling (Menú > Vídeo) usa el `Lossless.dll` de **tu** copia de Lossless
Scaling (Steam, de pago): ni el repositorio ni el instalador lo llevan ni lo descargan.

## Compilar

En Windows, con MSYS2 UCRT64: [`GUIDE.es.md`](GUIDE.es.md) y [`docs/BUILD-windows.md`](docs/BUILD-windows.md). El juego
extraído va en `extracted/` (o un enlace a esa carpeta); `make gen` traduce su código a C y `make -j8` crea
`build/smrpg-recomp.exe` y `build/lasgame.dll`. Las rutas de las herramientas de fuera del repositorio van en un
`local.env` propio, que git no sube: ver [`local.env.example`](local.env.example). El estado técnico y cómo se prueba,
en inglés: [`STATUS.md`](STATUS.md).

En Linux: `tools/linux/appimage.sh x86_64` compila el AppImage y el tarball en contenedores de Ubuntu 22.04 (Docker o
Podman; `tools/linux/`). Lo de macOS, `make app`/`dmg`, el `docs/linux.md` propio de LASRecomp, el aleatorizador de
Link's Awakening
(`tools/rando`, `third_party/LAS-Randomizer`) y `tools/shot.sh`, `frames.sh` y `run.sh` son de LASRecomp y no se usan.
El port parte de LASRecomp 579fdad: lo que añade se ve comparando con ese commit.

## Fallos y sugerencias

En las [issues de este repositorio](https://github.com/ElKiro1311/smrpg-recompiled/issues), con `lasrecomp.log` de la
carpeta del juego. No en las de LASRecomp: este port no es cosa suya.

## Créditos y licencias

- [LASRecomp](https://github.com/peiikai/LASRecomp), de Peiikai y colaboradores (MIT): el recompilador, el runtime y el
  renderizador. Su README original está en [`docs/README-LASRecomp.md`](docs/README-LASRecomp.md).
- [nxnative](https://github.com/seedds/nxnative): referencia de cómo se comporta este juego.
- NVIDIA Streamline SDK (MIT) para NVIDIA DLSS, DLSS Frame Generation y Reflex en las GeForce RTX: el soporte va
  incluido, pero las releases no llevan las DLL de NVIDIA, que tienen sus propias licencias: funciona en un instalador
  construido con el SDK de NVIDIA por quien acepte esas licencias
  ([`third_party/nvidia-streamline`](third_party/nvidia-streamline)).
- AMD FidelityFX SDK (FSR y generación de fotogramas; sus DLL van aparte: [`third_party/amd-fsr`](third_party/amd-fsr)),
  Vulkan Memory Allocator, Dear ImGui, SMAA, [lsfg-vk-android](https://github.com/GameNative/lsfg-vk-android) (la
  generación de Lossless Scaling) y lo que reparte el instalador (SDL3, FFmpeg LGPL, Opus, shaderc, LLVM/clang/lld,
  Python, Capstone, Unicorn…): cada uno con su licencia, en `third_party/` y en la carpeta `licenses\` de la instalación.
  El instalador es un programa GPL 2, porque Unicorn funciona dentro de él: el código fuente de todas sus partes va dentro
  o adjunto a cada release (`licenses\SOURCES.txt` dice dónde).
- El código de LASRecomp y el de este port van con la licencia MIT de [`LICENSE`](LICENSE). Esa licencia no cubre
  Super Mario RPG ni nada de Nintendo, ni lo de `third_party/`, que conserva su propia licencia.
