# mkxp-z-vita · HardRPG

<p align="center"><a href="../../README.md">English</a> | <a href="README.ja.md">日本語</a> | <b>Español</b> | <a href="README.pt-BR.md">Português (Brasil)</a> | <a href="README.zh-Hans.md">简体中文</a></p>

<p align="center">
  <img src="../images/readme-header.gif" width="900" alt="HardRPG en una PS Vita: el launcher, juegos MV y MZ como Fear &amp; Hunger 2: Termina, Look Outside y The Coffin of Andy and Leyley, y después To the Moon, LISA, Hylics y otros juegos">
</p>

<p align="center"><b>Juega tus juegos de RPG Maker en PlayStation Vita</b><br>XP · VX · VX Ace · 2000 · 2003 · Dante 98 · MV / MZ (alfa)</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-PS%20Vita-0070d1?style=for-the-badge" alt="Platform: PS Vita">
  <a href="#status"><img src="https://img.shields.io/badge/Status-Alpha-orange?style=for-the-badge" alt="Status: Alpha"></a>
  <a href="../COMPATIBILITY.md"><img src="https://img.shields.io/badge/RPG%20Maker-XP%20%2F%20VX%20%2F%20Ace%20%2F%202000%20%2F%202003%20%2F%20Dante%2098%20%2F%20MV%20%2F%20MZ-5865f2?style=for-the-badge" alt="RPG Maker: XP, VX, VX Ace, 2000, 2003, Dante 98, MV, MZ"></a>
  <a href="https://github.com/Asukate/mkxp-z-vita/stargazers"><img src="https://img.shields.io/github/stars/Asukate/mkxp-z-vita?style=for-the-badge&logo=github&label=Star%20HardRPG&color=f5c542" alt="Star HardRPG on GitHub"></a>
</p>

<p align="center"><a href="#install">Instalar</a> · <a href="#add-your-games">Añadir juegos</a> · <a href="#what-hardrpg-can-do">Funciones</a> · <a href="#using-hardrpg">Uso</a> · <a href="#per-game-settings-and-controls">Controles</a> · <a href="#artwork-game-info-and-title-music">Imágenes</a> · <a href="#compatibility">Compatibilidad</a> · <a href="#something-went-wrong">Ayuda</a> · <a href="#faq">Preguntas</a> · <a href="#building">Compilar</a> · <a href="#support-hardrpg">Apoyar</a></p>

> [!NOTE]
> Esta es una traducción del [README](../../README.md) en inglés. Si algo no coincide, la versión en inglés es la más actual.

**HardRPG** ejecuta juegos de RPG Maker XP, VX, VX Ace, 2000, 2003, Dante 98, MV y
MZ en la PS Vita (MV y MZ en alfa temprana).
Copia tus juegos a la Vita y ábrelos desde una biblioteca con portadas.

