# mkxp-z-vita · HardRPG

<p align="center"><a href="../../README.md">English</a> | <b>日本語</b> | <a href="README.es.md">Español</a> | <a href="README.pt-BR.md">Português (Brasil)</a> | <a href="README.zh-Hans.md">简体中文</a></p>

<p align="center">
  <img src="../images/readme-header.gif" width="900" alt="PS Vita で動く HardRPG：ランチャー、Fear &amp; Hunger 2: Termina、Look Outside、The Coffin of Andy and Leyley などの MV / MZ ゲーム、To the Moon、LISA、Hylics など">
</p>

<p align="center"><b>RPGツクールのゲームを PS Vita で遊ぼう</b><br>XP · VX · VX Ace · 2000 · 2003 · Dante 98 · MV / MZ（アルファ）</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-PS%20Vita-0070d1?style=for-the-badge" alt="Platform: PS Vita">
  <a href="#status"><img src="https://img.shields.io/badge/Status-Alpha-orange?style=for-the-badge" alt="Status: Alpha"></a>
  <a href="../COMPATIBILITY.md"><img src="https://img.shields.io/badge/RPG%20Maker-XP%20%2F%20VX%20%2F%20Ace%20%2F%202000%20%2F%202003%20%2F%20Dante%2098%20%2F%20MV%20%2F%20MZ-5865f2?style=for-the-badge" alt="RPG Maker: XP, VX, VX Ace, 2000, 2003, Dante 98, MV, MZ"></a>
  <a href="https://github.com/Asukate/mkxp-z-vita/stargazers"><img src="https://img.shields.io/github/stars/Asukate/mkxp-z-vita?style=for-the-badge&logo=github&label=Star%20HardRPG&color=f5c542" alt="Star HardRPG on GitHub"></a>
</p>

<p align="center"><a href="#install">インストール</a> · <a href="#add-your-games">ゲームの追加</a> · <a href="#what-hardrpg-can-do">機能</a> · <a href="#using-hardrpg">使い方</a> · <a href="#per-game-settings-and-controls">操作設定</a> · <a href="#artwork-game-info-and-title-music">画像と情報</a> · <a href="#compatibility">動作状況</a> · <a href="#something-went-wrong">困ったとき</a> · <a href="#faq">よくある質問</a> · <a href="#building">ビルド</a> · <a href="#support-hardrpg">支援</a></p>

> [!NOTE]
> これは英語版 [README](../../README.md) の日本語訳です。内容に違いがある場合は、英語版が最新です。

**HardRPG** は、RPGツクール XP、VX、VX Ace、2000、2003、Dante 98、MV、MZ
のゲームを PS Vita で遊べるようにするアプリです（MV と MZ は初期アルファ版）。
ゲームを Vita にコピーするだけで、カバー画像つきのライブラリから起動できます。

