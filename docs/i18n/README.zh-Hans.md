# mkxp-z-vita · HardRPG

<p align="center"><a href="../../README.md">English</a> | <a href="README.ja.md">日本語</a> | <a href="README.es.md">Español</a> | <a href="README.pt-BR.md">Português (Brasil)</a> | <b>简体中文</b></p>

<p align="center">
  <img src="../images/readme-header.gif" width="900" alt="PS Vita 上的 HardRPG：启动器、Fear &amp; Hunger 2: Termina、Look Outside、The Coffin of Andy and Leyley 等 MV 和 MZ 游戏，以及 To the Moon、LISA、Hylics 等游戏">
</p>

<p align="center"><b>在 PlayStation Vita 上玩你的 RPG Maker 游戏</b><br>XP · VX · VX Ace · 2000 · 2003 · Dante 98 · MV / MZ（测试版）</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-PS%20Vita-0070d1?style=for-the-badge" alt="Platform: PS Vita">
  <a href="#status"><img src="https://img.shields.io/badge/Status-Alpha-orange?style=for-the-badge" alt="Status: Alpha"></a>
  <a href="../COMPATIBILITY.md"><img src="https://img.shields.io/badge/RPG%20Maker-XP%20%2F%20VX%20%2F%20Ace%20%2F%202000%20%2F%202003%20%2F%20Dante%2098%20%2F%20MV%20%2F%20MZ-5865f2?style=for-the-badge" alt="RPG Maker: XP, VX, VX Ace, 2000, 2003, Dante 98, MV, MZ"></a>
  <a href="https://github.com/Asukate/mkxp-z-vita/stargazers"><img src="https://img.shields.io/github/stars/Asukate/mkxp-z-vita?style=for-the-badge&logo=github&label=Star%20HardRPG&color=f5c542" alt="Star HardRPG on GitHub"></a>
</p>

<p align="center"><a href="#install">安装</a> · <a href="#add-your-games">添加游戏</a> · <a href="#what-hardrpg-can-do">功能</a> · <a href="#using-hardrpg">使用</a> · <a href="#per-game-settings-and-controls">操作</a> · <a href="#artwork-game-info-and-title-music">图片</a> · <a href="#compatibility">兼容性</a> · <a href="#something-went-wrong">帮助</a> · <a href="#faq">常见问题</a> · <a href="#building">编译</a> · <a href="#support-hardrpg">支持</a></p>

> [!NOTE]
> 本文是英文 [README](../../README.md) 的翻译。如有不一致，以英文版为准。

**HardRPG** 可以在 PS Vita 上运行 RPG Maker XP、VX、VX Ace、2000、2003、Dante 98、MV
和 MZ 游戏（MV 和 MZ 处于早期测试版）。
把游戏复制到 Vita，就能从带封面的游戏库中启动。