- Los juegos XP, VX y VX Ace funcionan de forma nativa en mkxp-z-vita, el port para
  Vita de [mkxp-z](https://github.com/mkxp-z/mkxp-z) que vive en este repositorio.
- Los juegos de RPG Maker 2000 y 2003 funcionan en el [EasyRPG Player](https://easyrpg.org/) integrado.
- Los juegos de RPG Maker Dante 98 y Dante 98 II (los RPG Maker de PC-98) funcionan de
  forma nativa en un port integrado de [OpenDT](https://github.com/MaxSignal/OpenDT).
- Los juegos MV y MZ funcionan en un runtime de JavaScript integrado, basado en [V8](https://v8.dev/).

Es homebrew gratuito y de código abierto para cualquier Vita con HENkaku o Ensō.

> [!TIP]
> **HardRPG es gratis y lo hace una sola persona.** Una estrella ayuda a que más
> jugadores lo encuentren. [Patrocinar](https://github.com/sponsors/Asukate), cada mes o
> una sola vez, paga el tiempo y las herramientas que traen más juegos y motores a la Vita.
> [Cómo dar una estrella y patrocinar](#support-hardrpg)

<a id="install"></a>
## Instalar

Necesitas una Vita con homebrew. Puedes conseguir HardRPG aquí:

| Dónde | Cómo |
| --- | --- |
| [GitHub Releases](https://github.com/Asukate/mkxp-z-vita/releases/latest) | Descarga el `.vpk`, cópialo a la Vita e instálalo con [VitaShell](https://github.com/TheOfficialFloW/VitaShell). |
| [VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader) | En la Vita, busca **HardRPG** e instálalo. |
| [NeoVitaDB Downloader](https://github.com/robin994/NeoVitaDB-Downloader) | En la Vita, busca **HardRPG** e instálalo. |
| [VitaForge](https://github.com/josephinoo/vitaForge) | En la Vita, busca **HardRPG** e instálalo. |

Después abre **HardRPG** una vez. Crea sus carpetas en `ux0:/data/hardrpg/`.

**Actualizar:** VitaDB Downloader, NeoVitaDB Downloader y VitaForge avisan cuando sale
un HardRPG nuevo y lo instalan por ti; pueden tardar unas horas o más en mostrarlo
después de publicarse en GitHub. Desde GitHub, instala el `.vpk` nuevo encima del
anterior. En ambos casos tus juegos, partidas y ajustes se conservan.

<details>
<summary>HardRPG se cierra enseguida o muestra una pantalla negra al abrir</summary>

HardRPG necesita el compilador de shaders de Sony, `libshacccg.suprx`, en `ur0:/data/`.
Es una configuración que se hace una sola vez por consola. Lo más fácil es usar
[VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader#changelog),
que lo instala por ti. También puedes seguir [esta guía](https://github.com/Rinnegatamante/vitaGL#prerequisites).

</details>

<a id="add-your-games"></a>
## Añadir juegos

> [!IMPORTANT]
> No se incluye ningún juego. Usa juegos que tengas.

Copia la carpeta de cada juego en `ux0:/data/hardrpg/games/`.
Deja la carpeta tal como viene el juego: la carpeta que tiene `Game.ini` (XP, VX y
VX Ace), `RPG_RT.ini` (2000/2003) o `index.html` / `www/` (MV y MZ) dentro.

**Los juegos MV y MZ** no necesitan RTP. Copia la carpeta del juego con `www/`
(versiones de escritorio de MV) o con `js/rpg_core.js` / `js/rmmz_core.js` (versiones
web de MV y MZ). Si el juego viene empaquetado en un archivo `app.asar` de Electron,
desempaqueta primero sus archivos para que `index.html` y `js/` se vean en la carpeta.
Por ejemplo: `ux0:/data/hardrpg/games/Fear & Hunger/www/` (MV) o
`ux0:/data/hardrpg/games/Look Outside/index.html` (MZ). No hace falta una subcarpeta
MV o MZ: la biblioteca los coloca sola en sus pestañas MV y MZ.

**Los juegos Dante 98** vienen como imagen de disco de PC-98 (`.hdi`, `.nhd`, `.fdi`,
`.d88` y similares) o como los archivos propios del juego (`PLAYER.DAT` y sus archivos
`DAT_`). Pon cada juego en su propia carpeta dentro de `games/`: solo la imagen, o la
imagen con el `.ini` de Neko Project que traía. No hay nada que extraer.

```text
ux0:/data/hardrpg/
├── games/
│   ├── My Game/          ← la carpeta de un juego, tal como vino
│   └── Another Game/
├── fonts/                ← opcional: fuentes que pide un juego (ver abajo)
└── rtp/                  ← solo si un juego pide su RTP
    ├── Standard/         RPG Maker XP
    ├── RPGVX/            RPG Maker VX
    ├── RPGVXAce/         RPG Maker VX Ace
    ├── 2000/             RPG Maker 2000
    └── 2003/             RPG Maker 2003
```

> [!WARNING]
> **No anides demasiadas carpetas.** La Vita no puede abrir archivos que estén a más de
> unas 10 carpetas de profundidad desde `ux0:`. `ux0:/data/hardrpg/games/My Game/` ya usa
> 4, así que quedan unos 5 niveles dentro del juego. Pon la carpeta del juego directamente
> en `games/`, no dentro de carpetas extra como `games/Terror/My Game/My Game/`. Un juego
> con carpetas internas muy profundas puede no arrancar.

**¿Juegos guardados en otro sitio?** Pulsa **Start** en la biblioteca para abrir el
explorador de carpetas, ve a la carpeta y pulsa **Cuadrado** para añadir los juegos que
contiene. Se quedan donde están (el límite de profundidad de arriba también se aplica).

**¿Un juego en ZIP?** Descomprímelo primero, en tu PC o en la Vita con VitaShell, y pon
la carpeta en `games/`. HardRPG muestra los juegos en ZIP pero no los descomprime: en la
Vita eso tarda minutos incluso con un juego pequeño. Un juego en ZIP que ya descomprimió
un HardRPG anterior sigue funcionando.

Más detalles: [biblioteca y ajustes](../../launcher/README.md) (en inglés).

<a id="rtp-only-if-a-game-needs-it"></a>
### RTP (solo si un juego lo necesita)

Algunos juegos no incluyen los gráficos y sonidos estándar de RPG Maker y esperan que el
**RTP** (Run Time Package) de su motor esté instalado aparte. Si un juego dice que faltan
archivos, descarga el RTP de ese motor desde la web oficial de RPG Maker:

| Motor | Descarga oficial | Copiar en |
| --- | --- | --- |
| RPG Maker XP | [xp_rtp104e.exe](https://assets.rpgmakerweb.com/xp_rtp104e.exe) | `rtp/Standard/` |
| RPG Maker VX | [vx_rtp102e.zip](https://assets.rpgmakerweb.com/vx_rtp102e.zip) | `rtp/RPGVX/` |
| RPG Maker VX Ace | [RPGVXAce_RTP.zip](https://assets.rpgmakerweb.com/RPGVXAce_RTP.zip) | `rtp/RPGVXAce/` |
| RPG Maker 2000 | [rpg2000_rtp_installer.exe](https://assets.rpgmakerweb.com/rpg2000_rtp_installer.exe) | `rtp/2000/` |
| RPG Maker 2003 | [rpg2003_rtp_installer.zip](https://assets.rpgmakerweb.com/rpg2003_rtp_installer.zip) | `rtp/2003/` |

Son instaladores para PC y la Vita no puede ejecutarlos. Desempaqueta el RTP en tu PC
primero y luego copia sus carpetas (`Graphics` y `Audio`, o en 2000/2003 `System`,
`Music`, `CharSet` y las demás) en la carpeta `rtp/` correspondiente.

<details>
<summary><b>Windows</b></summary>

Ejecuta el instalador. En XP, VX y VX Ace los archivos quedan aquí; copia lo que hay
dentro de la carpeta:

- XP: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS\Standard`
- VX: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS2\RPGVX`
- VX Ace: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS3\RPGVXAce`

En 2000 y 2003 no hace falta instalar: abre el `.exe` del instalador con
[7-Zip](https://www.7-zip.org/) y extráelo. Copia las carpetas extraídas.

</details>

<details>
<summary><b>Linux y macOS</b></summary>

**1. Instala dos herramientas pequeñas, una sola vez.** Elige tu sistema:

- Arch, CachyOS, EndeavourOS, Manjaro:
  ```bash
  sudo pacman -S innoextract 7zip
  ```
- Debian, Ubuntu, Linux Mint:
  ```bash
  sudo apt install innoextract p7zip-full
  ```
- macOS ([Homebrew](https://brew.sh/)):
  ```bash
  brew install innoextract p7zip
  ```

**2. Desempaqueta el RTP.** Pon el archivo descargado en una carpeta vacía, abre una
terminal en esa carpeta y ejecuta las líneas de tu motor:

- **XP**
  ```bash
  innoextract xp_rtp104e.exe
  ```
  Copia todo lo que hay dentro de `app/` en `ux0:/data/hardrpg/rtp/Standard/`.
- **VX**
  ```bash
  7z x vx_rtp102e.zip
  innoextract RPGVX_RTP/Setup.exe
  ```
  Copia todo lo que hay dentro de `app/` en `ux0:/data/hardrpg/rtp/RPGVX/`.
- **VX Ace**
  ```bash
  7z x RPGVXAce_RTP.zip
  innoextract RTP100/Setup.exe
  ```
  Copia todo lo que hay dentro de `app/` en `ux0:/data/hardrpg/rtp/RPGVXAce/`.
- **2000**
  ```bash
  7z x rpg2000_rtp_installer.exe -oRTP2000
  ```
  Copia todo lo que hay dentro de `RTP2000/` en `ux0:/data/hardrpg/rtp/2000/`.
- **2003**
  ```bash
  7z x rpg2003_rtp_installer.zip
  7z x rpg2003_rtp_installer.exe -oRTP2003
  ```
  Copia todo lo que hay dentro de `RTP2003/` en `ux0:/data/hardrpg/rtp/2003/`.

</details>

**Ajustes → Ubicaciones del RTP** muestra qué RTP encontró HardRPG.

<a id="original-game-fonts"></a>
### Fuentes originales de los juegos

Muchos juegos usan una fuente de Windows, como MS Gothic, sin incluirla. HardRPG usa
entonces una fuente integrada parecida (para MS Gothic y MS Mincho usa Kosugi, que tiene
el mismo ancho de letra). El texto se lee bien, pero puede no verse como quería el
artista del juego. Para ver el juego con su fuente original, añádela tú:

1. Abre cualquier juego una vez para que HardRPG cree `ux0:/data/hardrpg/fonts/`.
2. Copia el archivo de la fuente en esa carpeta. En Windows, las fuentes están en
   `C:\Windows\Fonts` (MS Gothic y MS Mincho son `msgothic.ttc` y `msmincho.ttc`).
   Sirven archivos `.ttf`, `.otf`, `.ttc` y `.otc`.
3. Vuelve a abrir el juego.

Todo juego que pida esa fuente por su nombre, en inglés o en japonés, la usa. Una fuente
incluida en la carpeta `Fonts` del propio juego siempre tiene prioridad.

<a id="status"></a>
## Estado

> [!NOTE]
> HardRPG está en alfa. Muchos juegos funcionan bien, algunos tienen problemas y unos
> pocos no arrancan. Consulta la [lista de compatibilidad](../COMPATIBILITY.md) (en inglés) para tu juego.

**0.7.0 Alpha** es la versión actual. Novedades de 0.7.0:

- **Juegos de RPG Maker MV y MZ (alfa temprana):** se abren desde la misma biblioteca, con el menú del juego, trucos, controles, teclado, rescate tras un fallo y avance rápido. Espera ralentizaciones y pausas al cargar. ¿Probaste uno? [Infórmalo](https://github.com/Asukate/mkxp-z-vita/issues/new?template=00-mv-mz-game.yml), aunque funcione bien: cada informe ayuda a que funcionen más juegos.
- **Texto japonés:** las fuentes con mapas de bits ya no dibujan texto a rayas, se cargan las fuentes `.ttc` propias del juego y el texto japonés se muestra aunque la fuente no tenga japonés ([#41](https://github.com/Asukate/mkxp-z-vita/issues/41)).
- **King Exit 3.0.0j** y otros juegos con una traducción Langscore antigua arrancan ([#42](https://github.com/Asukate/mkxp-z-vita/issues/42)).
- **Batallas más fluidas** en BLACK SOULS II, N.P.C. Dreams y otros juegos VX Ace con ATB o muchas fases.
- **Reanudar tras un fallo** muestra una imagen del momento al que vuelve.
- **Exit Fate** se ha jugado de principio a fin en la Vita ([#40](https://github.com/Asukate/mkxp-z-vita/issues/40)).

Lista completa: [notas de la versión 0.7.0](../RELEASE-NOTES-0.7.0.md) (en inglés).

Versiones anteriores: [0.6.2](../RELEASE-NOTES-0.6.2.md) · [0.6.1](../RELEASE-NOTES-0.6.1.md) · [0.6.0](../RELEASE-NOTES-0.6.0.md) · [0.5.3](../RELEASE-NOTES-0.5.3.md) · [0.5.2](../RELEASE-NOTES-0.5.2.md) ·
[0.5.1](../RELEASE-NOTES-0.5.1.md) · [0.5.0](../RELEASE-NOTES-0.5.0.md) ·
[0.4.9](../RELEASE-NOTES-0.4.9.md) · [0.4.8](../RELEASE-NOTES-0.4.8.md) ·
[0.4.7](../RELEASE-NOTES-0.4.7.md) · [0.4.6](../RELEASE-NOTES-0.4.6.md) ·
[0.4.5](../RELEASE-NOTES-0.4.5.md) · [0.4.0](../RELEASE-NOTES-0.4.0.md) ·
[0.3.1](../RELEASE-NOTES-0.3.1.md) · [0.3.0](../RELEASE-NOTES-0.3.0.md) ·
[0.2.1](../RELEASE-NOTES-0.2.1.md) · [todas las versiones](https://github.com/Asukate/mkxp-z-vita/releases)

<a id="what-hardrpg-can-do"></a>
## Qué puede hacer HardRPG

**Juegos**

- Los juegos de RPG Maker **XP, VX y VX Ace** funcionan de forma nativa (RGSS1, RGSS2 y
  RGSS3, con Ruby real), incluidos los empaquetados en archivos `Game.rgssad`, `.rgss2a`
  o `.rgss3a`.
- Logros locales para las ediciones de Steam de juegos XP, VX y VX Ace. Consulta
  [logros de HardRPG](../ACHIEVEMENTS.md) (en inglés).
- Los juegos de RPG Maker **2000 y 2003** funcionan en el EasyRPG Player integrado, desde
  la misma biblioteca.
- Los juegos de RPG Maker **MV y MZ** (alfa temprana) funcionan de forma nativa en un
  runtime integrado de JavaScript V8 y vitaGL, desde la misma biblioteca, con el menú del
  juego, trucos, controles, teclado en pantalla, rescate tras un fallo, avance rápido y
  aumento de volumen. Aún son frecuentes las caídas de rendimiento, las pausas al cargar
  y los plugins sin probar.
- Los juegos de RPG Maker **Dante 98 y Dante 98 II** (PC-98) funcionan de forma nativa en
  el port integrado de OpenDT, directamente desde su imagen de disco, con el mismo menú
  del juego, controles, filtros de pantalla, avance rápido y tiempo de juego que los demás.
- Los juegos de Steam, itch.io, DLsite o de descarga gratuita se añaden igual: copia la
  carpeta del juego a la Vita tal cual, sin convertir ni reempaquetar nada.
- Algunos fangames de **Pokémon Essentials** (Pokémon Uranium, Pokémon Insurgence)
  funcionan en parte.

**Biblioteca**

- Vistas de carrusel, cuadrícula y lista, con búsqueda, orden, favoritos y una pestaña
  por motor.
- Portadas, fondos, logos, capturas y detalles encontrados en internet automáticamente
  (Steam, DLsite, VNDB, itch.io y más), o tus propias imágenes.
- La música de título de cada juego suena mientras está seleccionado.
- Añade juegos desde cualquier carpeta con el explorador de carpetas integrado; se
  quedan donde están.
- English, Español, Português (Brasil), 日本語 y 简体中文.

**Controles**

- Asigna cada botón a un botón de RPG Maker o a **cualquier tecla del teclado**, para que
  los juegos hechos para teclado de PC se jueguen en la Vita.
- **Pantalla táctil y panel táctil trasero** como botones: toda la superficie, mitades o
  cuatro esquinas.
- **Tocar para caminar:** toca un punto del mapa y tu personaje camina hasta allí.
- **Stick derecho:** imita al stick izquierdo, funciona como puntero de ratón, o cada
  dirección puede ser cualquier botón o tecla.
- **Botones turbo:** mantén un botón y se repite, a la velocidad que elijas.
- Un **teclado en pantalla** para los juegos que piden escribir: toca el icono del teclado
  en el borde de la pantalla mientras juegas. Los juegos que piden un nombre lo abren solos.
- Los ajustes se guardan por juego.

**Mientras juegas**

- **Menú del juego:** toca el icono ☰ en el borde de la pantalla (o el dock que se oculta
  solo en los juegos MV/MZ a pantalla completa), o mantén L + R + Start, para cambiar
  controles, pantalla, audio y velocidad sin salir del juego. Ocupa la pantalla 16:9 sobre
  el juego en pausa. El icono del teclado está justo debajo.
- **Trucos** (juegos XP, VX, VX Ace, MV, MZ y Pokémon Essentials), en el menú del juego:
  dinero, objetos, armas y armaduras, niveles y atributos del grupo, modo dios y curación,
  ganar o salir de una batalla, velocidad de movimiento, teletransporte con puntos
  guardados, interruptores y variables. Los trucos básicos funcionan en casi todos los
  juegos; los juegos que cambian el código propio de RPG Maker pueden no admitir algunos
  de los demás.
- **Avance rápido** (L + R), hasta el doble de la velocidad del juego.
- **Aumento de volumen** hasta 400 % para juegos que suenan bajo.
- Opciones de pantalla: proporción, escala, filtro Sharp o suave, y calidad de imagen
  (imágenes de 16 bits en la mitad de memoria, o de 32 bits).
- Un **indicador de FPS y rendimiento** (tiempo por cuadro, CPU, memoria, batería).

**Seguridad**

- **Rescate tras un fallo:** si un juego se detiene, ábrelo otra vez y sigue desde el
  último cambio de mapa o batalla. Tus propias partidas nunca se tocan.
- **Salir y continuar:** con el rescate tras un fallo activado, al salir de un juego se
  guarda tu sitio para la próxima vez.
- **Copias de partidas:** cada partida que un juego reemplaza se guarda fuera de la
  carpeta del juego (5 versiones por partida de forma predeterminada) y se puede
  recuperar desde la página Partidas guardadas del juego, incluso después de quitarlo
  de la biblioteca.
- **Guardado seguro:** una partida cortada por un fallo o un corte de energía conserva la
  anterior en vez de quedar rota.
- Informes de errores que puedes leer y exportar para enviarlos con un aviso de fallo.
- Las fuentes de Windows que faltan se sustituyen por fuentes integradas equivalentes, o
  usa las tuyas.

<a id="using-hardrpg"></a>
## Usar HardRPG

Los botones de confirmar y de volver (Cruz y Círculo) siguen de forma predeterminada el
ajuste del sistema de la Vita.

| Botón | En la biblioteca |
| --- | --- |
| Izquierda / Derecha | Moverse entre juegos |
| Confirmar | Ver los detalles del juego; pulsa otra vez para jugar |
| Volver | Volver atrás |
| Triángulo | Opciones: favorito, imágenes, ajustes del juego, cambiar nombre |
| Cuadrado | Mostrar u ocultar los detalles |
| Abajo (en detalles) | Capturas; Confirmar muestra una a pantalla completa |
| Arriba | Barra de herramientas: vista (carrusel, cuadrícula o lista), pestañas de motor, búsqueda, orden y filtro |
| L / R | Mostrar solo un motor (XP, VX, Ace, 2000/2003, MV, MZ, Dante 98) |
| Select | Buscar por nombre |
| Start | Abrir el explorador de carpetas |
| Táctil | Arrastra para desplazarte, toca para elegir, toca otra vez para jugar |

| Botones | En un juego |
| --- | --- |
| **L + R + Start** (mantener), o toca ☰ en el borde de la pantalla | Menú del juego: controles, pantalla, audio, velocidad, trucos, volver a la biblioteca |
| **L + R** | Activar y desactivar el avance rápido |
| **L + R + Select** (mantener) | Volver a la biblioteca; con el rescate tras un fallo activado, **Reanudar donde lo dejaste** vuelve a ese momento |

El menú del juego también se abre desde el pequeño icono en el borde vacío de la pantalla
(o desde el dock lateral arrastrable que se oculta solo en los juegos MV/MZ a pantalla
completa). Pausa el juego y los cambios se aplican al instante. Los juegos MV y MZ
comparten el mismo menú del juego, teclado en pantalla, trucos, controles personalizados,
rescate tras un fallo y combinaciones de botones que los juegos XP, VX y VX Ace. En los
juegos de RPG Maker 2000/2003 (EasyRPG), L + R + Select vuelve a la biblioteca; el menú
propio de EasyRPG está en Start. Los juegos Dante 98 tienen el mismo menú del juego y
botones que XP, VX y VX Ace (salvo el rescate tras un fallo).

<a id="per-game-settings-and-controls"></a>
## Ajustes y controles por juego

Selecciona un juego, pulsa **Triángulo** y luego **Ajustes del juego**:

- **Controles:** reasigna los controles del juego sobre una imagen de la Vita (ver abajo).
- **Pantalla:** proporción, escala, filtro y calidad de imagen.
- **Audio y MIDI:** aumento de volumen (hasta 400 % para juegos que suenan bajo incluso con
  la Vita al máximo, como Hylics), sonido, reverberación y coro MIDI.
- **Rendimiento y velocidad:** un indicador en el juego (FPS, tiempo por cuadro o datos
  completos con CPU, memoria y batería), avance rápido, rescate tras un fallo y copias de
  partidas.
- **Partidas guardadas:** cada versión guardada de cada partida, con su mapa, líder, nivel
  y tiempo de juego; recupera una (la partida que reemplaza también se guarda), haz una
  copia ahora o recupera partidas que faltan en el juego.
- **Cambiar nombre**, **Información del juego** y **Jugar**.
- **Quitar de la biblioteca:** quita el juego de la lista y luego pregunta si borrar
  también sus archivos (y, en un juego ZIP, su copia descomprimida). La respuesta es No
  a menos que elijas Sí.
- **Borrar el ZIP y conservar el juego:** en un juego ZIP que un HardRPG anterior ya
  descomprimió, libera el espacio del ZIP; el juego sigue funcionando desde su copia
  descomprimida.

En **Controles**, cada botón de la Vita, y partes de la pantalla táctil y del panel
trasero, pueden ser un botón de RPG Maker o **cualquier tecla del teclado**. Así se pueden
jugar juegos hechos para teclado de PC.

- **Botones:** elige un botón en la imagen, pulsa Confirmar y elige un botón de RPG Maker
  o una tecla del teclado en pantalla.
- **Pantalla táctil y panel trasero:** usa toda la superficie como un botón, o divídela en
  mitades o cuatro esquinas, mostradas en la parte delantera y trasera de la Vita. No se
  dibuja nada sobre el juego.
- **Tocar para caminar:** toca un punto del mapa y tu personaje camina hasta allí.
- **Stick derecho:** imita al stick izquierdo de forma predeterminada; o puntero de ratón,
  desactivado, o cualquier botón o tecla por dirección.
- **Turbo:** Cuadrado en la lista de teclas de un botón activa el turbo para él; la
  velocidad se ajusta en Controles.
- **Probar botones** muestra lo que hace cada botón y toque antes de jugar.

Los mismos ajustes de controles, pantalla, aumento de volumen y velocidad están en el menú
del juego (**L + R + Start**), donde se aplican mientras juegas.

*Ejemplo: LISA usa W, A, S y D para los combos. Pon el panel trasero en Cuatro esquinas y
asigna una de esas teclas a cada esquina.*

Detalles: [guía de controles](../vita-controls.md) (en inglés).

<a id="artwork-game-info-and-title-music"></a>
## Imágenes, info de juegos y música de título

HardRPG busca por sí solo portadas, fondos, logos, capturas y detalles (año,
desarrollador, descripción) de cada juego nuevo, en segundo plano, mientras está abierto y
conectado. Fuentes: Steam, DLsite, VNDB e itch.io funcionan tal cual; SteamGridDB, IGDB y
RAWG necesitan una clave gratuita, que se añade en **Ajustes → Info e imágenes de juegos**,
donde también se pueden desactivar las búsquedas automáticas. Si ninguna fuente conoce un
juego, se usa su propia pantalla de título.

**Triángulo → Cambiar imágenes e info** vuelve a buscar el juego y te deja elegir la
portada, el fondo y el logo entre lo que encontró cada fuente.

**Tus propias imágenes y música:** ponlas en `ux0:/data/hardrpg/art/<nombre del juego>/`
(el nombre del juego, o el de su carpeta o ZIP). Se usan en lugar de las descargadas:

| Archivo | Qué es |
| --- | --- |
| `cover.png` o `.jpg` | La portada en la biblioteca |
| `hero.png` o `.jpg` | El fondo detrás de ella |
| `logo.png` | El logo del título en la página de detalles |
| `shot1.png` … `shot4.png` | Capturas |
| `theme.ogg`, `.mp3` o `.wav` | Música de título |

Si no, la música de título sale del propio juego: la pista que suena en su pantalla de
título. No se descarga. El volumen y el encendido/apagado están en **Ajustes → Sonido**.

<a id="compatibility"></a>
## Compatibilidad

HardRPG ejecuta juegos de RPG Maker XP, VX, VX Ace, 2000, 2003, Dante 98 y (en alfa
temprana) MV y MZ. Algunos juegos se detienen con un error de script, y los juegos muy
exigentes pueden ir lentos.

**Cuadros por segundo:** cada versión de RPG Maker tiene su propio límite de velocidad.
Los juegos XP van a un máximo de **40 fps**, así que 40 fps es la velocidad completa de un
juego XP; algunos fijan su propio límite (Pokémon Uranium va a un máximo de 50). Los juegos
VX, VX Ace, 2000, 2003, MV y MZ apuntan a un máximo de **60 fps** (los juegos MV y MZ
exigentes suelen ir por debajo de 60 fps en la Vita o pausarse un momento al cargar mapas
y recursos pesados). Los juegos Dante 98 van a los **56 fps** del PC-98.

**¿Puedo jugar … en la Vita?** Juegos populares, probados en una PS Vita real:

| Juego | Motor | En HardRPG |
| --- | --- | --- |
| To the Moon | XP | ✅ Sí (ralentizaciones en algunas zonas) |
| Finding Paradise (Steam) | XP | ✅ Sí, 35–40 fps |
| LISA: The Painful, LISA: The Joyful | VX Ace | ✅ Sí |
| Ao Oni | XP | ✅ Sí, jugado de principio a fin |
| Ao Oni R | VX Ace | ✅ Sí |
| The Witch's House (original) | VX | ✅ Sí |
| Hylics | VX Ace | ✅ Sí (lento en algunas zonas) |
| BLACK SOULS, BLACK SOULS II | VX Ace | ✅ Sí |
| Hello Charlotte EP1, EP2, EP3 | VX Ace | ✅ Sí, todos jugados de principio a fin |
| Pocket Mirror (edición original de 2016) | VX Ace | 🟡 Funciona, partes finales sin probar |
| Mogeko Castle (inglés) | VX Ace | ✅ Sí |
| FNaF b Final Mix | VX Ace | ✅ Sí |
| The Endless Empty | VX Ace | ✅ Sí |
| Red Hood's Woods | VX Ace | ✅ Sí |
| Shin Megami Tensei VX: The Genesis | VX | ✅ Sí |
| N.P.C. Dreams | VX Ace | ✅ Sí |
| Exit Fate | XP | ✅ Sí, jugado de principio a fin |
| The Music Box (Mario) | XP | 🟡 Funciona, partes finales sin probar |
| OFF, Ib, Yume Nikki, Flow | 2000/2003 | ✅ Sí, con el EasyRPG Player integrado |
| Peret em Heru: For the Prisoners | Dante 98 | ✅ Sí, de forma nativa (OpenDT) |
| Corpse Party (1996, original de PC-98) | Dante 98 | 🟡 Funciona a velocidad completa con sonido y guardado, partes finales sin probar |
| Pokémon Uranium, Pokémon Insurgence | XP (Pokémon Essentials) | 🟡 Funciona, progreso sin probar |
| Pokémon Infinite Fusion | XP (Pokémon Essentials) | ⛔ No: necesita más memoria de la que la Vita le da al juego |
| Fear & Hunger | MV | 🟡 Funciona (alfa temprana; ralentizaciones en zonas y batallas pesadas, partes finales sin probar) |
| Fear & Hunger 2: Termina | MV | 🟡 Funciona (alfa temprana; cargas lentas y caídas de cuadros en mapas concurridos, partes finales sin probar) |
| The Coffin of Andy and Leyley | MV | 🟡 Funciona (alfa temprana; pausas ocasionales, partes finales sin probar) |
| Felvidek | MV | 🟡 Funciona (alfa temprana; vídeos y mapas funcionan, partes finales sin probar) |
| Trench Face | MV | 🟡 Funciona (alfa temprana; pausas breves al cambiar de mapa, partes finales sin probar) |
| Look Outside | MZ | 🟡 Funciona (alfa temprana; partes finales sin probar) |
| Saihate Station | MZ | 🟡 Funciona (alfa temprana; caídas de cuadros en escenas pesadas, partes finales sin probar) |

Un juego que no está en la lista aún no se ha probado. La mayoría de los juegos XP, VX,
VX Ace, 2000 y 2003 arrancan, así que pruébalo. La
[lista de compatibilidad](../COMPATIBILITY.md) completa tiene notas de cada juego. ¿Jugaste
un juego que no está en la lista? [Cuéntanos](../COMPATIBILITY.md#tested-a-game), aunque
funcione bien.

> [!NOTE]
> **El soporte de RPG Maker MV y MZ está en pruebas de alfa temprana.** Los juegos probados
> arrancan y se juegan, pero ninguno se ha jugado de principio a fin todavía, y las caídas
> de cuadros, las pausas al cargar, los límites de memoria y las incompatibilidades de
> plugins aún son frecuentes. Los informes y partidas de pruebas MV/MZ son muy bienvenidos.

> [!NOTE]
> **Los juegos de Pokémon Essentials** son nuevos y solo tienen soporte parcial: Pokémon
> Uranium y Pokémon Insurgence se juegan, pero algunos mapas y batallas van por debajo
> del límite de velocidad del juego; Pokémon Infinite Fusion no arranca. Otros fangames
> de Essentials no se han probado.

<a id="something-went-wrong"></a>
## ¿Algo salió mal?

Cuando un juego se detiene con un error, HardRPG muestra el error al volver a la
biblioteca. Puedes verlo otra vez en **Ajustes → Historial de errores** y pulsar
**Cuadrado** para exportarlo como archivo.

Con el **rescate tras un fallo** activado (lo predeterminado en juegos XP, VX, VX Ace, MV y
MZ), al abrir el juego otra vez se ofrece seguir donde estaba en el último cambio de mapa o
inicio de batalla. La copia se guarda en `ux0:/data/hardrpg/rescue/` y nunca reemplaza tus
partidas.

Para informar de un problema, [abre un issue](https://github.com/Asukate/mkxp-z-vita/issues)
e incluye:

- el nombre y la versión del juego (y dónde lo conseguiste, como Steam),
- qué estabas haciendo cuando pasó,
- el informe de error exportado, si lo hay.

**Opcional, pero muy útil: adjunta tu partida guardada.** Muchos problemas solo pasan en un
lugar, después de ciertos eventos de la historia o con ciertos objetos. Una partida de
justo antes del problema permite reproducirlo en minutos, en vez de rejugar el juego hasta
el mismo punto.

### Dónde están las partidas

| Juego | Ubicación de las partidas |
| --- | --- |
| Una carpeta de juego XP, VX o VX Ace en `games/` | Dentro de la propia carpeta del juego, normalmente `Save01.rxdata`, `Save01.rvdata` o `Save01.rvdata2` |
| Un juego ZIP descomprimido por un HardRPG anterior | Dentro de su copia descomprimida en `ux0:/data/hardrpg/cache/` |
| Un juego de RPG Maker MV o MZ | Dentro de la carpeta `save/` del juego (o `www/save/` en versiones de escritorio de MV), normalmente `file1.rpgsave` (MV) o `file0.rmmzsave` (MZ) |
| Un juego de RPG Maker 2000/2003 | `ux0:/data/hardrpg/saves/easyrpg/` (archivos llamados `Save01.lsd`, etc.) |
| Un juego Dante 98 | `ux0:/data/hardrpg/saves/opendt/`, una carpeta por juego (su imagen de disco no se toca) |

Algunos juegos guardan en una carpeta propia; si no la encuentras, menciónalo en el
informe. Las versiones anteriores de cada partida (copias de partidas) están en
`ux0:/data/hardrpg/save-backups/`, una carpeta por juego.

### Problemas conocidos

- Los juegos grandes pueden tardar en arrancar la primera vez.
- La primera vez que una versión nueva de HardRPG abre un juego, prepara sus gráficos
  durante unos segundos ("solo una vez").
- Los juegos cuya música de título es MIDI no tienen música en la biblioteca.

<a id="faq"></a>
## Preguntas frecuentes

**¿Puede una PS Vita ejecutar juegos de RPG Maker?**
Sí, con homebrew (HENkaku o Ensō). HardRPG ejecuta juegos de RPG Maker XP, VX, VX Ace,
2000, 2003, Dante 98 y (en alfa temprana) MV y MZ. Consulta [Instalar](#install).

**¿Puedo jugar juegos de RPG Maker XP, VX o VX Ace en la Vita?**
Sí. HardRPG los ejecuta de forma nativa, con un intérprete de Ruby real, como la versión
de PC del juego. Los juegos empaquetados en un archivo `Game.rgssad`, `.rgss2a` o
`.rgss3a` también funcionan.

**¿Puedo jugar To the Moon, LISA, Ao Oni, Hylics, BLACK SOULS o The Witch's House en la Vita?**
Sí, todos funcionan en HardRPG. Consulta la [tabla de juegos populares](#compatibility).

**¿Y los juegos de RPG Maker MV y MZ, como Fear & Hunger, Look Outside u OMORI?**
El soporte de MV y MZ está disponible en **pruebas de alfa temprana** desde la 0.7.0.
HardRPG ejecuta los juegos MV y MZ de forma nativa en un runtime integrado de JavaScript V8
y vitaGL. Varios juegos ya arrancan y se juegan (entre ellos Fear & Hunger, Fear & Hunger 2:
Termina, The Coffin of Andy and Leyley, Felvidek, Trench Face, Look Outside y Saihate
Station), aunque ninguno se ha jugado de principio a fin todavía, y las caídas de cuadros,
las pausas al cargar y los problemas de plugins aún son frecuentes. Otros juegos (como
OMORI) aún no se han verificado en hardware. Consulta la
[lista de compatibilidad](../COMPATIBILITY.md) e informa de cómo van tus juegos.

**¿Es lo mismo que mkxp-vita?**
No. mkxp-vita es un fork antiguo de mkxp para Vita sin versiones publicadas. HardRPG es un
port para Vita de mkxp-z, el sucesor mantenido de mkxp, con versiones regulares que puedes
instalar.

**¿En qué se diferencia de EasyRPG Player para la Vita?**
EasyRPG Player solo ejecuta juegos de RPG Maker 2000 y 2003. HardRPG incluye EasyRPG Player
para esos y añade juegos XP, VX, VX Ace, Dante 98 y MV/MZ en alfa, todo en una biblioteca
con portadas, controles por juego, rescate tras un fallo y el menú del juego. Tus juegos
2000 y 2003 pueden quedarse en la carpeta de EasyRPG: añádela con el explorador de carpetas.

**¿Puedo jugar mis juegos de RPG Maker de Steam en la Vita?**
Si el juego se hizo con RPG Maker XP, VX, VX Ace, 2000, 2003, MV o MZ, sí (con MV y MZ en
pruebas de alfa temprana). Copia su carpeta desde la carpeta de instalación de Steam
(`steamapps/common/<juego>`) a `ux0:/data/hardrpg/games/`. Copia la carpeta que tiene
`Game.ini`, `RPG_RT.ini` o `index.html` / `www/`.

**¿Con qué RPG Maker se hizo mi juego?**
Mira en la carpeta del juego: `Game.rgssad` o `Data/*.rxdata` es XP, `.rvdata` es VX,
`.rvdata2` o `Game.rgss3a` es VX Ace, `RPG_RT.ldb` es 2000/2003, `PLAYER.DAT` o una imagen
de disco de PC-98 (`.hdi`, `.fdi`) es Dante 98, `js/rpg_core.js` (en la raíz o dentro de
`www/`) es MV, y `js/rmmz_core.js` es MZ. En HardRPG, **L / R** en la biblioteca muestra un
motor cada vez.

**¿Dónde descargo HardRPG y cómo lo actualizo?**
Desde VitaDB Downloader, NeoVitaDB Downloader, VitaForge o GitHub Releases (consulta
[Instalar](#install)). Las tres tiendas de la Vita muestran las actualizaciones y las
instalan. Desde GitHub, instala el VPK nuevo encima del anterior.

**¿Actualizar HardRPG borra mis juegos o partidas?**
No. Las carpetas de juegos, las partidas y los ajustes se conservan.

**¿HardRPG trae juegos?**
No. Copia a la Vita juegos que tengas (consulta [Añadir juegos](#add-your-games)).

**Un juego dice que no encuentra el RTP. ¿Qué hago?**
Instala una vez el RTP de esa versión de RPG Maker, como en
[RTP](#rtp-only-if-a-game-needs-it). Todos los juegos que lo necesitan lo encontrarán.
Los juegos de RPG Maker MV y MZ no usan RTP.

**Mi juego vino en un ZIP.**
Descomprímelo primero en tu PC y copia la carpeta a `games/`. HardRPG muestra los juegos
en ZIP pero no los descomprime, porque en la Vita tarda minutos.

**Mis juegos están en otra carpeta.**
Pulsa **Start** en la biblioteca, ve a esa carpeta y pulsa **Cuadrado**. Los juegos se
quedan donde están.

**Un juego no arranca o dice que faltan archivos, aunque la carpeta parece correcta.**
Puede que la carpeta esté demasiado profunda. La Vita no puede abrir archivos a más de unas
10 carpetas de profundidad desde `ux0:`. Mueve la carpeta del juego directamente a `games/`
(consulta [Añadir juegos](#add-your-games)).

**¿Puedo usar la pantalla táctil?**
Sí. Tocar para caminar lleva a tu personaje al punto que tocas, y la pantalla táctil y el
panel táctil trasero pueden funcionar como botones o teclas. Actívalos en
**Triángulo → Ajustes del juego → Controles**.

**¿Hay trucos?**
Sí. Abre el menú del juego (**L + R + Start**, o toca ☰ en el borde de la pantalla) y elige
**Trucos**: dinero, objetos, armas y armaduras, niveles del grupo, experiencia y atributos,
modo dios, curación, ganar o salir de una batalla, velocidad de movimiento, teletransporte,
interruptores y variables. Funcionan en juegos XP, VX, VX Ace, MV, MZ y Pokémon Essentials.
Los básicos funcionan en casi todos los juegos; un juego que cambia el código propio de
RPG Maker puede no admitir algunos de los demás, y HardRPG lo indica en vez de cambiar
nada. Nada cambia hasta que confirmas, y guardar en el juego conserva lo que te dieron los
trucos.

**Sobrescribí una partida por error. ¿Puedo recuperarla?**
Sí, con las copias de partidas (activadas de forma predeterminada en juegos XP, VX, VX Ace,
2000 y 2003; las copias de partidas de MV y MZ aún no existen, aunque el rescate tras un
fallo sí funciona). Cada vez que un juego compatible reemplaza una partida, HardRPG guarda
la anterior fuera de la carpeta del juego. Selecciona el juego, pulsa
**Triángulo → Ajustes del juego → Partidas guardadas**, elige la partida y la versión a
recuperar. La partida que se reemplaza también se guarda como copia, así que puedes volver
atrás. Las copias de un juego que quitaste están en **Ajustes → Copias de partidas**; añade
el juego otra vez y sus partidas vuelven.

**¿Puedo jugar juegos de RPG Maker para PC-98 (Dante 98)?**
Sí. Los juegos Dante 98 y Dante 98 II funcionan de forma nativa en el port integrado de
OpenDT de HardRPG, a la velocidad completa del PC-98, con sonido y guardado. Pon la imagen
de disco del juego (`.hdi`, `.fdi`, `.d88` y similares) en su propia carpeta dentro de
`games/`; no hay nada que extraer. Otros discos de PC-98 funcionan en el NP2kai integrado.
Consulta [Añadir juegos](#add-your-games).

**¿Puedo usar el stick derecho o el turbo?**
Sí. En **Controles**, el stick derecho imita al izquierdo de forma predeterminada, o
funciona como puntero de ratón, o cada dirección puede ser cualquier botón o tecla.
Cualquier botón puede ser un botón turbo que se repite mientras lo mantienes.

**El texto muestra cuadros, se superpone o se corta.**
Probablemente el juego quiere una fuente de Windows que no incluye. Consulta
[Fuentes originales de los juegos](#original-game-fonts) para usar tu propia copia.

**El juego necesita una tecla del teclado o me pide escribir un nombre.**
Asigna cualquier tecla del teclado a un botón de la Vita en **Controles**
([Ajustes por juego](#per-game-settings-and-controls)). Para escribir, toca el botón del
teclado en el borde izquierdo de la pantalla; los juegos que piden texto lo abren solos.

**Un juego suena muy bajo.**
Sube el **Aumento de volumen** (hasta 400 %) en los ajustes de audio del juego o en el menú
del juego.

**Un juego va lento.**
Consulta la [lista de compatibilidad](../COMPATIBILITY.md): se sabe que algunos juegos bajan
de 60 fps. Los juegos MV y MZ en particular exigen más a la CPU y la memoria de la Vita, y
pueden perder cuadros o pausarse un momento al cargar mapas, scripts o imágenes grandes. El
primer arranque tras una actualización prepara los gráficos durante unos segundos.
**L + R** activa el avance rápido para escenas lentas.

**Un juego se cerró por un fallo. ¿Perdí mi progreso?**
Normalmente no. Con el rescate tras un fallo activado, al abrir el juego otra vez se ofrece
seguir desde el último cambio de mapa o batalla. Una partida cortada por el fallo conserva
la anterior. Por favor, [infórmalo](#something-went-wrong), con tu partida si puedes.

<a id="screenshots"></a>
## Capturas

Juegos MV y MZ (alfa), en una PS Vita con HardRPG 0.7.0:

<table>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/fear-and-hunger.png"><img src="../images/screenshots/fear-and-hunger.png" width="420" alt="Fear & Hunger on PS Vita"></a><br>
      <b>Fear & Hunger</b>
    </td>
    <td align="center" width="50%">
      <a href="../images/screenshots/fear-hunger-2-termina.png"><img src="../images/screenshots/fear-hunger-2-termina.png" width="420" alt="Fear & Hunger 2: Termina on PS Vita"></a><br>
      <b>Fear & Hunger 2: Termina</b>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/look-outside.png"><img src="../images/screenshots/look-outside.png" width="420" alt="Look Outside on PS Vita"></a><br>
      <b>Look Outside</b>
    </td>
    <td align="center" width="50%">
      <a href="../images/screenshots/the-coffin-of-andy-and-leyley.png"><img src="../images/screenshots/the-coffin-of-andy-and-leyley.png" width="420" alt="The Coffin of Andy and Leyley on PS Vita"></a><br>
      <b>The Coffin of Andy and Leyley</b>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/saihate-station.png"><img src="../images/screenshots/saihate-station.png" width="420" alt="Saihate Station on PS Vita"></a><br>
      <b>Saihate Station</b>
    </td>
    <td></td>
  </tr>
</table>

El launcher, en una PS Vita con HardRPG 0.7.0:

<table>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-home.png"><img src="../images/screenshots/launcher-home.png" width="420" alt="The HardRPG library on PS Vita"></a><br>
      <sub>La biblioteca</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-details.png"><img src="../images/screenshots/launcher-details.png" width="420" alt="A game's details page in HardRPG"></a><br>
      <sub>Los detalles de un juego, con sus capturas</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-mv-tab.png"><img src="../images/screenshots/launcher-mv-tab.png" width="420" alt="The MV tab of the HardRPG library"></a><br>
      <sub>Una pestaña por motor, MV y MZ incluidos</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-filter.png"><img src="../images/screenshots/launcher-filter.png" width="420" alt="The filter panel in HardRPG"></a><br>
      <sub>Ordena y filtra la biblioteca</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-options.png"><img src="../images/screenshots/launcher-options.png" width="420" alt="The options menu of a game in HardRPG"></a><br>
      <sub>Opciones de un juego</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-game-settings.png"><img src="../images/screenshots/launcher-game-settings.png" width="420" alt="Per-game settings in HardRPG"></a><br>
      <sub>Ajustes de cada juego</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-controls.png"><img src="../images/screenshots/launcher-controls.png" width="420" alt="The controls map in HardRPG"></a><br>
      <sub>Controles sobre una imagen de la Vita</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-resume.png"><img src="../images/screenshots/launcher-resume.png" width="420" alt="The Resume screen in HardRPG"></a><br>
      <sub>Sigue donde lo dejaste, incluso tras un fallo</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-settings.png"><img src="../images/screenshots/launcher-settings.png" width="420" alt="HardRPG settings"></a><br>
      <sub>Ajustes</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-whats-new.png"><img src="../images/screenshots/launcher-whats-new.png" width="420" alt="The What's new screen in HardRPG 0.7.0"></a><br>
      <sub>Novedades, mostradas una vez tras actualizar</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/in-game-keyboard.png"><img src="../images/screenshots/in-game-keyboard.png" width="420" alt="The in-game keyboard over Ao Oni R"></a><br>
      <sub>El teclado en pantalla, para juegos que piden escribir</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-about.png"><img src="../images/screenshots/launcher-about.png" width="420" alt="The About page in HardRPG"></a><br>
      <sub>Notas de la versión</sub>
    </td>
  </tr>
</table>

Más juegos, capturados en una PS Vita con HardRPG 0.3.0:

<table>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/to-the-moon.png"><img src="../images/screenshots/to-the-moon.png" width="420" alt="To the Moon on PS Vita"></a><br>
      <b>To the Moon</b>
    </td>
    <td align="center" width="50%">
      <a href="../images/screenshots/lisa.png"><img src="../images/screenshots/lisa.png" width="420" alt="LISA: The Painful on PS Vita"></a><br>
      <b>LISA: The Painful</b>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/hylics.png"><img src="../images/screenshots/hylics.png" width="420" alt="Hylics on PS Vita"></a><br>
      <b>Hylics</b>
    </td>
    <td align="center" width="50%">
      <a href="../images/screenshots/the-witchs-house.png"><img src="../images/screenshots/the-witchs-house.png" width="420" alt="The Witch’s House on PS Vita"></a><br>
      <b>The Witch’s House</b>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/ao-oni.png"><img src="../images/screenshots/ao-oni.png" width="420" alt="Ao Oni on PS Vita"></a><br>
      <b>Ao Oni</b>
    </td>
    <td align="center" width="50%">
      <a href="../images/screenshots/black-souls.png"><img src="../images/screenshots/black-souls.png" width="420" alt="BLACK SOULS on PS Vita"></a><br>
      <b>BLACK SOULS</b>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/black-souls-ii.png"><img src="../images/screenshots/black-souls-ii.png" width="420" alt="BLACK SOULS II on PS Vita"></a><br>
      <b>BLACK SOULS II</b>
    </td>
    <td align="center" width="50%">
      <a href="../images/screenshots/fnafb-final-mix.png"><img src="../images/screenshots/fnafb-final-mix.png" width="420" alt="FNaF b Final Mix on PS Vita"></a><br>
      <b>FNaF b Final Mix</b>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="../images/screenshots/mogeko-castle.png"><img src="../images/screenshots/mogeko-castle.png" width="420" alt="Mogeko Castle on PS Vita"></a><br>
      <b>Mogeko Castle</b>
    </td>
    <td align="center" width="50%">
      <a href="../images/screenshots/red-hoods-woods.png"><img src="../images/screenshots/red-hoods-woods.png" width="420" alt="Red Hood’s Woods on PS Vita"></a><br>
      <b>Red Hood’s Woods</b>
    </td>
  </tr>
</table>

<a id="building"></a>
## Compilar

Para desarrolladores: la [guía de compilación](../BUILDING.md) (en inglés) cubre el
contenedor de VitaSDK, las dependencias y el empaquetado del VPK. La
[vista previa del launcher en escritorio](../LAUNCHER-PREVIEW.md) (en inglés) ejecuta el
launcher en un PC para trabajar rápido en la interfaz.

| Directorio | Para qué |
| --- | --- |
| `src/`, `binding/`, `shader/`, `assets/` | Motor, bindings de Ruby, renderizador y recursos integrados |
| `backends/` | Integración de EasyRPG Player para RPG Maker 2000/2003; runtimes de OpenDT (Dante 98) y NP2kai (PC-98); el runtime MV/MZ (`backends/mvmz/`) |
| `launcher/` | Valores predeterminados del paquete, scripts que se cargan en los juegos, recursos de LiveArea |
| `deps/` | Dependencias fijadas y sus parches |
| `scripts/`, `ci/` | Compilación, empaquetado, verificación y CI |
| `docs/` | Guías, compatibilidad e imágenes del README |

<a id="support-hardrpg"></a>
## Apoya HardRPG

HardRPG es gratis y lo hace una sola persona. Cada arreglo, mejora de velocidad y motor
nuevo lleva muchas horas de trabajo, versión tras versión. Una estrella ayuda a que más
jugadores de PS Vita lo encuentren, y no cuesta nada. Patrocinar, aunque sea con un monto
mensual pequeño, paga el tiempo y las herramientas que traen más juegos y motores a la Vita.

<table>
<tr>
<td align="center" width="50%"><a href="https://github.com/Asukate/mkxp-z-vita"><img src="../images/how-to-star.gif" alt="Star"></a><br><b>Estrella:</b> pulsa <b>Star</b> arriba a la derecha de la página del proyecto.</td>
<td align="center" width="50%"><a href="https://github.com/sponsors/Asukate"><img src="../images/how-to-sponsor.gif" alt="Sponsor"></a><br><b>Patrocinar:</b> <a href="https://github.com/sponsors/Asukate">github.com/sponsors/Asukate</a>, cada mes o una sola vez, la cantidad que quieras.</td>
</tr>
</table>

En la Vita, los mismos dos enlaces son códigos QR: abre la página de información (i, arriba
a la derecha del launcher) y pulsa Triángulo.

<a id="credits-and-licenses"></a>
## Créditos y licencias

HardRPG lo desarrolla [Asukate](https://github.com/Asukate).
Basado en [mkxp-z](https://github.com/mkxp-z/mkxp-z) y el mkxp original de Ancurio, con
[EasyRPG Player](https://easyrpg.org/), [OpenDT](https://github.com/MaxSignal/OpenDT) para
los juegos Dante 98, [NP2kai](https://github.com/libretro/NP2kai),
[V8](https://v8.dev/) para el runtime MV/MZ, [VitaSDK](https://vitasdk.org/),
[vitaGL](https://github.com/Rinnegatamante/vitaGL) y
[vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) de Rinnegatamante, Ruby y las
demás bibliotecas listadas en los [avisos de terceros](../../THIRD-PARTY-NOTICES.md).

El motor mantiene su licencia GPL-2.0-or-later; los componentes con GPL v3 y otros términos
conservan sus avisos y textos de licencia. Consulta [COPYING](../../COPYING) y
[LICENSES/](../../LICENSES/). Los juegos pertenecen a sus respectivos dueños.

Ilustración de la cabecera: [Tokyoship, Wikimedia Commons](https://commons.wikimedia.org/wiki/File:PlayStation_Vita_illustration.svg),
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), modificada añadiendo una imagen
de juego a la pantalla.