- XP、VX、VX Ace のゲームは、このリポジトリで Vita 向けに移植した
  [mkxp-z](https://github.com/mkxp-z/mkxp-z)（mkxp-z-vita）でネイティブに動きます。
- 2000 と 2003 のゲームは、内蔵の [EasyRPG Player](https://easyrpg.org/) で動きます。
- Dante 98 と Dante 98 II（PC-98 用のRPGツクール）のゲームは、内蔵の
  [OpenDT](https://github.com/MaxSignal/OpenDT) 移植版でネイティブに動きます。
- MV と MZ のゲームは、[V8](https://v8.dev/) をベースにした内蔵の JavaScript
  ランタイムで動きます。

HENkaku または Ensō を導入した Vita なら、どの機種でも使える無料のオープンソース自作ソフトです。

> [!TIP]
> **HardRPG は無料で、一人で開発しています。** スターはより多くのプレイヤーに見つけて
> もらう助けになります。[スポンサー](https://github.com/sponsors/Asukate)（毎月または 1 回）は、
> Vita にもっと多くのゲームとエンジンを届けるための時間とツールを支えます。
> [スターとスポンサーの方法](#support-hardrpg)

<a id="install"></a>
## インストール

自作ソフトが動く Vita が必要です。HardRPG は次のどこからでも入手できます。

| 入手先 | 方法 |
| --- | --- |
| [GitHub Releases](https://github.com/Asukate/mkxp-z-vita/releases/latest) | `.vpk` をダウンロードして Vita にコピーし、[VitaShell](https://github.com/TheOfficialFloW/VitaShell) でインストールします。 |
| [VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader) | Vita 上で **HardRPG** を検索してインストールします。 |
| [NeoVitaDB Downloader](https://github.com/robin994/NeoVitaDB-Downloader) | Vita 上で **HardRPG** を検索してインストールします。 |
| [VitaForge](https://github.com/josephinoo/vitaForge) | Vita 上で **HardRPG** を検索してインストールします。 |

インストールしたら、一度 **HardRPG** を起動してください。`ux0:/data/hardrpg/` に必要なフォルダが作られます。

**アップデート:** VitaDB Downloader、NeoVitaDB Downloader、VitaForge は、新しい
HardRPG が出るとお知らせしてインストールまでしてくれます（GitHub での公開から表示
されるまで数時間以上かかることがあります）。GitHub から入れる場合は、新しい `.vpk`
をそのまま上書きインストールしてください。どちらの方法でも、ゲーム、セーブ、設定は消えません。

<details>
<summary>起動してすぐ終了する／黒い画面のままになる</summary>

HardRPG には、ソニーのシェーダーコンパイラ `libshacccg.suprx` が `ur0:/data/` に
必要です。これは本体ごとに一度だけ行う準備です。いちばん簡単なのは
[VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader#changelog)
を使う方法で、自動で入れてくれます。[こちらの手順](https://github.com/Rinnegatamante/vitaGL#prerequisites)
でも導入できます。

</details>

<a id="add-your-games"></a>
## ゲームの追加

> [!IMPORTANT]
> ゲームは付属していません。ご自身が持っているゲームを使ってください。

各ゲームのフォルダを `ux0:/data/hardrpg/games/` にコピーします。
フォルダの中身は配布されたときのままにしてください。`Game.ini`（XP、VX、VX Ace）、
`RPG_RT.ini`（2000/2003）、または `index.html` / `www/`（MV、MZ）が入っているフォルダごとコピーします。

**MV と MZ のゲーム**には RTP は不要です。`www/` があるフォルダ（デスクトップ版 MV）
か、`js/rpg_core.js` / `js/rmmz_core.js` があるフォルダ（Web 版 MV と MZ）をコピー
してください。Electron の `app.asar` にまとめられているゲームは、先に中身を展開して
`index.html` と `js/` がフォルダ内に見える状態にしてください。
例：`ux0:/data/hardrpg/games/Fear & Hunger/www/`（MV）、
`ux0:/data/hardrpg/games/Look Outside/index.html`（MZ）。MV 用・MZ 用のサブフォルダ
を作る必要はありません。ライブラリが自動で MV タブと MZ タブに振り分けます。

**Dante 98 のゲーム**は、PC-98 のディスクイメージ（`.hdi`、`.nhd`、`.fdi`、`.d88`
など）か、ゲーム本体のファイル（`PLAYER.DAT` と `DAT_` ファイル）の形で配布されています。
1 本ずつ `games/` 内に専用のフォルダを作って入れてください。ディスクイメージだけでも、
付属の Neko Project 用 `.ini` と一緒でも構いません。展開は不要です。

```text
ux0:/data/hardrpg/
├── games/
│   ├── My Game/          ← ゲームのフォルダ（配布されたまま）
│   └── Another Game/
├── fonts/                ← 任意：ゲームが使うフォント（下記参照）
└── rtp/                  ← ゲームが RTP を求める場合のみ
    ├── Standard/         RPGツクール XP
    ├── RPGVX/            RPGツクール VX
    ├── RPGVXAce/         RPGツクール VX Ace
    ├── 2000/             RPGツクール 2000
    └── 2003/             RPGツクール 2003
```

> [!WARNING]
> **フォルダは深くしすぎないでください。** Vita では、`ux0:` から数えて約 10 階層より
> 深いフォルダにあるファイルを開けません。`ux0:/data/hardrpg/games/My Game/` の時点で
> すでに 4 階層なので、ゲームの中で使えるのは残り約 5 階層です。ゲームのフォルダは
> `games/` の直下に置き、`games/ホラー/My Game/My Game/` のように余分なフォルダで
> 包まないでください。中のフォルダがとても深いゲームは、起動しないことがあります。

**別の場所にあるゲームを使いたいとき:** ライブラリで **START** を押すとフォルダブラウザが
開きます。目的のフォルダに移動して **□** を押すと、その中のゲームが追加されます。
ゲームは元の場所に置いたままで構いません（このときも上の階層の制限は同じです）。

**ZIP で配布されたゲーム:** 先に PC か、Vita の VitaShell で展開し、そのフォルダを
`games/` に入れてください。HardRPG は ZIP のゲームを一覧に表示しますが、展開はしません。
Vita で展開すると、小さなゲームでも数分かかるためです。以前の HardRPG で展開済みの
ZIP ゲームは、そのまま遊べます。

詳しくは [ライブラリと設定](../../launcher/README.md)（英語）をご覧ください。

<a id="rtp-only-if-a-game-needs-it"></a>
### RTP（必要なゲームのみ）

ゲームによっては、RPGツクール標準の画像や音楽を同梱せず、エンジンごとの **RTP**
（ランタイムパッケージ）が別途インストールされていることを前提にしています。
「ファイルが見つからない」と表示されたら、そのエンジンの RTP を公式サイトから入手してください。

| エンジン | 公式ダウンロード | コピー先 |
| --- | --- | --- |
| RPGツクール XP | [xp_rtp104e.exe](https://assets.rpgmakerweb.com/xp_rtp104e.exe) | `rtp/Standard/` |
| RPGツクール VX | [vx_rtp102e.zip](https://assets.rpgmakerweb.com/vx_rtp102e.zip) | `rtp/RPGVX/` |
| RPGツクール VX Ace | [RPGVXAce_RTP.zip](https://assets.rpgmakerweb.com/RPGVXAce_RTP.zip) | `rtp/RPGVXAce/` |
| RPGツクール 2000 | [rpg2000_rtp_installer.exe](https://assets.rpgmakerweb.com/rpg2000_rtp_installer.exe) | `rtp/2000/` |
| RPGツクール 2003 | [rpg2003_rtp_installer.zip](https://assets.rpgmakerweb.com/rpg2003_rtp_installer.zip) | `rtp/2003/` |

これらは PC 用のインストーラーで、Vita では実行できません。まず PC で RTP を展開し、
中のフォルダ（`Graphics` と `Audio`、2000/2003 なら `System`、`Music`、`CharSet` など）
を対応する `rtp/` フォルダにコピーしてください。

<details>
<summary><b>Windows</b></summary>

インストーラーを実行します。XP、VX、VX Ace は次の場所にファイルが入るので、
フォルダの中身をコピーしてください。

- XP: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS\Standard`
- VX: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS2\RPGVX`
- VX Ace: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS3\RPGVXAce`

2000 と 2003 はインストール不要です。インストーラーの `.exe` を
[7-Zip](https://www.7-zip.org/) で開いて展開し、出てきたフォルダをコピーしてください。

</details>

<details>
<summary><b>Linux と macOS</b></summary>

**1. 小さなツールを 2 つ入れます（最初の一度だけ）。** お使いのシステムに合わせて：

- Arch、CachyOS、EndeavourOS、Manjaro:
  ```bash
  sudo pacman -S innoextract 7zip
  ```
- Debian、Ubuntu、Linux Mint:
  ```bash
  sudo apt install innoextract p7zip-full
  ```
- macOS（[Homebrew](https://brew.sh/)）:
  ```bash
  brew install innoextract p7zip
  ```

**2. RTP を展開します。** ダウンロードしたファイルを空のフォルダに置き、そのフォルダで
ターミナルを開いて、エンジンに合ったコマンドを実行します。

- **XP**
  ```bash
  innoextract xp_rtp104e.exe
  ```
  `app/` の中身をすべて `ux0:/data/hardrpg/rtp/Standard/` にコピーします。
- **VX**
  ```bash
  7z x vx_rtp102e.zip
  innoextract RPGVX_RTP/Setup.exe
  ```
  `app/` の中身をすべて `ux0:/data/hardrpg/rtp/RPGVX/` にコピーします。
- **VX Ace**
  ```bash
  7z x RPGVXAce_RTP.zip
  innoextract RTP100/Setup.exe
  ```
  `app/` の中身をすべて `ux0:/data/hardrpg/rtp/RPGVXAce/` にコピーします。
- **2000**
  ```bash
  7z x rpg2000_rtp_installer.exe -oRTP2000
  ```
  `RTP2000/` の中身をすべて `ux0:/data/hardrpg/rtp/2000/` にコピーします。
- **2003**
  ```bash
  7z x rpg2003_rtp_installer.zip
  7z x rpg2003_rtp_installer.exe -oRTP2003
  ```
  `RTP2003/` の中身をすべて `ux0:/data/hardrpg/rtp/2003/` にコピーします。

</details>

HardRPG が見つけた RTP は **設定 → RTPの場所** で確認できます。

<a id="original-game-fonts"></a>
### ゲーム本来のフォント

多くのゲームは、MS ゴシックなど Windows のフォントを同梱せずに使っています。その場合
HardRPG は、似た内蔵フォントで代用します（MS ゴシックと MS 明朝には、文字幅が同じ
Kosugi を使います）。文字はきちんと読めますが、作者が意図した見た目とは少し違うことが
あります。本来のフォントで表示したい場合は、ご自身でフォントを追加してください。

1. 一度どれかのゲームを起動して、`ux0:/data/hardrpg/fonts/` を作らせます。
2. そのフォルダにフォントファイルをコピーします。Windows では `C:\Windows\Fonts`
   にあります（MS ゴシックは `msgothic.ttc`、MS 明朝は `msmincho.ttc`）。
   `.ttf`、`.otf`、`.ttc`、`.otc` が使えます。
3. ゲームをもう一度起動します。

英語名でも日本語名でも、そのフォントを名前で指定しているゲームはすべて、追加した
フォントを使います。ゲーム自身の `Fonts` フォルダに入っているフォントが常に優先されます。

<a id="status"></a>
## 開発状況

> [!NOTE]
> HardRPG はアルファ版です。快適に遊べるゲームが多い一方で、問題があるゲームや、
> 起動しないゲームもあります。遊びたいゲームは [動作確認リスト](../COMPATIBILITY.md)（英語）でご確認ください。

現在のリリースは **0.7.0 Alpha** です。0.7.0 の主な変更点：

- **RPGツクール MV と MZ のゲーム（初期アルファ）:** 同じライブラリから起動でき、ゲーム内メニュー、チート、操作設定、キーボード、クラッシュ救済、早送りも使えます。処理落ちや読み込み時の停止はまだあります。遊んでみたら、問題なく動いた場合も含めて [報告](https://github.com/Asukate/mkxp-z-vita/issues/new?template=00-mv-mz-game.yml) をお願いします。報告の一つひとつが、動くゲームを増やす力になります。
- **日本語テキスト:** ビットマップを内蔵したフォントで文字が縞模様になる問題を修正し、ゲーム同梱の `.ttc` フォントを読み込めるようにしました。日本語を含まないフォントでも日本語が表示されます（[#41](https://github.com/Asukate/mkxp-z-vita/issues/41)）。
- **King Exit 3.0.0j** など、古い Langscore 翻訳を使うゲームが起動するようになりました（[#42](https://github.com/Asukate/mkxp-z-vita/issues/42)）。
- BLACK SOULS II、N.P.C. Dreams など、ATB や多段階の戦闘がある VX Ace ゲームで **戦闘がなめらかに** なりました。
- **クラッシュからの再開** で、戻る時点の画面が表示されるようになりました。
- **Exit Fate** を Vita で最初から最後までプレイして確認しました（[#40](https://github.com/Asukate/mkxp-z-vita/issues/40)）。

全変更点：[0.7.0 リリースノート](../RELEASE-NOTES-0.7.0.md)（英語）。

過去のバージョン： [0.6.2](../RELEASE-NOTES-0.6.2.md) · [0.6.1](../RELEASE-NOTES-0.6.1.md) · [0.6.0](../RELEASE-NOTES-0.6.0.md) · [0.5.3](../RELEASE-NOTES-0.5.3.md) · [0.5.2](../RELEASE-NOTES-0.5.2.md) ·
[0.5.1](../RELEASE-NOTES-0.5.1.md) · [0.5.0](../RELEASE-NOTES-0.5.0.md) ·
[0.4.9](../RELEASE-NOTES-0.4.9.md) · [0.4.8](../RELEASE-NOTES-0.4.8.md) ·
[0.4.7](../RELEASE-NOTES-0.4.7.md) · [0.4.6](../RELEASE-NOTES-0.4.6.md) ·
[0.4.5](../RELEASE-NOTES-0.4.5.md) · [0.4.0](../RELEASE-NOTES-0.4.0.md) ·
[0.3.1](../RELEASE-NOTES-0.3.1.md) · [0.3.0](../RELEASE-NOTES-0.3.0.md) ·
[0.2.1](../RELEASE-NOTES-0.2.1.md) · [すべてのリリース](https://github.com/Asukate/mkxp-z-vita/releases)

<a id="what-hardrpg-can-do"></a>
## HardRPG でできること

**ゲーム**

- RPGツクール **XP、VX、VX Ace** のゲームがネイティブに動きます（RGSS1、RGSS2、
  RGSS3。本物の Ruby で実行）。`Game.rgssad`、`.rgss2a`、`.rgss3a` で暗号化
  アーカイブされたゲームも動きます。
- Steam 版の XP、VX、VX Ace ゲームでは、実績をローカルで解除できます。
  詳しくは [HardRPG の実績](../ACHIEVEMENTS.md)（英語）をご覧ください。
- RPGツクール **2000 と 2003** のゲームは、内蔵の EasyRPG Player で、同じライブラリから動きます。
- RPGツクール **MV と MZ** のゲーム（初期アルファ）は、内蔵の V8 JavaScript と vitaGL
  のランタイムでネイティブに動きます。同じライブラリから起動でき、ゲーム内メニュー、
  チート、操作設定、画面キーボード、クラッシュ救済、早送り、音量ブーストも使えます。
  処理落ち、読み込み時の停止、未検証のプラグインによる問題はまだよくあります。
- RPGツクール **Dante 98 と Dante 98 II** のゲーム（PC-98）は、内蔵の OpenDT 移植版で
  ディスクイメージから直接ネイティブに動きます。ゲーム内メニュー、操作設定、画面フィルター、
  早送り、プレイ時間の記録も、ほかのゲームと同じように使えます。
- Steam、itch.io、DLsite、フリーゲームなど、入手先に関係なく追加方法は同じです。
  ゲームのフォルダをそのまま Vita にコピーするだけで、変換や再パックは不要です。
- 一部の **ポケモン Essentials** 製ファンゲーム（Pokémon Uranium、Pokémon Insurgence）は、部分的に動きます。

**ライブラリ**

- カルーセル、グリッド、リストの 3 つの表示。検索、並べ替え、お気に入り、エンジンごとのタブつき。
- カバー、背景、ロゴ、スクリーンショット、ゲーム情報をオンラインで自動取得
  （Steam、DLsite、VNDB、itch.io など）。自分で用意した画像も使えます。
- ゲームを選んでいる間、そのゲームのタイトル曲が流れます。
- 内蔵のフォルダブラウザで、好きなフォルダからゲームを追加できます（ゲームは元の場所のまま）。
- 表示言語：English、Español、Português (Brasil)、日本語、简体中文。

**操作**

- すべてのボタンを、RPGツクールのボタンや **キーボードの任意のキー** に割り当てられます。
  PC のキーボード向けに作られたゲームも Vita で遊べます。
- **前面タッチスクリーンと背面タッチパッド** をボタンとして使えます（全体、左右半分、四隅）。
- **タップで歩く:** マップ上の場所をタップすると、キャラクターがそこまで歩きます。
- **右スティック:** 左スティックと同じ動き、マウスポインター、または方向ごとに任意のボタンやキーを割り当て。
- **連射:** ボタンを押し続けると、選んだ速さで連打されます。
- 文字入力が必要なゲーム用の **画面キーボード:** プレイ中に画面の余白にあるキーボード
  アイコンをタップします。名前入力を求めるゲームでは自動で開きます。
- 設定はゲームごとに保存されます。

**プレイ中**

- **ゲーム内メニュー:** 画面の余白にある ☰ アイコンをタップするか（全画面の MV/MZ
  ゲームでは自動で隠れるドックから）、L + R + START を長押しすると、ゲームを離れずに
  操作、画面、オーディオ、速度を変更できます。16:9 の画面いっぱいに、一時停止した
  ゲームの上に表示されます。キーボードアイコンはそのすぐ下にあります。
- **チート**（XP、VX、VX Ace、MV、MZ、ポケモン Essentials のゲーム）はゲーム内メニューから：
  お金、アイテム、武器と防具、パーティーのレベルと能力値、無敵モードと回復、戦闘の勝利・
  離脱、移動速度、保存した地点へのワープ、スイッチと変数。基本的なチートはほとんどの
  ゲームで使えますが、RPGツクール本体のコードを書き換えているゲームでは、一部のチートが使えないことがあります。
- **早送り**（L + R）：最大 2 倍速。
- **音量ブースト:** 音の小さいゲーム向けに最大 400%。
- 画面の設定：アスペクト比、拡大方法、シャープ／なめらかフィルター、画像の品質
  （メモリを半分しか使わない 16 ビット、または 32 ビット）。
- **FPS とパフォーマンスの表示**（フレーム時間、CPU、メモリ、バッテリー）。

**安心機能**

- **クラッシュ救済:** ゲームが止まっても、もう一度起動すれば、最後のマップ移動か戦闘の
  時点から再開できます。自分のセーブデータには一切触れません。
- **中断と再開:** クラッシュ救済がオンなら、ゲームを終了しても次回その場所から続けられます。
- **セーブのバックアップ:** ゲームがセーブを上書きするたびに、古いセーブをゲームフォルダの
  外に保管します（標準で 1 つのセーブにつき 5 世代）。ゲームをライブラリから外した後でも、
  ゲームのセーブデータ画面から戻せます。
- **安全なセーブ:** クラッシュや電源断でセーブが途中で切れても、壊れたセーブではなく前のセーブが残ります。
- 内容を読んだり書き出したりできるエラーレポート。不具合報告に添付できます。
- Windows のフォントがない場合は、よく似た内蔵フォントで代用します（自分のフォントも使えます）。

<a id="using-hardrpg"></a>
## 使い方

決定ボタンと戻るボタン（○ と ×）は、標準では Vita 本体の設定に従います。

| ボタン | ライブラリで |
| --- | --- |
| 左 / 右 | ゲームを選ぶ |
| 決定 | ゲームの詳細を表示。もう一度押すとプレイ |
| 戻る | 前の画面に戻る |
| △ | オプション：お気に入り、画像、ゲーム設定、名前を変更 |
| □ | 詳細の表示／非表示 |
| 下（詳細画面で） | スクリーンショット。決定で 1 枚を全画面表示 |
| 上 | ツールバー：表示（カルーセル、グリッド、リスト）、エンジンのタブ、検索、並べ替えと絞り込み |
| L / R | 1 つのエンジンだけを表示（XP、VX、Ace、2000/2003、MV、MZ、Dante 98） |
| SELECT | 名前で検索 |
| START | フォルダブラウザを開く |
| タッチ | ドラッグでスクロール、タップで選択、もう一度タップでプレイ |

| ボタン | ゲーム中 |
| --- | --- |
| **L + R + START**（長押し）、または画面の余白の ☰ をタップ | ゲーム内メニュー：操作、画面、オーディオ、速度、チート、ライブラリに戻る |
| **L + R** | 早送りのオン／オフ |
| **L + R + SELECT**（長押し） | ライブラリに戻る。クラッシュ救済がオンなら **中断したところから再開** でその時点に戻れます |

ゲーム内メニューは、画面の空いている余白にある小さなアイコン（全画面の MV/MZ ゲーム
では、ドラッグで動かせる自動で隠れる端のドック）からも開けます。メニューを開くとゲームは
一時停止し、変更はすぐに反映されます。MV と MZ のゲームでも、XP、VX、VX Ace と同じ
ゲーム内メニュー、画面キーボード、チート、操作設定、クラッシュ救済、ボタンの組み合わせが
使えます。RPGツクール 2000/2003 のゲーム（EasyRPG）では、L + R + SELECT でライブラリに
戻り、EasyRPG 自身のメニューは START にあります。Dante 98 のゲームも、XP、VX、VX Ace と
同じゲーム内メニューとボタンが使えます（クラッシュ救済を除く）。

<a id="per-game-settings-and-controls"></a>
## ゲームごとの設定と操作

ゲームを選んで **△** を押し、**ゲーム設定** を選びます。

- **操作:** Vita の絵の上で、そのゲームの操作を割り当て直します（下記）。
- **画面:** アスペクト比、拡大方法、フィルター、画像の品質。
- **オーディオとMIDI:** 音量ブースト（Hylics のように、Vita の音量を最大にしても小さい
  ゲーム向けに最大 400%）、サウンド、MIDI のリバーブとコーラス。
- **パフォーマンスと速度:** ゲーム中の表示（FPS、フレーム時間、または CPU・メモリ・
  バッテリーを含む詳細）、早送り、クラッシュ救済、セーブのバックアップ。
- **セーブデータ:** 各セーブのバックアップをマップ、先頭のキャラクター、レベル、プレイ
  時間つきで一覧表示。復元（置き換えられるセーブもバックアップされます）、今すぐ
  バックアップ、ゲームから消えたセーブの復元ができます。
- **名前を変更**、**ゲーム情報**、**プレイ**。
- **ライブラリから外す:** ゲームを一覧から外し、ファイルも削除するかどうかを確認します
  （ZIP ゲームなら展開したコピーも）。「はい」を選ばない限り、削除はされません。
- **ZIPを削除してゲームは残す:** 以前の HardRPG で展開済みの ZIP ゲームで、ZIP の分の容量を
  空けます。ゲームは展開したコピーから引き続き遊べます。

**操作** では、Vita のすべてのボタンと、前面タッチスクリーン・背面タッチパッドの各部分を、
RPGツクールのボタンや **キーボードの任意のキー** に割り当てられます。これで、PC の
キーボード向けに作られたゲームも遊べるようになります。

- **ボタン:** 絵の上でボタンを選んで決定ボタンを押し、RPGツクールのボタンか、画面
  キーボードのキーを選びます。
- **タッチスクリーンと背面タッチパッド:** 面全体を 1 つのボタンにするか、左右半分または
  四隅に分けて使えます（Vita の表と裏の絵で表示）。ゲーム画面の上には何も表示されません。
- **タップで歩く:** マップ上の場所をタップすると、キャラクターがそこまで歩きます。
- **右スティック:** 標準では左スティックと同じ動き。マウスポインター、オフ、方向ごとの
  ボタンやキーにも変えられます。
- **連射:** ボタンのキー一覧で □ を押すと、そのボタンが連射になります。速さは「操作」で設定します。
- **入力テスト** で、プレイ前に各ボタンやタッチの動作を確認できます。

操作、画面、音量ブースト、速度の設定は、ゲーム内メニュー（**L + R + START**）にも
あり、プレイしながら変更できます。

*例：LISA はコンボ攻撃に W、A、S、D を使います。背面タッチパッドを「四隅」にして、
各隅にそれぞれのキーを割り当てましょう。*

詳しくは [操作ガイド](../vita-controls.md)（英語）をご覧ください。

<a id="artwork-game-info-and-title-music"></a>
## 画像、ゲーム情報、タイトル曲

HardRPG は、起動中でオンラインのとき、新しいゲームごとにカバー、背景、ロゴ、
スクリーンショット、情報（発売年、開発元、紹介文）をバックグラウンドで自動的に探します。
情報元のうち Steam、DLsite、VNDB、itch.io はそのまま使えます。SteamGridDB、IGDB、
RAWG には無料のキーが必要で、**設定 → ゲーム情報と画像** で追加できます。自動検索は
ここでオフにもできます。どの情報元にもないゲームは、そのゲームのタイトル画面を使います。

**△ → 画像と情報を変更** で、ゲームを再検索し、各情報元が見つけたものからカバー、背景、
ロゴを選べます。

**自分の画像や音楽を使う:** `ux0:/data/hardrpg/art/<ゲーム名>/`（ゲームの名前、または
フォルダや ZIP の名前）に置くと、ダウンロードしたものの代わりに使われます。

| ファイル | 内容 |
| --- | --- |
| `cover.png` または `.jpg` | ライブラリのカバー |
| `hero.png` または `.jpg` | その後ろの背景 |
| `logo.png` | 詳細画面のタイトルロゴ |
| `shot1.png` … `shot4.png` | スクリーンショット |
| `theme.ogg`、`.mp3`、`.wav` | タイトル曲 |

それ以外の場合、タイトル曲はゲーム自身から取ります（タイトル画面で流れる曲）。
ダウンロードはしません。音量とオン／オフは **設定 → サウンド** にあります。

<a id="compatibility"></a>
## 動作状況

HardRPG は、RPGツクール XP、VX、VX Ace、2000、2003、Dante 98、そして（初期アルファで）
MV と MZ のゲームを動かします。スクリプトエラーで止まるゲームもあり、とても重いゲームは
遅くなることがあります。

**フレームレート:** RPGツクールはバージョンごとに速度の上限が決まっています。XP の
ゲームは最大 **40 fps** なので、XP では 40 fps がフルスピードです（独自の上限を設定する
ゲームもあり、Pokémon Uranium は最大 50）。VX、VX Ace、2000、2003、MV、MZ のゲームは
最大 **60 fps** が目標です（重い MV・MZ ゲームは Vita では 60 fps を下回ったり、大きな
マップや素材の読み込みで少し止まったりすることがよくあります）。Dante 98 のゲームは
PC-98 と同じ **56 fps** で動きます。

**○○は Vita で遊べる？** 実機の PS Vita で確認した人気ゲーム：

| ゲーム | エンジン | HardRPG での動作 |
| --- | --- | --- |
| To the Moon | XP | ✅ 遊べます（一部の場面で処理落ち） |
| Finding Paradise（Steam） | XP | ✅ 遊べます、35〜40 fps |
| LISA: The Painful、LISA: The Joyful | VX Ace | ✅ 遊べます |
| 青鬼 | XP | ✅ 遊べます、最後までプレイ確認済み |
| 青鬼 R（Ao Oni R） | VX Ace | ✅ 遊べます |
| 魔女の家（オリジナル版） | VX | ✅ 遊べます |
| Hylics | VX Ace | ✅ 遊べます（一部の場面で遅い） |
| BLACK SOULS、BLACK SOULS II | VX Ace | ✅ 遊べます |
| Hello Charlotte EP1、EP2、EP3 | VX Ace | ✅ 遊べます、すべて最後までプレイ確認済み |
| Pocket Mirror（2016 年のオリジナル版） | VX Ace | 🟡 遊べます、後半は未確認 |
| Mogeko Castle（英語版） | VX Ace | ✅ 遊べます |
| FNaF b Final Mix | VX Ace | ✅ 遊べます |
| The Endless Empty | VX Ace | ✅ 遊べます |
| Red Hood's Woods | VX Ace | ✅ 遊べます |
| Shin Megami Tensei VX: The Genesis | VX | ✅ 遊べます |
| N.P.C. Dreams | VX Ace | ✅ 遊べます |
| Exit Fate | XP | ✅ 遊べます、最後までプレイ確認済み |
| The Music Box（Mario） | XP | 🟡 遊べます、後半は未確認 |
| OFF、Ib、ゆめにっき、Flow | 2000/2003 | ✅ 遊べます（内蔵の EasyRPG Player） |
| Peret em Heru: For the Prisoners | Dante 98 | ✅ 遊べます、ネイティブ（OpenDT） |
| Corpse Party（1996 年、PC-98 オリジナル版） | Dante 98 | 🟡 フルスピードで音もセーブも動作、後半は未確認 |
| Pokémon Uranium、Pokémon Insurgence | XP（ポケモン Essentials） | 🟡 遊べます、進行は未確認 |
| Pokémon Infinite Fusion | XP（ポケモン Essentials） | ⛔ 不可：Vita がゲームに割り当てられる以上のメモリが必要 |
| Fear & Hunger | MV | 🟡 遊べます（初期アルファ。重い場所や戦闘で処理落ち、後半は未確認） |
| Fear & Hunger 2: Termina | MV | 🟡 遊べます（初期アルファ。読み込みが遅く、にぎやかなマップで処理落ち、後半は未確認） |
| The Coffin of Andy and Leyley | MV | 🟡 遊べます（初期アルファ。たまに止まる、後半は未確認） |
| Felvidek | MV | 🟡 遊べます（初期アルファ。ムービーとマップは動作、後半は未確認） |
| Trench Face | MV | 🟡 遊べます（初期アルファ。マップ移動で少し止まる、後半は未確認） |
| Look Outside | MZ | 🟡 遊べます（初期アルファ。後半は未確認） |
| 最果て駅（Saihate Station） | MZ | 🟡 遊べます（初期アルファ。重い場面で処理落ち、後半は未確認） |

表にないゲームは、まだ確認されていないだけです。XP、VX、VX Ace、2000、2003 の
ゲームはたいてい起動するので、ぜひ試してみてください。ゲームごとの詳しいメモは
[動作確認リスト](../COMPATIBILITY.md)（英語）にあります。リストにないゲームを遊んだら、
問題なく動いた場合も [ぜひ教えてください](../COMPATIBILITY.md#tested-a-game)。

> [!NOTE]
> **RPGツクール MV と MZ への対応は初期アルファテスト中です。** 確認済みのゲームは起動して
> 遊べますが、最後までプレイしたものはまだなく、処理落ち、読み込み時の停止、メモリ不足、
> プラグインの非互換はまだよくあります。MV/MZ の動作報告やセーブデータは大歓迎です。

> [!NOTE]
> **ポケモン Essentials のゲーム** は対応したばかりで、部分的な対応です。Pokémon Uranium と
> Pokémon Insurgence は遊べますが、一部のマップや戦闘はゲーム本来の速度の上限を下回ります。
> Pokémon Infinite Fusion は起動しません。その他の Essentials 製ファンゲームは未確認です。

<a id="something-went-wrong"></a>
## 困ったとき

ゲームがエラーで止まると、ライブラリに戻ったときにそのエラーが表示されます。あとから
**設定 → ゲームエラー履歴** でもう一度見ることができ、**□** でファイルに書き出せます。

**クラッシュ救済** がオンなら（XP、VX、VX Ace、MV、MZ のゲームでは標準でオン）、ゲームを
もう一度起動すると、最後のマップ移動か戦闘開始の時点から再開するか聞かれます。この
コピーは `ux0:/data/hardrpg/rescue/` に保存され、自分のセーブデータを上書きすることはありません。

不具合は [Issue を作成](https://github.com/Asukate/mkxp-z-vita/issues) して報告してください。
次の内容を書いていただけると助かります。

- ゲームの名前とバージョン（Steam、DLsite など入手先も）
- 問題が起きたときにしていたこと
- 書き出したエラーレポート（あれば）

**任意ですが、セーブデータを添付していただけると非常に助かります。** 多くの問題は、特定の
場所、特定のイベントの後、特定のアイテムを持っているときにだけ起きます。問題の直前の
セーブがあれば、同じ場所までゲームを進め直さなくても、数分で再現できます。

### セーブデータの場所

| ゲーム | セーブの場所 |
| --- | --- |
| `games/` 内の XP、VX、VX Ace のゲーム | ゲームのフォルダ内。たいてい `Save01.rxdata`、`Save01.rvdata`、`Save01.rvdata2` |
| 以前の HardRPG で展開した ZIP ゲーム | `ux0:/data/hardrpg/cache/` 内の展開したコピーの中 |
| RPGツクール MV、MZ のゲーム | ゲームの `save/` フォルダ内（デスクトップ版 MV は `www/save/`）。たいてい `file1.rpgsave`（MV）、`file0.rmmzsave`（MZ） |
| RPGツクール 2000/2003 のゲーム | `ux0:/data/hardrpg/saves/easyrpg/`（`Save01.lsd` などのファイル） |
| Dante 98 のゲーム | `ux0:/data/hardrpg/saves/opendt/`、ゲームごとのフォルダ（ディスクイメージは変更されません） |

独自のフォルダにセーブするゲームもあります。見つからない場合は、報告にそう書いてください。
各セーブの古いバージョン（セーブのバックアップ）は、`ux0:/data/hardrpg/save-backups/`
にゲームごとのフォルダで保存されています。

### 既知の問題

- 大きなゲームは、初回の起動に時間がかかることがあります。
- 新しいバージョンの HardRPG でゲームを初めて起動するとき、数秒間グラフィックの準備をします（「初回のみ」）。
- タイトル曲が MIDI のゲームは、ライブラリで曲が流れません。

<a id="faq"></a>
## よくある質問

**PS Vita で RPGツクールのゲームは遊べますか？**
はい、自作ソフト環境（HENkaku または Ensō）があれば遊べます。HardRPG は RPGツクール XP、
VX、VX Ace、2000、2003、Dante 98、そして（初期アルファで）MV と MZ のゲームを動かします。
[インストール](#install) をご覧ください。

**RPGツクール XP、VX、VX Ace のゲームは遊べますか？**
はい。PC 版と同じく本物の Ruby インタープリターで、ネイティブに動きます。`Game.rgssad`、
`.rgss2a`、`.rgss3a` のアーカイブに入ったゲームも動きます。

**To the Moon、LISA、青鬼、Hylics、BLACK SOULS、魔女の家は Vita で遊べますか？**
はい、どれも HardRPG で遊べます。[人気ゲームの表](#compatibility) をご覧ください。

**Fear & Hunger、Look Outside、OMORI など、RPGツクール MV・MZ のゲームは？**
0.7.0 から、MV と MZ に **初期アルファテスト** として対応しました。HardRPG は内蔵の
V8 JavaScript と vitaGL のランタイムで MV・MZ ゲームをネイティブに動かします。いくつかの
ゲーム（Fear & Hunger、Fear & Hunger 2: Termina、The Coffin of Andy and Leyley、Felvidek、
Trench Face、Look Outside、最果て駅など）はすでに起動して遊べますが、最後までプレイした
ものはまだなく、処理落ち、読み込み時の停止、プラグインの問題はまだよくあります。そのほかの
ゲーム（OMORI など）は、まだ実機で確認できていません。[動作確認リスト](../COMPATIBILITY.md)
を確認して、お手持ちのゲームの動作を報告してください。

**mkxp-vita と同じものですか？**
いいえ。mkxp-vita は、リリースのない古い mkxp の Vita 向けフォークです。HardRPG は、
mkxp の後継として開発が続いている mkxp-z の Vita 移植版で、インストールできるリリースを
定期的に公開しています。

**Vita 版 EasyRPG Player とは何が違いますか？**
EasyRPG Player が遊べるのは RPGツクール 2000 と 2003 のゲームだけです。HardRPG は
それらのために EasyRPG Player を内蔵したうえで、XP、VX、VX Ace、Dante 98、アルファ版の
MV/MZ のゲームにも対応し、すべてをカバー画像つきの 1 つのライブラリ、ゲームごとの操作設定、
クラッシュ救済、ゲーム内メニューとともに使えます。2000 と 2003 のゲームは EasyRPG の
フォルダに置いたままでも、フォルダブラウザで追加できます。

**Steam や DLsite で買った RPGツクールのゲームは遊べますか？**
RPGツクール XP、VX、VX Ace、2000、2003、MV、MZ で作られたゲームなら遊べます（MV と MZ は
初期アルファテスト中）。Steam ならインストールフォルダ（`steamapps/common/<ゲーム>`）から、
DLsite なら展開したフォルダから、`ux0:/data/hardrpg/games/` にコピーしてください。
`Game.ini`、`RPG_RT.ini`、または `index.html` / `www/` が入っているフォルダをコピーします。

**自分のゲームがどのツクールで作られたか分かりません。**
ゲームのフォルダを見てください。`Game.rgssad` か `Data/*.rxdata` なら XP、`.rvdata` なら VX、
`.rvdata2` か `Game.rgss3a` なら VX Ace、`RPG_RT.ldb` なら 2000/2003、`PLAYER.DAT` か PC-98
のディスクイメージ（`.hdi`、`.fdi`）なら Dante 98、`js/rpg_core.js`（直下または `www/` 内）
なら MV、`js/rmmz_core.js` なら MZ です。HardRPG のライブラリでは、**L / R** で 1 つの
エンジンだけを表示できます。

**HardRPG はどこでダウンロードできますか？ アップデートの方法は？**
VitaDB Downloader、NeoVitaDB Downloader、VitaForge、または GitHub Releases から入手できます
（[インストール](#install) 参照）。Vita 用の 3 つのストアはアップデートを知らせてインストール
してくれます。GitHub からの場合は、新しい VPK を上書きインストールしてください。

**HardRPG をアップデートすると、ゲームやセーブは消えますか？**
いいえ。ゲームのフォルダ、セーブ、設定はそのまま残ります。

**HardRPG にゲームは付いていますか？**
いいえ。お持ちのゲームを Vita にコピーしてください（[ゲームの追加](#add-your-games) 参照）。

**「RTP が見つからない」と表示されます。どうすればいいですか？**
[RTP](#rtp-only-if-a-game-needs-it) の手順で、そのツクールの RTP を一度インストールしてください。
以後、RTP が必要なゲームはすべてそれを使います。RPGツクール MV と MZ のゲームは RTP を使いません。

**ゲームが ZIP で配布されています。**
先に PC で展開し、フォルダを `games/` にコピーしてください。HardRPG は ZIP のゲームを一覧に
表示しますが、Vita での展開には数分かかるため、自動では展開しません。

**ゲームを別のフォルダに置いています。**
ライブラリで **START** を押し、そのフォルダに移動して **□** を押してください。ゲームは元の
場所のままで構いません。

**ゲームが起動しない、またはファイルが見つからないと言われます（フォルダは正しいはずなのに）。**
フォルダが深すぎるのかもしれません。Vita では、`ux0:` から約 10 階層より深いファイルを
開けません。ゲームのフォルダを `games/` の直下に移してください（[ゲームの追加](#add-your-games) 参照）。

**タッチスクリーンは使えますか？**
はい。「タップで歩く」でタップした場所までキャラクターが歩き、前面タッチスクリーンと背面
タッチパッドをボタンやキーボードのキーとして使えます。**△ → ゲーム設定 → 操作** でオンに
してください。

**チートはありますか？**
はい。ゲーム内メニュー（**L + R + START**、または画面の余白の ☰ をタップ）を開き、**チート**
を選びます。お金、アイテム、武器と防具、パーティーのレベル、経験値と能力値、無敵モード、回復、
戦闘の勝利・離脱、移動速度、ワープ、スイッチと変数を変更できます。XP、VX、VX Ace、MV、MZ、
ポケモン Essentials のゲームで使えます。基本的なものはほとんどのゲームで使えますが、
RPGツクール本体のコードを書き換えているゲームでは、一部が使えないことがあります。その場合は
何も変更せず、HardRPG がその旨を表示します。決定するまで何も変わらず、ゲーム内でセーブすれば
チートで得たものはそのまま残ります。

**うっかりセーブを上書きしてしまいました。元に戻せますか？**
はい、セーブのバックアップで戻せます（XP、VX、VX Ace、2000、2003 のゲームでは標準でオン。
MV と MZ のセーブのバックアップはまだありませんが、クラッシュ救済は使えます）。対応ゲームが
セーブを上書きするたびに、HardRPG は古いセーブをゲームフォルダの外に保管します。ゲームを
選んで **△ → ゲーム設定 → セーブデータ** を開き、セーブと復元するバージョンを選んでください。
置き換えられるセーブもバックアップされるので、元に戻すこともできます。ライブラリから外した
ゲームのバックアップは **設定 → セーブのバックアップ** にあり、ゲームを追加し直すとセーブも戻ります。

**PC-98 の RPGツクール（Dante 98）のゲームは遊べますか？**
はい。Dante 98 と Dante 98 II のゲームは、HardRPG 内蔵の OpenDT 移植版で、PC-98 のフル
スピードのまま、音もセーブも含めてネイティブに動きます。ゲームのディスクイメージ（`.hdi`、
`.fdi`、`.d88` など）を `games/` 内の専用フォルダに入れるだけで、展開は不要です。その他の
PC-98 ディスクは内蔵の NP2kai で動きます。[ゲームの追加](#add-your-games) をご覧ください。

**右スティックや連射は使えますか？**
はい。**操作** で、右スティックは標準で左スティックと同じ動きになり、マウスポインターにしたり、
方向ごとに任意のボタンやキーを割り当てたりもできます。どのボタンも、押している間だけ連打する
連射ボタンにできます。

**文字が四角（□）になる、重なる、途中で切れる。**
ゲームが同梱していない Windows のフォントを必要としている可能性があります。
[ゲーム本来のフォント](#original-game-fonts) の手順で、ご自身のフォントを追加してください。

**キーボードのキーが必要なゲーム、名前を入力させるゲームは？**
**操作** で、キーボードの任意のキーを Vita のボタンに割り当てられます
（[ゲームごとの設定](#per-game-settings-and-controls) 参照）。文字入力は、画面左の余白にある
キーボードボタンをタップしてください。文字入力を求めるゲームでは自動で開きます。

**ゲームの音が小さい。**
ゲームのオーディオ設定かゲーム内メニューで、**音量ブースト**（最大 400%）を上げてください。

**ゲームが遅い。**
[動作確認リスト](../COMPATIBILITY.md) をご確認ください。60 fps を下回ることが分かっている
ゲームもあります。特に MV と MZ のゲームは Vita の CPU とメモリへの負担が大きく、処理落ちしたり、
大きなマップやスクリプト、画像の読み込みで少し止まったりすることがあります。アップデート後の
最初の起動では、数秒間グラフィックの準備をします。遅い場面では **L + R** で早送りできます。

**ゲームがクラッシュしました。進行状況は失われましたか？**
たいていは大丈夫です。クラッシュ救済がオンなら、ゲームをもう一度起動すると、最後のマップ移動か
戦闘の時点から再開できます。クラッシュで途中になったセーブは、前のセーブが残ります。
できればセーブデータを添えて、[報告](#something-went-wrong) をお願いします。

<a id="screenshots"></a>
## スクリーンショット

MV・MZ のゲーム（アルファ）。HardRPG 0.7.0 を動かす PS Vita で撮影：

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

ランチャー。HardRPG 0.7.0 を動かす PS Vita で撮影：

<table>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-home.png"><img src="../images/screenshots/launcher-home.png" width="420" alt="The HardRPG library on PS Vita"></a><br>
      <sub>ライブラリ</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-details.png"><img src="../images/screenshots/launcher-details.png" width="420" alt="A game's details page in HardRPG"></a><br>
      <sub>ゲームの詳細とスクリーンショット</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-mv-tab.png"><img src="../images/screenshots/launcher-mv-tab.png" width="420" alt="The MV tab of the HardRPG library"></a><br>
      <sub>エンジンごとのタブ（MV と MZ も）</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-filter.png"><img src="../images/screenshots/launcher-filter.png" width="420" alt="The filter panel in HardRPG"></a><br>
      <sub>ライブラリの並べ替えと絞り込み</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-options.png"><img src="../images/screenshots/launcher-options.png" width="420" alt="The options menu of a game in HardRPG"></a><br>
      <sub>ゲームのオプション</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-game-settings.png"><img src="../images/screenshots/launcher-game-settings.png" width="420" alt="Per-game settings in HardRPG"></a><br>
      <sub>ゲームごとの設定</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-controls.png"><img src="../images/screenshots/launcher-controls.png" width="420" alt="The controls map in HardRPG"></a><br>
      <sub>Vita の絵の上で操作を設定</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-resume.png"><img src="../images/screenshots/launcher-resume.png" width="420" alt="The Resume screen in HardRPG"></a><br>
      <sub>クラッシュ後でも、中断したところから再開</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-settings.png"><img src="../images/screenshots/launcher-settings.png" width="420" alt="HardRPG settings"></a><br>
      <sub>設定</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-whats-new.png"><img src="../images/screenshots/launcher-whats-new.png" width="420" alt="The What's new screen in HardRPG 0.7.0"></a><br>
      <sub>アップデート後に一度だけ表示される新機能</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/in-game-keyboard.png"><img src="../images/screenshots/in-game-keyboard.png" width="420" alt="The in-game keyboard over Ao Oni R"></a><br>
      <sub>文字入力が必要なゲーム用の画面キーボード</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-about.png"><img src="../images/screenshots/launcher-about.png" width="420" alt="The About page in HardRPG"></a><br>
      <sub>リリースノート</sub>
    </td>
  </tr>
</table>

そのほかのゲーム。HardRPG 0.3.0 を動かす PS Vita で撮影：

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
## ビルド

開発者向け：[ビルドガイド](../BUILDING.md)（英語）に、VitaSDK コンテナ、依存関係、VPK の
作り方があります。[デスクトップ版ランチャープレビュー](../LAUNCHER-PREVIEW.md)（英語）を使うと、
UI の作業用に PC 上でランチャーを動かせます。

| ディレクトリ | 内容 |
| --- | --- |
| `src/`、`binding/`、`shader/`、`assets/` | エンジン、Ruby バインディング、レンダラー、内蔵リソース |
| `backends/` | RPGツクール 2000/2003 用の EasyRPG Player 統合、OpenDT（Dante 98）と NP2kai（PC-98）のランタイム、MV/MZ ランタイム（`backends/mvmz/`） |
| `launcher/` | パッケージの初期設定、ゲームに読み込むスクリプト、LiveArea の素材 |
| `deps/` | バージョン固定の依存ライブラリとそのパッチ |
| `scripts/`、`ci/` | ビルド、パッケージ作成、検証、CI |
| `docs/` | ガイド、動作確認リスト、README の画像 |

<a id="support-hardrpg"></a>
## HardRPG を支援する

HardRPG は無料で、一人で開発しています。修正、高速化、新しいエンジンは、リリースのたびに
何時間もの作業から生まれています。スターはほかの PS Vita ユーザーが見つけやすくなり、費用も
かかりません。少額の月額スポンサーでも、Vita にもっと多くのゲームとエンジンを届けるための
時間とツールを支えます。

<table>
<tr>
<td align="center" width="50%"><a href="https://github.com/Asukate/mkxp-z-vita"><img src="../images/how-to-star.gif" alt="Star"></a><br><b>スター：</b>プロジェクトページ右上の <b>Star</b> を押します。</td>
<td align="center" width="50%"><a href="https://github.com/sponsors/Asukate"><img src="../images/how-to-sponsor.gif" alt="Sponsor"></a><br><b>スポンサー：</b><a href="https://github.com/sponsors/Asukate">github.com/sponsors/Asukate</a>（毎月または 1 回、金額は自由）。</td>
</tr>
</table>

Vita では、同じ 2 つのリンクが QR コードになっています。ランチャー右上の情報ページ (i) を
開いて △ を押してください。

<a id="credits-and-licenses"></a>
## クレジットとライセンス

HardRPG は [Asukate](https://github.com/Asukate) が開発しています。
[mkxp-z](https://github.com/mkxp-z/mkxp-z) と Ancurio によるオリジナルの mkxp をベースに、
[EasyRPG Player](https://easyrpg.org/)、Dante 98 ゲーム用の [OpenDT](https://github.com/MaxSignal/OpenDT)、
[NP2kai](https://github.com/libretro/NP2kai)、MV/MZ ランタイム用の [V8](https://v8.dev/)、
[VitaSDK](https://vitasdk.org/)、Rinnegatamante 氏の [vitaGL](https://github.com/Rinnegatamante/vitaGL)
と [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK)、Ruby、そして
[サードパーティーの表記](../../THIRD-PARTY-NOTICES.md) に記載のライブラリを使っています。

エンジンは GPL-2.0-or-later ライセンスのままです。GPL v3 などの条件を持つコンポーネントは、
それぞれの表記とライセンス文を保持しています。[COPYING](../../COPYING) と
[LICENSES/](../../LICENSES/) をご覧ください。ゲームの権利は各権利者に帰属します。

ヘッダーのイラスト：[Tokyoship, Wikimedia Commons](https://commons.wikimedia.org/wiki/File:PlayStation_Vita_illustration.svg)、
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)、画面にゲームの画像を加えて改変。
