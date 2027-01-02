# SMRPG Recomp: guía rápida

[English](GUIDE.md) · **Español**

Port no oficial, por recompilación estática, de Super Mario RPG (Switch, 1.0.0 y 1.0.1) a PC con Vulkan. Necesita los archivos
de tu propia copia del juego, ya extraídos (las carpetas `exefs` y `romfs`), que no van en este repositorio. Proyecto
de aficionados, sin relación con Nintendo ni con Square Enix; Super Mario RPG es marca de Nintendo.

## Instalar (para jugar sin el entorno de desarrollo)

`SMRPG-Recomp-Installer-<versión>.exe` (de la release de GitHub, o `make installer` → `build/dist/`): una ventana donde
se elige **la carpeta de tu copia del juego, ya extraída** (la que trae `exefs` y `romfs`, versión 1.0.0 o 1.0.1; también
vale una instalación anterior; la carpeta de justo encima también sirve) y la **carpeta de instalación**. Al pulsar Instalar:

1. comprueba tu copia antes de tocar nada (Super Mario RPG 1.0.0 o 1.0.1: el build ID de `exefs/main`, el título y los
   1.934 archivos de la RomFS de esa versión por su ruta y su tamaño) y la pone en `extracted/` de la instalación: con enlaces duros si está
   en la misma unidad (ni tiempo ni sitio de más) y, si no, copiada;