- XP、VX 和 VX Ace 游戏在 mkxp-z-vita 上原生运行，这是本仓库为 Vita 移植的
  [mkxp-z](https://github.com/mkxp-z/mkxp-z)。
- RPG Maker 2000 和 2003 游戏在内置的 [EasyRPG Player](https://easyrpg.org/) 上运行。
- RPG Maker Dante 98 和 Dante 98 II（PC-98 上的 RPG Maker）游戏在内置的
  [OpenDT](https://github.com/MaxSignal/OpenDT) 移植版上原生运行。
- MV 和 MZ 游戏在内置的、基于 [V8](https://v8.dev/) 的 JavaScript 运行时上运行。

这是免费、开源的自制软件，适用于任何装有 HENkaku 或 Ensō 的 Vita。

> [!TIP]
> **HardRPG 免费，由一个人开发。** 点星能让更多玩家发现它。
> [赞助](https://github.com/sponsors/Asukate)（按月或一次性）能支付把更多游戏和引擎带到
> Vita 所需的时间和工具。
> [如何点星和赞助](#support-hardrpg)

<a id="install"></a>
## 安装

你需要一台可以运行自制软件的 Vita。可以从以下来源获取 HardRPG：

| 来源 | 方法 |
| --- | --- |
| [GitHub Releases](https://github.com/Asukate/mkxp-z-vita/releases/latest) | 下载 `.vpk`，复制到 Vita，用 [VitaShell](https://github.com/TheOfficialFloW/VitaShell) 安装。 |
| [VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader) | 在 Vita 上搜索 **HardRPG** 并安装。 |
| [NeoVitaDB Downloader](https://github.com/robin994/NeoVitaDB-Downloader) | 在 Vita 上搜索 **HardRPG** 并安装。 |
| [VitaForge](https://github.com/josephinoo/vitaForge) | 在 Vita 上搜索 **HardRPG** 并安装。 |

然后打开一次 **HardRPG**。它会在 `ux0:/data/hardrpg/` 中创建所需的文件夹。

**更新：** VitaDB Downloader、NeoVitaDB Downloader 和 VitaForge 会在新版 HardRPG 发布时
提示并替你安装；它们可能要在 GitHub 发布后几个小时或更久才会显示。从 GitHub 更新时，
直接把新的 `.vpk` 覆盖安装到旧版上即可。无论哪种方式，你的游戏、存档和设置都会保留。

<details>
<summary>HardRPG 一打开就关闭，或者启动时黑屏</summary>

HardRPG 需要索尼的着色器编译器 `libshacccg.suprx` 放在 `ur0:/data/` 中。每台主机只需
设置一次。最简单的方法是使用
[VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader#changelog)，
它会自动安装。也可以按照[这份指南](https://github.com/Rinnegatamante/vitaGL#prerequisites)操作。

</details>

<a id="add-your-games"></a>
## 添加游戏

> [!IMPORTANT]
> 本软件不包含任何游戏。请使用你拥有的游戏。

把每个游戏的文件夹复制到 `ux0:/data/hardrpg/games/`。
文件夹请保持游戏发行时的原样：复制里面有 `Game.ini`（XP、VX 和 VX Ace）、
`RPG_RT.ini`（2000/2003）或 `index.html` / `www/`（MV 和 MZ）的那个文件夹。

**MV 和 MZ 游戏**不需要 RTP。复制带有 `www/`（MV 桌面版）或 `js/rpg_core.js` /
`js/rmmz_core.js`（MV 网页版和 MZ）的游戏文件夹。如果游戏被打包成 Electron 的
`app.asar` 文件，请先解包游戏文件，让 `index.html` 和 `js/` 出现在文件夹中。
例如：`ux0:/data/hardrpg/games/Fear & Hunger/www/`（MV）或
`ux0:/data/hardrpg/games/Look Outside/index.html`（MZ）。不需要 MV 或 MZ 子文件夹：
游戏库会自动把它们分到 MV 和 MZ 标签页。

**Dante 98 游戏**以 PC-98 磁盘镜像（`.hdi`、`.nhd`、`.fdi`、`.d88` 等）或游戏本身的
文件（`PLAYER.DAT` 及其 `DAT_` 文件）的形式发行。在 `games/` 中为每个游戏单独建一个
文件夹：只放磁盘镜像，或连同附带的 Neko Project `.ini` 一起放。无需解压。

```text
ux0:/data/hardrpg/
├── games/
│   ├── My Game/          ← 一个游戏文件夹，保持原样
│   └── Another Game/
├── fonts/                ← 可选：游戏需要的字体（见下文）
└── rtp/                  ← 仅当游戏需要 RTP 时
    ├── Standard/         RPG Maker XP
    ├── RPGVX/            RPG Maker VX
    ├── RPGVXAce/         RPG Maker VX Ace
    ├── 2000/             RPG Maker 2000
    └── 2003/             RPG Maker 2003
```

> [!WARNING]
> **文件夹不要嵌套太深。** Vita 无法打开距 `ux0:` 超过大约 10 层文件夹的文件。
> `ux0:/data/hardrpg/games/My Game/` 已经占了 4 层，所以游戏内部大约只剩 5 层。请把
> 游戏文件夹直接放在 `games/` 下，不要再套额外的文件夹，例如
> `games/恐怖/My Game/My Game/`。内部文件夹特别深的游戏可能无法启动。

**游戏放在别的地方？** 在游戏库中按 **Start** 打开文件夹浏览器，进入该文件夹，按
**方块键** 添加其中的游戏。游戏会留在原处（上面的层数限制同样适用）。

**游戏是 ZIP？** 请先在电脑上或在 Vita 上用 VitaShell 解压，再把文件夹放进 `games/`。
HardRPG 会列出 ZIP 游戏，但不会解压：在 Vita 上即使是小游戏也要几分钟。以前的 HardRPG
已经解压过的 ZIP 游戏仍然可以玩。

更多细节：[游戏库与设置](../../launcher/README.md)（英文）。

<a id="rtp-only-if-a-game-needs-it"></a>
### RTP（仅当游戏需要时）

有些游戏不包含 RPG Maker 的标准图像和声音，而是要求单独安装对应引擎的 **RTP**
（运行时包）。如果游戏提示缺少文件，请从 RPG Maker 官网下载该引擎的 RTP：

| 引擎 | 官方下载 | 复制到 |
| --- | --- | --- |
| RPG Maker XP | [xp_rtp104e.exe](https://assets.rpgmakerweb.com/xp_rtp104e.exe) | `rtp/Standard/` |
| RPG Maker VX | [vx_rtp102e.zip](https://assets.rpgmakerweb.com/vx_rtp102e.zip) | `rtp/RPGVX/` |
| RPG Maker VX Ace | [RPGVXAce_RTP.zip](https://assets.rpgmakerweb.com/RPGVXAce_RTP.zip) | `rtp/RPGVXAce/` |
| RPG Maker 2000 | [rpg2000_rtp_installer.exe](https://assets.rpgmakerweb.com/rpg2000_rtp_installer.exe) | `rtp/2000/` |
| RPG Maker 2003 | [rpg2003_rtp_installer.zip](https://assets.rpgmakerweb.com/rpg2003_rtp_installer.zip) | `rtp/2003/` |

这些是电脑上的安装程序，Vita 无法运行。请先在电脑上解开 RTP，再把其中的文件夹
（`Graphics` 和 `Audio`；2000/2003 则是 `System`、`Music`、`CharSet` 等）复制到对应的
`rtp/` 文件夹。

<details>
<summary><b>Windows</b></summary>

运行安装程序。XP、VX 和 VX Ace 的文件会装到以下位置，请复制文件夹里面的内容：

- XP: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS\Standard`
- VX: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS2\RPGVX`
- VX Ace: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS3\RPGVXAce`

2000 和 2003 不用安装：用 [7-Zip](https://www.7-zip.org/) 打开安装程序 `.exe` 并解压，
然后复制解压出的文件夹。

</details>

<details>
<summary><b>Linux 和 macOS</b></summary>

**1. 安装两个小工具（只需一次）。** 选择你的系统：

- Arch、CachyOS、EndeavourOS、Manjaro：
  ```bash
  sudo pacman -S innoextract 7zip
  ```
- Debian、Ubuntu、Linux Mint：
  ```bash
  sudo apt install innoextract p7zip-full
  ```
- macOS（[Homebrew](https://brew.sh/)）：
  ```bash
  brew install innoextract p7zip
  ```

**2. 解开 RTP。** 把下载的文件放进一个空文件夹，在该文件夹中打开终端，运行对应引擎的命令：

- **XP**
  ```bash
  innoextract xp_rtp104e.exe
  ```
  把 `app/` 里的所有内容复制到 `ux0:/data/hardrpg/rtp/Standard/`。
- **VX**
  ```bash
  7z x vx_rtp102e.zip
  innoextract RPGVX_RTP/Setup.exe
  ```
  把 `app/` 里的所有内容复制到 `ux0:/data/hardrpg/rtp/RPGVX/`。
- **VX Ace**
  ```bash
  7z x RPGVXAce_RTP.zip
  innoextract RTP100/Setup.exe
  ```
  把 `app/` 里的所有内容复制到 `ux0:/data/hardrpg/rtp/RPGVXAce/`。
- **2000**
  ```bash
  7z x rpg2000_rtp_installer.exe -oRTP2000
  ```
  把 `RTP2000/` 里的所有内容复制到 `ux0:/data/hardrpg/rtp/2000/`。
- **2003**
  ```bash
  7z x rpg2003_rtp_installer.zip
  7z x rpg2003_rtp_installer.exe -oRTP2003
  ```
  把 `RTP2003/` 里的所有内容复制到 `ux0:/data/hardrpg/rtp/2003/`。

</details>

**设置 → RTP 位置** 会显示 HardRPG 找到了哪些 RTP。

<a id="original-game-fonts"></a>
### 游戏原本的字体

很多游戏使用 MS Gothic 等 Windows 字体，却没有附带。这时 HardRPG 会用相似的内置字体
代替（MS Gothic 和 MS Mincho 使用字宽相同的 Kosugi）。文字可以正常阅读，但可能和作者
想要的样子不同。想用原本的字体显示游戏，请自己添加该字体：

1. 先启动任意游戏一次，让 HardRPG 创建 `ux0:/data/hardrpg/fonts/`。
2. 把字体文件复制到该文件夹。Windows 的字体在 `C:\Windows\Fonts`（MS Gothic 和
   MS Mincho 是 `msgothic.ttc` 和 `msmincho.ttc`）。支持 `.ttf`、`.otf`、`.ttc` 和
   `.otc` 文件。
3. 再次启动游戏。

所有按名称（英文或日文）请求该字体的游戏都会使用它。游戏自带 `Fonts` 文件夹中的字体始终优先。

<a id="status"></a>
## 开发状态

> [!NOTE]
> HardRPG 处于测试版（Alpha）。很多游戏运行良好，有些有问题，少数无法启动。请在
> [兼容性列表](../COMPATIBILITY.md)（英文）中查看你的游戏。

当前版本是 **0.7.0 Alpha**。0.7.0 的新内容：

- **RPG Maker MV 和 MZ 游戏（早期测试版）：** 从同一个游戏库启动，支持游戏内菜单、作弊、操作设置、键盘、崩溃救援和快进。可能会有卡顿和加载停顿。试过某个游戏？请[报告](https://github.com/Asukate/mkxp-z-vita/issues/new?template=00-mv-mz-game.yml)，即使运行正常也欢迎：每份报告都能帮助更多游戏运行起来。
- **日文文字：** 带位图的字体不再显示成条纹状文字，游戏自带的 `.ttc` 字体可以加载，字体中没有日文时日文也能显示（[#41](https://github.com/Asukate/mkxp-z-vita/issues/41)）。
- **King Exit 3.0.0j** 和其他使用旧版 Langscore 翻译的游戏可以启动了（[#42](https://github.com/Asukate/mkxp-z-vita/issues/42)）。
- BLACK SOULS II、N.P.C. Dreams 等带 ATB 或多阶段战斗的 VX Ace 游戏，**战斗更流畅**。
- **崩溃后继续** 会显示要返回的那一刻的画面。
- **Exit Fate** 已在 Vita 上从头玩到尾（[#40](https://github.com/Asukate/mkxp-z-vita/issues/40)）。

完整列表：[0.7.0 更新说明](../RELEASE-NOTES-0.7.0.md)（英文）。

旧版本：[0.6.2](../RELEASE-NOTES-0.6.2.md) · [0.6.1](../RELEASE-NOTES-0.6.1.md) · [0.6.0](../RELEASE-NOTES-0.6.0.md) · [0.5.3](../RELEASE-NOTES-0.5.3.md) · [0.5.2](../RELEASE-NOTES-0.5.2.md) ·
[0.5.1](../RELEASE-NOTES-0.5.1.md) · [0.5.0](../RELEASE-NOTES-0.5.0.md) ·
[0.4.9](../RELEASE-NOTES-0.4.9.md) · [0.4.8](../RELEASE-NOTES-0.4.8.md) ·
[0.4.7](../RELEASE-NOTES-0.4.7.md) · [0.4.6](../RELEASE-NOTES-0.4.6.md) ·
[0.4.5](../RELEASE-NOTES-0.4.5.md) · [0.4.0](../RELEASE-NOTES-0.4.0.md) ·
[0.3.1](../RELEASE-NOTES-0.3.1.md) · [0.3.0](../RELEASE-NOTES-0.3.0.md) ·
[0.2.1](../RELEASE-NOTES-0.2.1.md) · [所有版本](https://github.com/Asukate/mkxp-z-vita/releases)

<a id="what-hardrpg-can-do"></a>
## HardRPG 能做什么

**游戏**

- RPG Maker **XP、VX 和 VX Ace** 游戏原生运行（RGSS1、RGSS2 和 RGSS3，使用真正的
  Ruby），包括打包在 `Game.rgssad`、`.rgss2a` 或 `.rgss3a` 档案中的游戏。
- 为 XP、VX 和 VX Ace 游戏的 Steam 版提供本地成就。详见
  [HardRPG 成就](../ACHIEVEMENTS.md)（英文）。
- RPG Maker **2000 和 2003** 游戏在内置的 EasyRPG Player 上运行，从同一个游戏库启动。
- RPG Maker **MV 和 MZ** 游戏（早期测试版）在内置的 V8 JavaScript 与 vitaGL 运行时上
  原生运行，从同一个游戏库启动，支持游戏内菜单、作弊、操作设置、屏幕键盘、崩溃救援、
  快进和音量增强。性能下降、加载停顿和未经测试的插件问题仍然常见。
- RPG Maker **Dante 98 和 Dante 98 II** 游戏（PC-98）在内置的 OpenDT 移植版上直接从
  磁盘镜像原生运行，和其他游戏一样有游戏内菜单、操作设置、画面过滤、快进和游戏时间记录。
- 来自 Steam、itch.io、DLsite 或免费下载的游戏，添加方法都一样：把游戏文件夹原样复制到
  Vita，无需转换或重新打包。
- 部分 **Pokémon Essentials** 同人游戏（Pokémon Uranium、Pokémon Insurgence）可以部分运行。

**游戏库**

- 轮播、网格和列表三种视图，支持搜索、排序、收藏，每个引擎一个标签页。
- 自动在网上查找封面、背景、标志、截图和游戏资料（Steam、DLsite、VNDB、itch.io 等），
  也可以用你自己的图片。
- 选中游戏时会播放该游戏自己的标题音乐。
- 用内置的文件夹浏览器从任意文件夹添加游戏；游戏留在原处。
- 界面语言：English、Español、Português (Brasil)、日本語 和 简体中文。

**操作**

- 每个按键都可以设为 RPG Maker 按键或**任意键盘按键**，为电脑键盘设计的游戏也能在 Vita 上玩。
- **前屏触摸屏和背面触摸板**可当作按键：整个表面、左右两半或四个角。
- **点按行走：** 点按地图上的位置，角色就会走过去。
- **右摇杆：** 与左摇杆相同，或作为鼠标指针，或每个方向设为任意按键或键盘按键。
- **连发按键：** 按住按键即可按你选择的速度连发。
- 为需要输入文字的游戏准备的**屏幕键盘**：游戏中点按屏幕边缘的键盘图标。要求输入名字的
  游戏会自动打开它。
- 设置按游戏分别保存。

**游戏中**

- **游戏内菜单：** 点按屏幕边缘的 ☰ 图标（全屏的 MV/MZ 游戏则是自动隐藏的停靠栏），或
  按住 L + R + Start，不离开游戏就能更改操作、显示、音频和速度。它覆盖在暂停的游戏上，
  占满 16:9 屏幕。键盘图标就在它下方。
- **作弊**（XP、VX、VX Ace、MV、MZ 和 Pokémon Essentials 游戏），在游戏内菜单中：金钱、
  物品、武器和防具、队伍等级和能力值、无敌模式和恢复、赢得或离开战斗、移动速度、传送到
  保存的地点、开关和变量。基础作弊几乎在所有游戏中都能用；修改了 RPG Maker 自身代码的
  游戏可能不支持其中一些。
- **快进**（L + R），最高为游戏速度的两倍。
- **音量增强** 最高 400%，适合声音小的游戏。
- 显示选项：宽高比、缩放、锐利或平滑过滤，以及图像质量（只占一半内存的 16 位图像，或 32 位）。
- **FPS 与性能显示**（帧时间、CPU、内存、电量）。

**安全**

- **崩溃救援：** 游戏停止后再次启动，可以从上次切换地图或战斗处继续。你自己的存档绝不会被改动。
- **离开与继续：** 开启崩溃救援时，离开游戏会记住你的位置，下次继续。
- **存档备份：** 游戏覆盖的每个存档都会保存在游戏文件夹之外（默认每个存档 5 个版本），
  可以在游戏的存档页面恢复，即使游戏已从游戏库移除。
- **安全存档：** 因崩溃或断电而中断的存档会保留旧存档，而不是变成损坏的文件。
- 可以阅读和导出的错误报告，方便附在错误报告中提交。
- 缺少的 Windows 字体会用相近的内置字体代替，也可以用你自己的字体。

<a id="using-hardrpg"></a>
## 使用 HardRPG

确认键和返回键（圆圈键和叉键）默认跟随 Vita 的系统设置。

| 按键 | 在游戏库中 |
| --- | --- |
| 左 / 右 | 在游戏间移动 |
| 确认 | 显示游戏资料；再按一次开始游戏 |
| 返回 | 返回 |
| 三角键 | 选项：收藏、图片、游戏设置、重命名 |
| 方块键 | 显示或隐藏资料 |
| 下（在资料页） | 截图；按确认键全屏显示一张 |
| 上 | 工具栏：视图（轮播、网格或列表）、引擎标签页、搜索、排序和筛选 |
| L / R | 只显示一个引擎（XP、VX、Ace、2000/2003、MV、MZ、Dante 98） |
| Select | 按名称搜索 |
| Start | 打开文件夹浏览器 |
| 触摸 | 拖动滚动，点按选择，再点按开始游戏 |

| 按键 | 在游戏中 |
| --- | --- |
| **L + R + Start**（按住），或点按屏幕边缘的 ☰ | 游戏内菜单：操作、显示、音频、速度、作弊、返回游戏库 |
| **L + R** | 开关快进 |
| **L + R + Select**（按住） | 返回游戏库；开启崩溃救援时，**从离开处继续** 会回到那一刻 |

游戏内菜单也可以从屏幕空白边缘的小图标打开（全屏的 MV/MZ 游戏则是可拖动、自动隐藏的
边缘停靠栏）。打开时游戏暂停，更改立即生效。MV 和 MZ 游戏与 XP、VX 和 VX Ace 游戏共用
同样的游戏内菜单、屏幕键盘、作弊、自定义操作、崩溃救援和组合键。RPG Maker 2000/2003
游戏（EasyRPG）中，L + R + Select 返回游戏库；EasyRPG 自己的菜单在 Start 上。Dante 98
游戏与 XP、VX 和 VX Ace 游戏有相同的游戏内菜单和按键（崩溃救援除外）。

<a id="per-game-settings-and-controls"></a>
## 每个游戏的设置与操作

选中一个游戏，按 **三角键**，然后选择 **游戏设置**：

- **操作：** 在 Vita 的图上重新分配该游戏的操作（见下文）。
- **显示：** 宽高比、缩放、过滤和图像质量。
- **音频与 MIDI：** 音量增强（最高 400%，适合像 Hylics 这样 Vita 音量开到最大仍然很小的
  游戏）、声音、MIDI 混响和合唱。
- **性能与速度：** 游戏中显示（FPS、帧时间，或包含 CPU、内存和电量的完整数据）、快进、
  崩溃救援和存档备份。
- **存档：** 每个存档的所有备份版本，附带地图、队首角色、等级和游戏时间；可以恢复其中一个
  （被替换的存档也会保留）、立即备份，或找回游戏中丢失的存档。
- **重命名**、**游戏资料** 和 **开始游戏**。
- **从游戏库移除：** 把游戏从列表中移除，然后询问是否也删除它的文件（ZIP 游戏还包括解压的
  副本）。除非你选择“是”，否则答案是“否”。
- **删除 ZIP，保留游戏：** 对于以前的 HardRPG 已经解压过的 ZIP 游戏，释放 ZIP 占用的空间；
  游戏继续从解压的副本运行。

在 **操作** 中，Vita 的每个按键，以及触摸屏和背面触摸板的各个部分，都可以设为 RPG Maker
按键或**任意键盘按键**。这样为电脑键盘设计的游戏也能玩。

- **按键：** 在图上选择一个按键，按确认键，然后选择 RPG Maker 按键或屏幕键盘上的按键。
- **触摸屏和背面触摸板：** 把整个表面当作一个按键，或分成左右两半或四个角，在 Vita 的
  正面和背面图上显示。游戏画面上不会显示任何东西。
- **点按行走：** 点按地图上的位置，角色就会走过去。
- **右摇杆：** 默认与左摇杆相同；也可以设为鼠标指针、关闭，或每个方向设为任意按键或键盘按键。
- **连发：** 在按键的按键列表中按方块键即可为它开启连发；速度在“操作”中设置。
- **测试输入** 可以在游戏前查看每个按键和触摸的作用。

同样的操作、显示、音量增强和速度设置也在游戏内菜单（**L + R + Start**）中，可以边玩边调整。

*例如：LISA 用 W、A、S 和 D 来打连招。把背面触摸板设为“四个角”，给每个角分配其中一个按键。*

详细内容：[操作指南](../vita-controls.md)（英文）。

<a id="artwork-game-info-and-title-music"></a>
## 图片、游戏资料与标题音乐

HardRPG 打开并联网时，会在后台为每个新游戏自动查找封面、背景、标志、截图和资料（年份、
开发者、简介）。来源：Steam、DLsite、VNDB 和 itch.io 可以直接使用；SteamGridDB、IGDB
和 RAWG 需要免费的密钥，在 **设置 → 游戏资料与图片** 中添加，也可以在那里关闭自动查找。
没有任何来源认识的游戏，会使用它自己的标题画面。

**三角键 → 更改图片和资料** 会重新查找游戏，并让你从各来源找到的结果中挑选封面、背景和标志。

**使用你自己的图片和音乐：** 放到 `ux0:/data/hardrpg/art/<游戏名>/`（游戏的名称，或其文件夹
或 ZIP 的名称）。它们会代替下载的图片使用：

| 文件 | 用途 |
| --- | --- |
| `cover.png` 或 `.jpg` | 游戏库中的封面 |
| `hero.png` 或 `.jpg` | 封面后面的背景 |
| `logo.png` | 资料页上的标题标志 |
| `shot1.png` … `shot4.png` | 截图 |
| `theme.ogg`、`.mp3` 或 `.wav` | 标题音乐 |

否则，标题音乐来自游戏本身：也就是标题画面播放的曲子，不会从网上下载。音量和开关在
**设置 → 声音** 中。

<a id="compatibility"></a>
## 兼容性

HardRPG 可以运行 RPG Maker XP、VX、VX Ace、2000、2003、Dante 98，以及（早期测试版的）
MV 和 MZ 游戏。有些游戏会因脚本错误停止，要求很高的游戏可能会变慢。

**帧率：** 每个 RPG Maker 版本都有自己的速度上限。XP 游戏最高 **40 fps**，所以 40 fps
就是 XP 游戏的全速；少数游戏自己设定上限（Pokémon Uranium 最高 50）。VX、VX Ace、2000、
2003、MV 和 MZ 游戏的目标是最高 **60 fps**（要求高的 MV 和 MZ 游戏在 Vita 上经常低于
60 fps，或在加载大型地图和素材时短暂停顿）。Dante 98 游戏以 PC-98 的 **56 fps** 运行。

**能在 Vita 上玩……吗？** 在真实 PS Vita 上测试过的热门游戏：

| 游戏 | 引擎 | 在 HardRPG 上 |
| --- | --- | --- |
| To the Moon | XP | ✅ 可以（部分区域卡顿） |
| Finding Paradise（Steam） | XP | ✅ 可以，35–40 fps |
| LISA: The Painful、LISA: The Joyful | VX Ace | ✅ 可以 |
| Ao Oni（青鬼） | XP | ✅ 可以，已从头玩到尾 |
| Ao Oni R | VX Ace | ✅ 可以 |
| The Witch's House（魔女之家，原版） | VX | ✅ 可以 |
| Hylics | VX Ace | ✅ 可以（部分区域较慢） |
| BLACK SOULS、BLACK SOULS II | VX Ace | ✅ 可以 |
| Hello Charlotte EP1、EP2、EP3 | VX Ace | ✅ 可以，全部从头玩到尾 |
| Pocket Mirror（2016 年原版） | VX Ace | 🟡 能玩，后期未测试 |
| Mogeko Castle（英文版） | VX Ace | ✅ 可以 |
| FNaF b Final Mix | VX Ace | ✅ 可以 |
| The Endless Empty | VX Ace | ✅ 可以 |
| Red Hood's Woods | VX Ace | ✅ 可以 |
| Shin Megami Tensei VX: The Genesis | VX | ✅ 可以 |
| N.P.C. Dreams | VX Ace | ✅ 可以 |
| Exit Fate | XP | ✅ 可以，已从头玩到尾 |
| The Music Box（Mario） | XP | 🟡 能玩，后期未测试 |
| OFF、Ib、Yume Nikki（梦日记）、Flow | 2000/2003 | ✅ 可以，通过内置的 EasyRPG Player |
| Peret em Heru: For the Prisoners | Dante 98 | ✅ 可以，原生运行（OpenDT） |
| Corpse Party（1996 年 PC-98 原版） | Dante 98 | 🟡 全速运行，声音和存档正常，后期未测试 |
| Pokémon Uranium、Pokémon Insurgence | XP（Pokémon Essentials） | 🟡 能玩，流程未测试 |
| Pokémon Infinite Fusion | XP（Pokémon Essentials） | ⛔ 不行：需要的内存超过 Vita 能给游戏的 |
| Fear & Hunger | MV | 🟡 能玩（早期测试版；繁重区域和战斗中卡顿，后期未测试） |
| Fear & Hunger 2: Termina | MV | 🟡 能玩（早期测试版；加载慢，热闹的地图掉帧，后期未测试） |
| The Coffin of Andy and Leyley | MV | 🟡 能玩（早期测试版；偶尔停顿，后期未测试） |
| Felvidek | MV | 🟡 能玩（早期测试版；影片和地图正常，后期未测试） |
| Trench Face | MV | 🟡 能玩（早期测试版；切换地图时短暂停顿，后期未测试） |
| Look Outside | MZ | 🟡 能玩（早期测试版；后期未测试） |
| Saihate Station（最果站） | MZ | 🟡 能玩（早期测试版；繁重场景掉帧，后期未测试） |

不在列表中的游戏只是还没有测试。大多数 XP、VX、VX Ace、2000 和 2003 游戏都能启动，不妨
试试。完整的[兼容性列表](../COMPATIBILITY.md)有每个游戏的说明。玩过不在列表中的游戏？
即使运行正常，也请[告诉我们](../COMPATIBILITY.md#tested-a-game)。

> [!NOTE]
> **RPG Maker MV 和 MZ 支持处于早期测试阶段。** 测试过的游戏可以启动和游玩，但还没有一个
> 从头玩到尾，掉帧、加载停顿、内存限制和插件不兼容仍然常见。非常欢迎 MV/MZ 测试的报告和存档。

> [!NOTE]
> **Pokémon Essentials 游戏** 是新加入的，只有部分支持：Pokémon Uranium 和 Pokémon
> Insurgence 可以玩，但部分地图和战斗低于游戏自身的速度上限；Pokémon Infinite Fusion
> 无法启动。其他 Essentials 同人游戏尚未测试。

<a id="something-went-wrong"></a>
## 出了问题？

游戏因错误停止时，回到游戏库后 HardRPG 会显示该错误。之后可以在 **设置 → 游戏错误记录**
中再次查看，按 **方块键** 导出为文件。

开启 **崩溃救援** 时（XP、VX、VX Ace、MV 和 MZ 游戏默认开启），再次启动游戏会询问是否从
上次切换地图或战斗开始处继续。这份副本保存在 `ux0:/data/hardrpg/rescue/`，绝不会替换你的存档。

要报告问题，请[提交 issue](https://github.com/Asukate/mkxp-z-vita/issues)，并附上：

- 游戏的名称和版本（以及获取途径，例如 Steam），
- 问题发生时你在做什么，
- 导出的错误报告（如果有）。

**可选，但非常有帮助：附上你的存档。** 很多问题只在某个地方、某些剧情事件之后或持有某些
物品时才会出现。有了问题发生前的存档，几分钟就能重现，而不用重新玩到同一个地方。

### 存档在哪里

| 游戏 | 存档位置 |
| --- | --- |
| `games/` 中的 XP、VX 或 VX Ace 游戏文件夹 | 游戏自己的文件夹内，通常是 `Save01.rxdata`、`Save01.rvdata` 或 `Save01.rvdata2` |
| 以前的 HardRPG 解压过的 ZIP 游戏 | `ux0:/data/hardrpg/cache/` 中解压的副本内 |
| RPG Maker MV 或 MZ 游戏 | 游戏的 `save/` 文件夹内（MV 桌面版为 `www/save/`），通常是 `file1.rpgsave`（MV）或 `file0.rmmzsave`（MZ） |
| RPG Maker 2000/2003 游戏 | `ux0:/data/hardrpg/saves/easyrpg/`（文件名为 `Save01.lsd` 等） |
| Dante 98 游戏 | `ux0:/data/hardrpg/saves/opendt/`，每个游戏一个文件夹（磁盘镜像不会被改动） |

有些游戏会存到自己的文件夹里；如果找不到，请在报告中说明。每个存档的旧版本（存档备份）在
`ux0:/data/hardrpg/save-backups/` 中，每个游戏一个文件夹。

### 已知问题

- 大型游戏第一次启动可能需要一些时间。
- 新版 HardRPG 第一次启动某个游戏时，会花几秒准备图形（“仅一次”）。
- 标题音乐是 MIDI 的游戏，在游戏库中没有音乐。

<a id="faq"></a>
## 常见问题

**PS Vita 能玩 RPG Maker 游戏吗？**
能，需要自制软件环境（HENkaku 或 Ensō）。HardRPG 可以运行 RPG Maker XP、VX、VX Ace、
2000、2003、Dante 98，以及（早期测试版的）MV 和 MZ 游戏。见[安装](#install)。

**能在 Vita 上玩 RPG Maker XP、VX 或 VX Ace 游戏吗？**
能。HardRPG 像电脑版一样，用真正的 Ruby 解释器原生运行它们。打包在 `Game.rgssad`、
`.rgss2a` 或 `.rgss3a` 档案中的游戏也能运行。

**能在 Vita 上玩 To the Moon、LISA、青鬼、Hylics、BLACK SOULS 或魔女之家吗？**
能，它们都可以在 HardRPG 上运行。见[热门游戏表](#compatibility)。

**Fear & Hunger、Look Outside、OMORI 等 RPG Maker MV 和 MZ 游戏呢？**
从 0.7.0 起，MV 和 MZ 支持以 **早期测试版** 提供。HardRPG 在内置的 V8 JavaScript 与
vitaGL 运行时上原生运行 MV 和 MZ 游戏。已有多款游戏可以启动和游玩（包括 Fear & Hunger、
Fear & Hunger 2: Termina、The Coffin of Andy and Leyley、Felvidek、Trench Face、Look
Outside 和 Saihate Station），但还没有一款从头玩到尾，掉帧、加载停顿和插件问题仍然常见。
其他游戏（例如 OMORI）尚未在真机上验证。请查看[兼容性列表](../COMPATIBILITY.md)，并报告
你的游戏运行情况。

**这和 mkxp-vita 是一样的吗？**
不是。mkxp-vita 是 mkxp 较旧的 Vita 分支，没有发布版本。HardRPG 是 mkxp-z（mkxp 仍在
维护的继任者）的 Vita 移植版，会定期发布可以安装的版本。

**和 Vita 版 EasyRPG Player 有什么不同？**
EasyRPG Player 只能运行 RPG Maker 2000 和 2003 游戏。HardRPG 内置了 EasyRPG Player 来
运行这些游戏，另外还支持 XP、VX、VX Ace、Dante 98 和测试版的 MV/MZ 游戏，全部在一个带
封面的游戏库中，并有每个游戏的操作设置、崩溃救援和游戏内菜单。你的 2000 和 2003 游戏可以
继续放在 EasyRPG 的文件夹里：用文件夹浏览器添加即可。

**能在 Vita 上玩我在 Steam 上买的 RPG Maker 游戏吗？**
如果游戏是用 RPG Maker XP、VX、VX Ace、2000、2003、MV 或 MZ 制作的，就能（MV 和 MZ 处于
早期测试阶段）。把它的文件夹从 Steam 安装目录（`steamapps/common/<游戏>`）复制到
`ux0:/data/hardrpg/games/`。复制里面有 `Game.ini`、`RPG_RT.ini` 或 `index.html` / `www/`
的那个文件夹。

**我的游戏是用哪个 RPG Maker 做的？**
看游戏文件夹：`Game.rgssad` 或 `Data/*.rxdata` 是 XP，`.rvdata` 是 VX，`.rvdata2` 或
`Game.rgss3a` 是 VX Ace，`RPG_RT.ldb` 是 2000/2003，`PLAYER.DAT` 或 PC-98 磁盘镜像
（`.hdi`、`.fdi`）是 Dante 98，`js/rpg_core.js`（在根目录或 `www/` 内）是 MV，
`js/rmmz_core.js` 是 MZ。在 HardRPG 的游戏库中，**L / R** 可以一次只显示一个引擎。

**在哪里下载 HardRPG，怎么更新？**
从 VitaDB Downloader、NeoVitaDB Downloader、VitaForge 或 GitHub Releases 获取（见
[安装](#install)）。这三个 Vita 商店会显示并安装更新。从 GitHub 更新时，把新的 VPK
覆盖安装到旧版上。

**更新 HardRPG 会删除我的游戏或存档吗？**
不会。游戏文件夹、存档和设置都会保留。

**HardRPG 自带游戏吗？**
不带。请把你拥有的游戏复制到 Vita（见[添加游戏](#add-your-games)）。

**游戏提示找不到 RTP，怎么办？**
按照 [RTP](#rtp-only-if-a-game-needs-it) 中的方法，为该 RPG Maker 版本安装一次 RTP。之后
所有需要它的游戏都能找到。RPG Maker MV 和 MZ 游戏不使用 RTP。

**我的游戏是 ZIP 格式。**
先在电脑上解压，再把文件夹复制到 `games/`。HardRPG 会列出 ZIP 游戏但不会解压，因为在 Vita
上要花几分钟。

**我的游戏在别的文件夹里。**
在游戏库中按 **Start**，进入该文件夹，按 **方块键**。游戏会留在原处。

**游戏无法启动或提示缺少文件，但文件夹看起来没问题。**
可能是文件夹太深了。Vita 无法打开距 `ux0:` 超过大约 10 层文件夹的文件。请把游戏文件夹
直接移到 `games/` 下（见[添加游戏](#add-your-games)）。

**能用触摸屏吗？**
能。点按行走会让角色走到你点按的位置，触摸屏和背面触摸板还可以当作按键或键盘按键。在
**三角键 → 游戏设置 → 操作** 中开启。

**有作弊功能吗？**
有。打开游戏内菜单（**L + R + Start**，或点按屏幕边缘的 ☰），选择 **作弊**：金钱、物品、
武器和防具、队伍等级、经验和能力值、无敌模式、恢复、赢得或离开战斗、移动速度、传送、开关
和变量。适用于 XP、VX、VX Ace、MV、MZ 和 Pokémon Essentials 游戏。基础功能几乎在所有游戏
中都能用；修改了 RPG Maker 自身代码的游戏可能不支持其中一些，这时 HardRPG 会提示，而不会
做任何更改。确认之前什么都不会变，在游戏中存档后，作弊得到的东西会保留下来。

**不小心覆盖了存档，能找回来吗？**
能，用存档备份（XP、VX、VX Ace、2000 和 2003 游戏默认开启；MV 和 MZ 的存档备份尚未加入，
但崩溃救援可以用）。每当支持的游戏替换一个存档，HardRPG 都会把旧存档保存在游戏文件夹之外。
选中游戏，按 **三角键 → 游戏设置 → 存档**，选择存档和要恢复的版本。被替换的存档也会作为
备份保留，所以可以再换回来。已移除游戏的备份在 **设置 → 存档备份** 中；重新添加游戏，它的
存档就会回来。

**能玩 PC-98 的 RPG Maker（Dante 98）游戏吗？**
能。Dante 98 和 Dante 98 II 游戏在 HardRPG 内置的 OpenDT 移植版上原生运行，以 PC-98 的
全速运行，声音和存档都正常。把游戏的磁盘镜像（`.hdi`、`.fdi`、`.d88` 等）放进 `games/`
中单独的文件夹即可，无需解压。其他 PC-98 磁盘在内置的 NP2kai 上运行。见[添加游戏](#add-your-games)。

**能用右摇杆或连发吗？**
能。在 **操作** 中，右摇杆默认与左摇杆相同，也可以作为鼠标指针，或每个方向设为任意按键或
键盘按键。任何按键都可以设为按住时连发的连发按键。

**文字显示成方框、重叠或被截断。**
游戏可能需要一个它没有附带的 Windows 字体。见[游戏原本的字体](#original-game-fonts)，使用
你自己的字体。

**游戏需要键盘按键，或者要我输入名字。**
在 **操作** 中把任意键盘按键分配给 Vita 的按键（[每个游戏的设置](#per-game-settings-and-controls)）。
要输入文字，点按屏幕左侧边缘的键盘按钮；要求输入文字的游戏会自动打开它。

**游戏声音太小。**
在游戏的音频设置或游戏内菜单中调高 **音量增强**（最高 400%）。

**游戏很慢。**
请查看[兼容性列表](../COMPATIBILITY.md)：已知有些游戏会低于 60 fps。尤其是 MV 和 MZ 游戏
对 Vita 的 CPU 和内存负担更大，加载大型地图、脚本或图片时可能掉帧或短暂停顿。更新后第一次
启动会花几秒准备图形。慢的场景可以按 **L + R** 开启快进。

**游戏崩溃了，进度丢了吗？**
通常不会。开启崩溃救援时，再次启动游戏可以从上次切换地图或战斗处继续。被崩溃中断的存档会
保留旧存档。请[报告问题](#something-went-wrong)，如果可以请附上存档。

<a id="screenshots"></a>
## 截图

MV 和 MZ 游戏（测试版），摄于运行 HardRPG 0.7.0 的 PS Vita：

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

启动器，摄于运行 HardRPG 0.7.0 的 PS Vita：

<table>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-home.png"><img src="../images/screenshots/launcher-home.png" width="420" alt="The HardRPG library on PS Vita"></a><br>
      <sub>游戏库</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-details.png"><img src="../images/screenshots/launcher-details.png" width="420" alt="A game's details page in HardRPG"></a><br>
      <sub>游戏资料页和截图</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-mv-tab.png"><img src="../images/screenshots/launcher-mv-tab.png" width="420" alt="The MV tab of the HardRPG library"></a><br>
      <sub>每个引擎一个标签页，包括 MV 和 MZ</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-filter.png"><img src="../images/screenshots/launcher-filter.png" width="420" alt="The filter panel in HardRPG"></a><br>
      <sub>排序和筛选游戏库</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-options.png"><img src="../images/screenshots/launcher-options.png" width="420" alt="The options menu of a game in HardRPG"></a><br>
      <sub>游戏的选项</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-game-settings.png"><img src="../images/screenshots/launcher-game-settings.png" width="420" alt="Per-game settings in HardRPG"></a><br>
      <sub>每个游戏的设置</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-controls.png"><img src="../images/screenshots/launcher-controls.png" width="420" alt="The controls map in HardRPG"></a><br>
      <sub>在 Vita 的图上设置操作</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-resume.png"><img src="../images/screenshots/launcher-resume.png" width="420" alt="The Resume screen in HardRPG"></a><br>
      <sub>即使崩溃后，也能从离开处继续</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-settings.png"><img src="../images/screenshots/launcher-settings.png" width="420" alt="HardRPG settings"></a><br>
      <sub>设置</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-whats-new.png"><img src="../images/screenshots/launcher-whats-new.png" width="420" alt="The What's new screen in HardRPG 0.7.0"></a><br>
      <sub>更新后显示一次的新功能介绍</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/in-game-keyboard.png"><img src="../images/screenshots/in-game-keyboard.png" width="420" alt="The in-game keyboard over Ao Oni R"></a><br>
      <sub>为需要输入文字的游戏准备的屏幕键盘</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-about.png"><img src="../images/screenshots/launcher-about.png" width="420" alt="The About page in HardRPG"></a><br>
      <sub>更新说明</sub>
    </td>
  </tr>
</table>

更多游戏，摄于运行 HardRPG 0.3.0 的 PS Vita：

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
## 编译

开发者请看：[编译指南](../BUILDING.md)（英文）介绍了 VitaSDK 容器、依赖和 VPK 打包。
[桌面启动器预览](../LAUNCHER-PREVIEW.md)（英文）可以在电脑上运行启动器，方便快速调整界面。

| 目录 | 用途 |
| --- | --- |
| `src/`、`binding/`、`shader/`、`assets/` | 引擎、Ruby 绑定、渲染器和内置资源 |
| `backends/` | 用于 RPG Maker 2000/2003 的 EasyRPG Player 集成；OpenDT（Dante 98）和 NP2kai（PC-98）运行时；MV/MZ 运行时（`backends/mvmz/`） |
| `launcher/` | 安装包默认设置、加载到游戏中的脚本、LiveArea 素材 |
| `deps/` | 固定版本的依赖及其补丁 |
| `scripts/`、`ci/` | 编译、打包、验证和 CI |
| `docs/` | 指南、兼容性列表和 README 图片 |

<a id="support-hardrpg"></a>
## 支持 HardRPG

HardRPG 免费，由一个人开发。每个修复、提速和新引擎，每个版本都需要许多小时的工作。
点星能让更多 PS Vita 玩家发现它，而且不花一分钱。赞助，哪怕每月很少，也能支付把更多游戏和
引擎带到 Vita 所需的时间和工具。

<table>
<tr>
<td align="center" width="50%"><a href="https://github.com/Asukate/mkxp-z-vita"><img src="../images/how-to-star.gif" alt="Star"></a><br><b>点星：</b>在项目页面右上角按 <b>Star</b>。</td>
<td align="center" width="50%"><a href="https://github.com/sponsors/Asukate"><img src="../images/how-to-sponsor.gif" alt="Sponsor"></a><br><b>赞助：</b><a href="https://github.com/sponsors/Asukate">github.com/sponsors/Asukate</a>，按月或一次性，金额自选。</td>
</tr>
</table>

在 Vita 上，这两个链接是二维码：打开启动器右上角的信息页 (i)，然后按 △。

<a id="credits-and-licenses"></a>
## 致谢与许可

HardRPG 由 [Asukate](https://github.com/Asukate) 开发。
基于 [mkxp-z](https://github.com/mkxp-z/mkxp-z) 和 Ancurio 的原版 mkxp，并使用了
[EasyRPG Player](https://easyrpg.org/)、用于 Dante 98 游戏的 [OpenDT](https://github.com/MaxSignal/OpenDT)、
[NP2kai](https://github.com/libretro/NP2kai)、用于 MV/MZ 运行时的 [V8](https://v8.dev/)、
[VitaSDK](https://vitasdk.org/)、Rinnegatamante 的 [vitaGL](https://github.com/Rinnegatamante/vitaGL)
和 [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK)、Ruby，以及
[第三方声明](../../THIRD-PARTY-NOTICES.md) 中列出的其他库。

引擎保持 GPL-2.0-or-later 许可；采用 GPL v3 及其他条款的组件保留各自的声明和许可文本。
见 [COPYING](../../COPYING) 和 [LICENSES/](../../LICENSES/)。游戏版权归各自所有者。

页首插图：[Tokyoship, Wikimedia Commons](https://commons.wikimedia.org/wiki/File:PlayStation_Vita_illustration.svg)，
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)，在屏幕上加入游戏画面后修改。