2. copia el programa (el ejecutable, sus DLL y `builder\`: **nada del juego**);
3. construye el código del juego **en tu PC y dentro del propio instalador**, sin abrir otros procesos:
   `builder\builder.dll` lleva el generador (en un Python incluido), clang y lld, y traduce el programa del juego a C
   y lo compila en `extracted/lasgame.dll` para el procesador de ese PC (con AVX2 si lo tiene; si no, también funciona);
   unos 13 minutos con 16 hilos antes de la 0.71.4-beta, cuyo código del juego tarda en compilarse como un quinto más
   (actualizar encima, segundos si el código del juego no cambia). No hace falta nada más que Windows 10 u 11 de 64 bits
   en un procesador Intel o AMD: en un PC con procesador ARM (un Snapdragon, por ejemplo) el instalador dice que el juego
   todavía no se puede preparar allí y no hace nada más (prepáralo en un PC Intel o AMD y copia la carpeta entera);
4. crea los accesos directos (escritorio y menú Inicio) a `smrpg-recomp.exe --play`.

Pide unos 11 GB libres (4 si la copia está en la misma unidad) y una ruta de como mucho 110 caracteres (el juego no
usa rutas largas de Windows). Si se corta, se reanuda; instalar encima de una instalación anterior (con el juego cerrado;
como copia del juego vale la propia instalación) la actualiza sin tocar las partidas (`save/`) ni los ajustes
(`larecomp.ini`). Para pasar una instalación a la otra versión del juego (la 1.0.1 donde tenías la 1.0.0, o al revés),
instala encima eligiendo tu copia de esa versión: la copia de la instalación se sustituye (las dos versiones nunca se
mezclan) y el código del juego se vuelve a compilar para ella; tus partidas se quedan (una partida de la 1.0.0 se carga
en la 1.0.1). Registros: `install.log` y `build.log` en la carpeta.

El instalador sale en español con Windows en español, y en inglés si no (`--lang en|es` fuerza uno).

Para construir el instalador (desde MSYS2 UCRT64, después de `tools/setup_windows.ps1`):
- los paquetes `mingw-w64-ucrt-x86_64-clang`, `-lld` y `-llvm` de MSYS2 (probado con LLVM 23) y `make deps-windows`
  (el FFmpeg LGPL);
- las tres DLL de AMD FSR (`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll` y
  `amd_fidelityfx_framegeneration_vk.dll`) en `build/`, de `Kits/FidelityFX/signedbin/` del FidelityFX SDK de AMD
  (`third_party/amd-fsr/README.txt`);
- si se quiere, el NVIDIA Streamline SDK 2.14 descomprimido en `../sdk-nvidia/sl`: `make installer WITH_STREAMLINE=1`
  (con `STREAMLINE=<su carpeta>` si el SDK está en otro sitio) mete sus DLL firmadas de `bin/x64` en el instalador, con
  `-with-NVIDIA-DLLs` en el nombre, para quien acepte las licencias de NVIDIA
  (`third_party/nvidia-streamline/README.txt`); por defecto se quedan fuera, como en las releases públicas;
- `build/lsfg/windows/lsfg.dll`: el código de [lsfg-vk-android](https://github.com/GameNative/lsfg-vk-android) (rama
  release, commit 437208a, con sus submódulos) en `../deps/src/lsfg-vk-android` y `sh tools/lsfg/build.sh windows`;
- y `make installer`, que crea `build/gen-venv` con `py -3.12` (el Python 3.12 de python.org, para las herramientas
  de la propia compilación) y descarga y comprueba los paquetes de MSYS2 del Python que va en el instalador (3.14, con
  Capstone, Unicorn y lz4: `tools/installer/python_packages.txt`).

Lo que descarga RecompLauncher es, en cambio, un zip portátil (`SMRPG-Recomp-<versión>-Windows-x64.zip`):
`recomplauncher.json` y el programa tal como lo deja el instalador, en `game\`, con `builder\prepare.exe` (el instalador
sin el programa dentro). Su paso de preparación es el propio programa: `game\smrpg-recomp.exe --prepare --game=<tu copia
extraída>` hace los pasos 1 y 3 en su propia carpeta, sin ventana, y escribe su avance en líneas
`progress <0..1> <texto>` (sin `--game`, con la copia que ya está en `extracted\`; si esta versión ya lo construyó para
el procesador de ese PC, solo lo dice). Abierto a mano, `builder\prepare.exe` muestra la ventana del instalador para esa
carpeta.

Probar el constructor suelto: `tools/installer/test_builder.c`. Pruebas sin ventana:
`installer.exe --game J --dest D [--no-shortcuts] --auto --hidden` (código 0 = bien), `--copy-only`,
`--screenshot ventana.bmp`; `SMRPG_INSTALLER_SHORTCUTS=<carpeta>` deja ahí los accesos directos.

## Jugar

- Instalado: el acceso directo «SMRPG Recomp». Desde el repositorio: `play.cmd` (con los controles explicados dentro del
  archivo, en inglés).
- Menú: **Esc** o **F1** (también Home o Back + Start en el mando). Pestañas: Controles, Vídeo, Audio, Trucos, Salir. Sale en
  español si el idioma del juego es el español (de España o de Latinoamérica: Vídeo > Idioma del juego), y en
  inglés si no.
- Con el menú abierto el juego espera, como la consola al pulsar HOME: imagen, música, efectos y el tiempo de partida. Al
  cerrarlo sigue donde estaba, y la tecla o el botón con que lo cierras no le llega al juego. Lo que cambias se sigue
  viendo detrás (en algunos ajustes el juego dibuja unos fotogramas más). No espera mientras escribes un nombre ni
  mientras carga algo. Si prefieres que el juego siga por detrás del menú, como antes, desactiva Vídeo > **Pausar el
  juego con el panel abierto**. Desactívala para ver lo que gasta cada ajuste con el juego en marcha.
- Menú > **Vídeo**, recuadro de la derecha: arriba, lo que gasta el juego (CPU, GPU, RAM, SSD, VRAM; mientras espera,
  las cifras del último segundo jugado, salvo la RAM y la VRAM, que se siguen leyendo); encima de los botones, el
  impacto del ajuste elegido en cada uno (verde, amarillo, rojo, con cifras); abajo, Guardar, Deshacer, Restablecer y
  Reiniciar (con mando: Abajo desde la última fila).
- Teclas y botones: Menú > **Controles** dice qué hace cada uno (con el teclado: W A S D moverse, K hablar / aceptar,
  J saltar / cancelar, L objetos, I especiales, Intro menú del juego); «Configurar controles» los cambia.
  «Saltar con el botón de hablar» hace que ese botón también salte cuando no hay nadie con quien hablar ni nada que usar,
  pero no en un minijuego, donde el botón de hablar es del minijuego. «Aceptar en los menús del juego», en «Como en el
  mando», hace que en los menús del juego, en el mapa del mundo y en los cuadros de texto que esperan pulsación el
  botón de abajo sea la A del juego (aceptar) y el de la derecha su B (volver), sin cambiar nada en el campo ni en el
  combate (ni con un mando de Nintendo, que acepta con el de la derecha). La B no cierra todas las preguntas con
  respuestas a elegir (la de la posada, por ejemplo): ahí hay que elegir una.

## Si algo se ve mal

Es posible que el desarrollador te pida añadir una línea como `LARECOMP_ALGO=1` a un archivo llamado `diagnostics.txt`
en la carpeta donde está `lasrecomp.log`, normalmente la de `smrpg-recomp.exe` (crea el archivo con el Bloc de notas
si no está). Guárdalo y vuelve a abrir el juego. `lasrecomp.log` es el registro que debes adjuntar a tu informe.

## Trucos

Menú > **Trucos**. Todas las opciones vienen desactivadas, se aplican al instante (la dificultad, desde el siguiente
combate) y se guardan con los demás ajustes. Al desactivar una, el juego vuelve a su comportamiento normal. Algunas
necesitan el código del juego compilado para esta versión (el primer arranque tras una actualización lo vuelve a
compilar).

- **Dificultad: PV de los enemigos / Ataque de los enemigos / Ataque mágico enemigo**: de 50% a 300% de 25 en 25 (100% es
  como en el juego), desde el siguiente combate. El ataque mágico cuenta también para las curas de los enemigos. Algunos
  jefes con fases guionizadas nunca bajan de sus propios PV, y uno de ellos se queda en 3999.
- **EXP de combate / Monedas de combate / Monedas rana de combate**: x2, x3 o x4 de lo que da un combate ganado (con
  tope de 99.999 de EXP y de monedas, y de 9.999 monedas rana; un combate que no da monedas rana sigue sin darlas).
- **Indicador de tiempo siempre visible**, **Comandos de acción siempre perfectos** (mientras está activa, no se cuentan
  en las estadísticas de comandos de acción de la partida), **Los golpes perfectos solo dan al objetivo**.
- **Un enemigo de élite en cada combate** y **Siempre Suerte**: solo en los combates normales.
- **Panel de lectura de pensamientos**: en combate, los PV y las debilidades de los enemigos cuyos pensamientos ya has
  leído.
- **Velocidad al caminar x1,5**: solo al caminar con normalidad, en los pueblos y las mazmorras.
- **Sin combates al tocar enemigos**: solo con enemigos normales; los combates de la historia y de jefes, y los que no se
  pueden evitar, siguen empezando.
- **Anillo de señales siempre activo**: en los mapas con cofres ocultos, desde la próxima vez que se carga un mapa.
## Ajustes recomendados (Vídeo)

Para un monitor ultrawide de alta frecuencia con HDR y una tarjeta potente (probado: 3440x1440, RX 9070 XT):

| Ajuste | Valor | Para qué |
| --- | --- | --- |
| Modo de pantalla | Ventana sin bordes | Ocupa el monitor a su resolución sin ser pantalla completa (Alt+Tab al momento) |
| Pantalla ancha | Sí, llenar la pantalla | En 21:9, más escena a los lados (nada se estira); sigue a la ventana también en marcha |
| Vídeos en pantalla ancha | Llenar la pantalla | Las películas cubren el 21:9 sin estirarse (recortan un poco arriba y abajo); el fondo del título queda en 16:9 con los lados difuminados |
| Límite de FPS | 240 (o el más alto que alcance tu monitor: 150 con uno de 144 Hz, 180 con uno de 165 Hz); con generación, la mitad (120) | Fuera de los combates el juego cuenta por tiempo; los combates, los minijuegos y el mapa del mundo van a 60, como en la consola (partes de ellos cuentan imágenes), y la generación de fotogramas sigue funcionando en ellos |
| Combates a más de 60 FPS | Desactivado | Experimental: los combates también a más de 60, al «Límite de FPS en combate», dibujados con suavidad entre los 60 pasos de lógica por segundo de la consola (los menús, los eventos, los flujos entre acciones y lo que sigue a otro objeto también van por paso). Si algo del combate se ve demasiado rápido o lento, desactívalo |
| Límite de FPS en combate | 120 (180 con un monitor de 165 Hz, 240 con uno de 240 Hz) | Solo con «Combates a más de 60 FPS»: un múltiplo de 60, para que cada paso de lógica dure las mismas imágenes |
| Negro puro | Sí | Quita el velo verdoso que el etalonaje del juego deja en el negro (cargas, lados de los vídeos, sombras) |
| Resolución interna | Igual que la pantalla | Medido a 3440x1440: 3,9 ms por imagen; 4K, 7,6; 8K, 13,7 (y sin FSR) |
| Antialiasing | AMD FSR | FSR 4 en las Radeon RX 9000 (FSR 3.1 en las demás). Trabaja a la resolución interna: en una RX 9070 XT, FSR 4 cuesta 1,4 ms por imagen a 3440x1440 y 3,1 ms a 2160p en 21:9 (de 240 a ~175 FPS); SMAA, casi nada |
| Calidad de FSR | Nativo (antialiasing) | Los demás modos dibujan con menos píxeles y amplían: para tarjetas modestas |
| Generación de fotogramas | Opcional | Una imagen generada entre cada dos: con el límite en 120, se ven 240. Algo más de retardo |
| Supersampling | No (o x2/x4 si sobra tarjeta) | Se combina con FSR |
| Nitidez | 2-4 | Afinado final (AMD RCAS) |
| Filtrado anisótropo | 16x | |
| Resolución de las sombras | 8192 | Con el 2048 del juego las sombras salen borrosas (sobre todo en combate); 8192 las deja nítidas por 0,11 ms por imagen en una RX 9070 XT (4096, el valor por defecto: 0,03 ms) |
| HDR | Sí, si el monitor lo tiene | |

AMD FSR necesita junto a `build/smrpg-recomp.exe` las DLL del SDK de AMD FSR 2.4
(`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`; para la generación de fotogramas, también
`amd_fidelityfx_framegeneration_vk.dll`): ver `third_party/amd-fsr/README.txt`.

**Generación de fotogramas** (Vídeo > Imagen, con Antialiasing «AMD FSR»): entre cada dos imágenes del juego AMD
presenta una generada con los vectores de movimiento del juego (FG 4, por red neuronal, en las Radeon RX 9000; FG 3.1 en
las demás). Más fluido a cambio de algo de retardo. Lo mejor: límite de FPS en la mitad de la frecuencia del monitor
(120 en uno de 240 Hz) y al menos 60 imágenes del juego. Se pausa con el menú abierto; el contador de FPS dice lo que
se ve («120 fps (240 con generación)»).

**Generación de Lossless Scaling** (Vídeo > «Generación Lossless Scaling»): usa el `Lossless.dll` de **tu** copia de
Lossless Scaling de Steam (de pago; se busca en el registro y en tus bibliotecas de Steam). Ni el repositorio ni el
instalador lo llevan ni lo descargan; sin él, la opción queda apagada.

## 3D estereoscópico

Vídeo > Pantalla > **3D** dibuja el juego dos veces, desde dos cámaras un poco separadas, una para cada ojo:

- **Lado a lado** y **Arriba y abajo**: las dos imágenes en un mismo fotograma, cada una comprimida a la mitad, para un
  televisor o proyector 3D puesto en ese modo, que las vuelve a estirar.
- **Lado a lado (ancho completo)**: para gafas y visores que muestran cada mitad de la pantalla tal cual, sin estirarla
  (en su modo 3D, una pantalla el doble de ancha: 3840×1200, por ejemplo). Cada mitad es una pantalla entera: el juego
  toma de ella la forma y la resolución, y el menú, el contador de FPS y el teclado en pantalla salen enteros en las
  dos. El ratón funciona en cualquiera de las dos mitades. En una pantalla normal se ven dos imágenes estrechas.
- **Pantalla LeiaSR**: para pantallas 3D sin gafas con el software LeiaSR (Acer SpatialLabs, Samsung Odyssey 3D).
  Necesita ese software instalado (LeiaSR, Acer SpatialLabs o Samsung Odyssey 3D Hub: se usan sus propios archivos, este
  programa no trae ninguno), el juego a pantalla completa en esa pantalla y a su resolución, y el HDR apagado. Si no era
  ya el modo elegido al arrancar el programa, reinicia el juego después de elegirlo. Sin ese software o sin una pantalla
  así, la imagen sale lado a lado y la descripción de la opción dice por qué. Quien lo aportó lo probó en una Samsung
  Odyssey 3D; nosotros no lo hemos probado en una pantalla así. Si la escena se ve al revés, activa «Intercambiar ojos».

**Profundidad 3D** es cuánta profundidad tiene la imagen. **Convergencia automática** (activada por defecto) deja lo más
cercano de la escena en la pantalla y el resto detrás, también cuando la cámara se mueve o una escena cambia de plano, y
separa las cámaras para ajustarse a las escenas pequeñas; desactivada, las cámaras quedan fijas y **Convergencia** da la
distancia que queda en la pantalla. **Intercambiar ojos** es para una pantalla que muestra la escena al revés. La
interfaz del juego y este menú quedan a la profundidad de la pantalla; los vídeos del juego son imágenes planas.

En 3D todo se dibuja dos veces: más o menos el doble de tiempo de GPU y el doble de trabajo del hilo que dibuja (medido
en una RTX 5090: de 2,1 a 2,2 veces y 1,9 veces), y los destinos de dibujo ocupan el doble de memoria de vídeo. AMD FSR
y NVIDIA DLSS (se usa SMAA en su lugar) y la generación de fotogramas no funcionan junto con él.

## Texturas HD

Por ahora, solo desde el repositorio (el instalador no lleva `hd-textures.cmd`). Las texturas volcadas son del juego:
no las compartas.

1. Menú > Vídeo > Imagen > **Volcar texturas**: Sí. Juega un rato: cada textura nueva se guarda en `textures-dump/`.
2. Doble clic en **`hd-textures.cmd`**: amplía con IA (Real-ESRGAN ncnn Vulkan, `realesrgan-ncnn-vulkan-*-windows.zip`
   de https://github.com/xinntao/Real-ESRGAN/releases, descomprimido en la carpeta `realesrgan/`) las texturas de
   color volcadas y las deja en `textures/` (x2; `hd-textures.cmd --scale 4` para x4, que gasta más memoria de vídeo).
3. **Texturas HD**: Sí (viene activado). El juego usa las de `textures/` la próxima vez que carga cada textura.

También se pueden poner a mano: cualquier PNG en `textures/` cuyo nombre empiece por la huella de 16 cifras de su
volcado, con las mismas proporciones y al menos el mismo tamaño. (Las carpetas `texturas/` y `texturas-volcadas/` de las
versiones anteriores siguen valiendo.)

## Mods

Los mods que cambian los archivos del juego (su RomFS: modelos, texturas, textos, sonidos) funcionan como en los
emuladores. Pon cada uno en su propia carpeta dentro de `mods/`:

- **Windows:** en la carpeta del juego, junto a `smrpg-recomp.exe` (si cambiaste la carpeta de datos en la pantalla de
  inicio, se mira primero la `mods\` de la carpeta de datos y después la que está junto a `smrpg-recomp.exe`).
- **Linux (AppImage):** junto al archivo `.AppImage` (por ejemplo, `~/Games/mods/` junto a
  `~/Games/SMRPG-Recomp.AppImage`). Se mira primero la `mods/` de la carpeta de datos (`$RECOMPLAUNCHER_DATA/mods` con
  RecompLauncher, o si no `$XDG_DATA_HOME/smrpg-recomp/mods`, por defecto `~/.local/share/smrpg-recomp/mods`), y después
  la que está junto al `.AppImage`.
- **Linux (tar.xz):** junto al binario (`usr/bin/mods`), o en la carpeta de datos (se mira primero la carpeta de datos y
  después `usr/bin/mods`).

```
mods/
  Mi Mod/romfs/...                                        la carpeta romfs del mod
  Otro Mod/0100BC0018138000/romfs/...                     como viene para emuladores: también vale
  _Apagado/romfs/...                                      un nombre que empieza por _ : apagado
```

- El juego los lee al arrancar: un archivo del juego con la misma ruta se sustituye por el del mod, y uno que el juego no
  tiene se añade. No se copia nada y tu copia del juego no se toca: borrar la carpeta del mod lo deshace.
- Van por orden alfabético: si dos mods cambian el mismo archivo, se usa el del primero. `lasrecomp.log` lista las
  carpetas comprobadas (`[mods] checked: ...`) y qué hizo cada uno (sus líneas `[mods]`).
- Una traducción sustituye el texto de uno de los idiomas del juego (sus tablas en
  `Data\StreamingAssets\data_tbl\lang\`), y el juego muestra solo el idioma que tiene elegido: elige ese en **Vídeo >
  Idioma del juego**. El port tiene los idiomas del juego como la consola, entre ellos Inglés (Reino Unido), Español
  (Latinoamérica) y Francés (Canadá). Si el texto de un mod es de otro idioma que el que muestra el juego, su línea
  `[mods]` dice cuál elegir.
- La carpeta `romfs` del mod se busca hasta tres carpetas más abajo (`<mod>\romfs`, `<mod>\0100BC0018138000\romfs`,
  `<mod>\atmosphere\contents\0100BC0018138000\romfs`); una carpeta con el ID de título de otro juego se salta.
- Solo mods de los archivos del juego: los que parchean el programa del juego (`exefs`, trucos) no sirven para el código
  recompilado. El port juega las versiones 1.0.0 y 1.0.1 del juego: un mod hecho para una actualización posterior puede
  no cuadrar.
- Mods del juego: [GameBanana](https://gamebanana.com/games/18647). RecompLauncher todavía no instala este tipo de mods por
  sí solo: ponlos a mano en `mods\`.

## Qué hay hecho

El juego se juega de principio a fin en lo probado (vídeos, título, menús, partida, batallas, guardar y cargar, zonas
de todo el mapa). El detalle de cada versión está en `CHANGELOG.txt`; el estado técnico, en `STATUS.md` (los dos, en
inglés).
