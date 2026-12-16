# mkxp-z-vita · HardRPG

<p align="center"><a href="../../README.md">English</a> | <a href="README.ja.md">日本語</a> | <a href="README.es.md">Español</a> | <b>Português (Brasil)</b> | <a href="README.zh-Hans.md">简体中文</a></p>

<p align="center">
  <img src="../images/readme-header.gif" width="900" alt="HardRPG num PS Vita: o launcher, jogos MV e MZ como Fear &amp; Hunger 2: Termina, Look Outside e The Coffin of Andy and Leyley, depois To the Moon, LISA, Hylics e outros jogos">
</p>

<p align="center"><b>Jogue seus jogos de RPG Maker no PlayStation Vita</b><br>XP · VX · VX Ace · 2000 · 2003 · Dante 98 · MV / MZ (alfa)</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-PS%20Vita-0070d1?style=for-the-badge" alt="Platform: PS Vita">
  <a href="#status"><img src="https://img.shields.io/badge/Status-Alpha-orange?style=for-the-badge" alt="Status: Alpha"></a>
  <a href="../COMPATIBILITY.md"><img src="https://img.shields.io/badge/RPG%20Maker-XP%20%2F%20VX%20%2F%20Ace%20%2F%202000%20%2F%202003%20%2F%20Dante%2098%20%2F%20MV%20%2F%20MZ-5865f2?style=for-the-badge" alt="RPG Maker: XP, VX, VX Ace, 2000, 2003, Dante 98, MV, MZ"></a>
  <a href="https://github.com/Asukate/mkxp-z-vita/stargazers"><img src="https://img.shields.io/github/stars/Asukate/mkxp-z-vita?style=for-the-badge&logo=github&label=Star%20HardRPG&color=f5c542" alt="Star HardRPG on GitHub"></a>
</p>

<p align="center"><a href="#install">Instalar</a> · <a href="#add-your-games">Adicionar jogos</a> · <a href="#what-hardrpg-can-do">Recursos</a> · <a href="#using-hardrpg">Uso</a> · <a href="#per-game-settings-and-controls">Controles</a> · <a href="#artwork-game-info-and-title-music">Imagens</a> · <a href="#compatibility">Compatibilidade</a> · <a href="#something-went-wrong">Ajuda</a> · <a href="#faq">Perguntas</a> · <a href="#building">Compilar</a> · <a href="#support-hardrpg">Apoiar</a></p>

> [!NOTE]
> Esta é uma tradução do [README](../../README.md) em inglês. Se algo não bater, a versão em inglês é a mais atual.

**HardRPG** roda jogos de RPG Maker XP, VX, VX Ace, 2000, 2003, Dante 98, MV e MZ no
PS Vita (MV e MZ em alfa inicial).
Copie seus jogos para o Vita e jogue a partir de uma biblioteca com capas.

- Jogos XP, VX e VX Ace rodam nativamente no mkxp-z-vita, o port para Vita do
  [mkxp-z](https://github.com/mkxp-z/mkxp-z) feito neste repositório.
- Jogos de RPG Maker 2000 e 2003 rodam no [EasyRPG Player](https://easyrpg.org/) embutido.
- Jogos de RPG Maker Dante 98 e Dante 98 II (os RPG Maker do PC-98) rodam nativamente
  num port embutido do [OpenDT](https://github.com/MaxSignal/OpenDT).
- Jogos MV e MZ rodam num runtime JavaScript embutido, baseado no [V8](https://v8.dev/).

É homebrew gratuito e de código aberto para qualquer Vita com HENkaku ou Ensō.

> [!TIP]
> **O HardRPG é grátis e feito por uma só pessoa.** Uma estrela ajuda mais jogadores a
> encontrá-lo. [Patrocinar](https://github.com/sponsors/Asukate), todo mês ou uma vez só,
> paga o tempo e as ferramentas que trazem mais jogos e motores para o Vita.
> [Como dar uma estrela e patrocinar](#support-hardrpg)

<a id="install"></a>
## Instalar

Você precisa de um Vita com homebrew. Baixe o HardRPG por aqui:

| Onde | Como |
| --- | --- |
| [GitHub Releases](https://github.com/Asukate/mkxp-z-vita/releases/latest) | Baixe o `.vpk`, copie para o Vita e instale com o [VitaShell](https://github.com/TheOfficialFloW/VitaShell). |
| [VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader) | No Vita, procure **HardRPG** e instale. |
| [NeoVitaDB Downloader](https://github.com/robin994/NeoVitaDB-Downloader) | No Vita, procure **HardRPG** e instale. |
| [VitaForge](https://github.com/josephinoo/vitaForge) | No Vita, procure **HardRPG** e instale. |

Depois abra o **HardRPG** uma vez. Ele cria as pastas dele em `ux0:/data/hardrpg/`.

**Atualizar:** VitaDB Downloader, NeoVitaDB Downloader e VitaForge avisam quando sai um
HardRPG novo e instalam para você; pode levar algumas horas ou mais para aparecer depois
do lançamento no GitHub. Pelo GitHub, instale o `.vpk` novo por cima do antigo. Nos dois
casos seus jogos, jogos salvos e ajustes continuam lá.

<details>
<summary>O HardRPG fecha na hora ou mostra uma tela preta ao abrir</summary>

O HardRPG precisa do compilador de shaders da Sony, `libshacccg.suprx`, em `ur0:/data/`.
É uma configuração feita uma única vez por console. O jeito mais fácil é o
[VitaDB Downloader](https://github.com/Rinnegatamante/VitaDB-Downloader#changelog), que
instala para você. Você também pode seguir [este guia](https://github.com/Rinnegatamante/vitaGL#prerequisites).

</details>

<a id="add-your-games"></a>
## Adicionar jogos

> [!IMPORTANT]
> Nenhum jogo vem incluído. Use jogos que você possui.

Copie a pasta de cada jogo para `ux0:/data/hardrpg/games/`.
Mantenha a pasta exatamente como o jogo vem: a pasta com `Game.ini` (XP, VX e VX Ace),
`RPG_RT.ini` (2000/2003) ou `index.html` / `www/` (MV e MZ) dentro.

**Jogos MV e MZ** não precisam de RTP. Copie a pasta do jogo com `www/` (versões desktop
de MV) ou com `js/rpg_core.js` / `js/rmmz_core.js` (versões web de MV e MZ). Se o jogo
vier empacotado num arquivo `app.asar` do Electron, desempacote os arquivos do jogo antes,
para que `index.html` e `js/` fiquem visíveis na pasta.
Por exemplo: `ux0:/data/hardrpg/games/Fear & Hunger/www/` (MV) ou
`ux0:/data/hardrpg/games/Look Outside/index.html` (MZ). Não precisa de subpasta MV ou MZ:
a biblioteca separa os jogos nas abas MV e MZ sozinha.

**Jogos Dante 98** vêm como imagem de disco de PC-98 (`.hdi`, `.nhd`, `.fdi`, `.d88` e
parecidos) ou como os próprios arquivos do jogo (`PLAYER.DAT` e seus arquivos `DAT_`).
Coloque cada jogo numa pasta própria dentro de `games/`: só a imagem, ou a imagem com o
`.ini` do Neko Project que veio junto. Não há nada para extrair.

```text
ux0:/data/hardrpg/
├── games/
│   ├── My Game/          ← a pasta de um jogo, como veio
│   └── Another Game/
├── fonts/                ← opcional: fontes que um jogo pede (veja abaixo)
└── rtp/                  ← só se um jogo pedir o RTP
    ├── Standard/         RPG Maker XP
    ├── RPGVX/            RPG Maker VX
    ├── RPGVXAce/         RPG Maker VX Ace
    ├── 2000/             RPG Maker 2000
    └── 2003/             RPG Maker 2003
```

> [!WARNING]
> **Não aninhe pastas demais.** O Vita não consegue abrir arquivos que estejam a mais de
> umas 10 pastas de profundidade a partir de `ux0:`. `ux0:/data/hardrpg/games/My Game/` já
> usa 4, então sobram uns 5 níveis dentro do jogo. Coloque a pasta do jogo direto em
> `games/`, não dentro de pastas extras como `games/Terror/My Game/My Game/`. Um jogo com
> pastas internas muito profundas pode não abrir.

**Jogos guardados em outro lugar?** Aperte **Start** na biblioteca para abrir o navegador
de pastas, vá até a pasta e aperte **Quadrado** para adicionar os jogos dela. Eles ficam
onde estão (o limite de profundidade acima também vale).

**Jogo em ZIP?** Descompacte antes, no PC ou no Vita com o VitaShell, e coloque a pasta em
`games/`. O HardRPG lista jogos em ZIP mas não os descompacta: no Vita isso leva minutos
até para um jogo pequeno. Um jogo em ZIP já descompactado por um HardRPG anterior continua
funcionando.

Mais detalhes: [biblioteca e ajustes](../../launcher/README.md) (em inglês).

<a id="rtp-only-if-a-game-needs-it"></a>
### RTP (só se um jogo precisar)

Alguns jogos não incluem os gráficos e sons padrão do RPG Maker e esperam que o **RTP**
(Run Time Package) do motor esteja instalado à parte. Se um jogo disser que faltam
arquivos, baixe o RTP desse motor no site oficial do RPG Maker:

| Motor | Download oficial | Copiar para |
| --- | --- | --- |
| RPG Maker XP | [xp_rtp104e.exe](https://assets.rpgmakerweb.com/xp_rtp104e.exe) | `rtp/Standard/` |
| RPG Maker VX | [vx_rtp102e.zip](https://assets.rpgmakerweb.com/vx_rtp102e.zip) | `rtp/RPGVX/` |
| RPG Maker VX Ace | [RPGVXAce_RTP.zip](https://assets.rpgmakerweb.com/RPGVXAce_RTP.zip) | `rtp/RPGVXAce/` |
| RPG Maker 2000 | [rpg2000_rtp_installer.exe](https://assets.rpgmakerweb.com/rpg2000_rtp_installer.exe) | `rtp/2000/` |
| RPG Maker 2003 | [rpg2003_rtp_installer.zip](https://assets.rpgmakerweb.com/rpg2003_rtp_installer.zip) | `rtp/2003/` |

São instaladores de PC, e o Vita não consegue rodá-los. Desempacote o RTP no PC primeiro e
depois copie as pastas dele (`Graphics` e `Audio`, ou no 2000/2003 `System`, `Music`,
`CharSet` e as demais) para a pasta `rtp/` correspondente.

<details>
<summary><b>Windows</b></summary>

Rode o instalador. No XP, VX e VX Ace os arquivos ficam aqui; copie o que está dentro da
pasta:

- XP: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS\Standard`
- VX: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS2\RPGVX`
- VX Ace: `C:\Program Files (x86)\Common Files\Enterbrain\RGSS3\RPGVXAce`

No 2000 e 2003, não instale: abra o `.exe` do instalador com o
[7-Zip](https://www.7-zip.org/) e extraia. Copie as pastas extraídas.

</details>

<details>
<summary><b>Linux e macOS</b></summary>

**1. Instale duas ferramentas pequenas, uma vez só.** Escolha seu sistema:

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

**2. Desempacote o RTP.** Coloque o arquivo baixado numa pasta vazia, abra um terminal
nessa pasta e rode as linhas do seu motor:

- **XP**
  ```bash
  innoextract xp_rtp104e.exe
  ```
  Copie tudo o que está dentro de `app/` para `ux0:/data/hardrpg/rtp/Standard/`.
- **VX**
  ```bash
  7z x vx_rtp102e.zip
  innoextract RPGVX_RTP/Setup.exe
  ```
  Copie tudo o que está dentro de `app/` para `ux0:/data/hardrpg/rtp/RPGVX/`.
- **VX Ace**
  ```bash
  7z x RPGVXAce_RTP.zip
  innoextract RTP100/Setup.exe
  ```
  Copie tudo o que está dentro de `app/` para `ux0:/data/hardrpg/rtp/RPGVXAce/`.
- **2000**
  ```bash
  7z x rpg2000_rtp_installer.exe -oRTP2000
  ```
  Copie tudo o que está dentro de `RTP2000/` para `ux0:/data/hardrpg/rtp/2000/`.
- **2003**
  ```bash
  7z x rpg2003_rtp_installer.zip
  7z x rpg2003_rtp_installer.exe -oRTP2003
  ```
  Copie tudo o que está dentro de `RTP2003/` para `ux0:/data/hardrpg/rtp/2003/`.

</details>

**Ajustes → Locais do RTP** mostra quais RTPs o HardRPG encontrou.

<a id="original-game-fonts"></a>
### Fontes originais dos jogos

Muitos jogos usam uma fonte do Windows, como a MS Gothic, sem incluí-la. O HardRPG então
usa uma fonte embutida parecida (para MS Gothic e MS Mincho, a Kosugi, que tem a mesma
largura de letra). O texto fica legível, mas pode não ter a aparência que o artista do
jogo queria. Para ver o jogo com a fonte original, adicione a fonte você mesmo:

1. Abra qualquer jogo uma vez, para o HardRPG criar `ux0:/data/hardrpg/fonts/`.
2. Copie o arquivo da fonte para essa pasta. No Windows, as fontes ficam em
   `C:\Windows\Fonts` (MS Gothic e MS Mincho são `msgothic.ttc` e `msmincho.ttc`).
   Arquivos `.ttf`, `.otf`, `.ttc` e `.otc` funcionam.
3. Abra o jogo de novo.

Todo jogo que pede essa fonte pelo nome, em inglês ou japonês, passa a usá-la. Uma fonte
incluída na pasta `Fonts` do próprio jogo sempre tem prioridade.

<a id="status"></a>
## Status

> [!NOTE]
> O HardRPG está em alfa. Muitos jogos rodam bem, alguns têm problemas e alguns poucos não
> abrem. Veja a [lista de compatibilidade](../COMPATIBILITY.md) (em inglês) para o seu jogo.

**0.7.0 Alpha** é a versão atual. Novidades da 0.7.0:

- **Jogos de RPG Maker MV e MZ (alfa inicial):** abrem pela mesma biblioteca, com o menu do jogo, trapaças, controles, teclado, resgate após falha e avanço rápido. Espere lentidão e pausas no carregamento. Testou um? [Relate](https://github.com/Asukate/mkxp-z-vita/issues/new?template=00-mv-mz-game.yml), mesmo se rodar bem: cada relatório ajuda a fazer mais jogos funcionarem.
- **Texto em japonês:** fontes com bitmaps embutidos não desenham mais texto listrado, as fontes `.ttc` do próprio jogo carregam, e o texto em japonês aparece mesmo numa fonte sem japonês ([#41](https://github.com/Asukate/mkxp-z-vita/issues/41)).
- **King Exit 3.0.0j** e outros jogos com uma tradução Langscore antiga abrem ([#42](https://github.com/Asukate/mkxp-z-vita/issues/42)).
- **Batalhas mais suaves** em BLACK SOULS II, N.P.C. Dreams e outros jogos VX Ace com ATB ou muitas fases.
- **Retomar após falha** mostra uma imagem do momento para onde volta.
- **Exit Fate** foi jogado do início ao fim no Vita ([#40](https://github.com/Asukate/mkxp-z-vita/issues/40)).

Lista completa: [notas da versão 0.7.0](../RELEASE-NOTES-0.7.0.md) (em inglês).

Versões anteriores: [0.6.2](../RELEASE-NOTES-0.6.2.md) · [0.6.1](../RELEASE-NOTES-0.6.1.md) · [0.6.0](../RELEASE-NOTES-0.6.0.md) · [0.5.3](../RELEASE-NOTES-0.5.3.md) · [0.5.2](../RELEASE-NOTES-0.5.2.md) ·
[0.5.1](../RELEASE-NOTES-0.5.1.md) · [0.5.0](../RELEASE-NOTES-0.5.0.md) ·
[0.4.9](../RELEASE-NOTES-0.4.9.md) · [0.4.8](../RELEASE-NOTES-0.4.8.md) ·
[0.4.7](../RELEASE-NOTES-0.4.7.md) · [0.4.6](../RELEASE-NOTES-0.4.6.md) ·
[0.4.5](../RELEASE-NOTES-0.4.5.md) · [0.4.0](../RELEASE-NOTES-0.4.0.md) ·
[0.3.1](../RELEASE-NOTES-0.3.1.md) · [0.3.0](../RELEASE-NOTES-0.3.0.md) ·
[0.2.1](../RELEASE-NOTES-0.2.1.md) · [todas as versões](https://github.com/Asukate/mkxp-z-vita/releases)

<a id="what-hardrpg-can-do"></a>
## O que o HardRPG faz

**Jogos**

- Jogos de RPG Maker **XP, VX e VX Ace** rodam nativamente (RGSS1, RGSS2 e RGSS3, com Ruby
  de verdade), incluindo jogos empacotados em arquivos `Game.rgssad`, `.rgss2a` ou `.rgss3a`.
- Conquistas locais para as edições Steam de jogos XP, VX e VX Ace. Veja
  [conquistas do HardRPG](../ACHIEVEMENTS.md) (em inglês).
- Jogos de RPG Maker **2000 e 2003** rodam no EasyRPG Player embutido, pela mesma biblioteca.
- Jogos de RPG Maker **MV e MZ** (alfa inicial) rodam nativamente num runtime embutido de
  JavaScript V8 e vitaGL, pela mesma biblioteca, com o menu do jogo, trapaças, controles,
  teclado na tela, resgate após falha, avanço rápido e aumento de volume. Quedas de
  desempenho, pausas no carregamento e plugins não testados ainda são comuns.
- Jogos de RPG Maker **Dante 98 e Dante 98 II** (PC-98) rodam nativamente no port embutido
  do OpenDT, direto da imagem de disco, com o mesmo menu do jogo, controles, filtros de
  tela, avanço rápido e tempo de jogo dos outros jogos.
- Jogos da Steam, itch.io, DLsite ou de download gratuito são adicionados do mesmo jeito:
  copie a pasta do jogo para o Vita como está, sem converter nem reempacotar nada.
- Alguns fangames de **Pokémon Essentials** (Pokémon Uranium, Pokémon Insurgence)
  funcionam em parte.

**Biblioteca**

- Visualizações em carrossel, grade e lista, com busca, ordenação, favoritos e uma aba por motor.
- Capas, fundos, logos, capturas de tela e detalhes do jogo encontrados na internet
  sozinho (Steam, DLsite, VNDB, itch.io e outros), ou suas próprias imagens.
- A música de título de cada jogo toca enquanto ele está selecionado.
- Adicione jogos de qualquer pasta com o navegador de pastas embutido; eles ficam onde estão.
- English, Español, Português (Brasil), 日本語 e 简体中文.

**Controles**

- Mapeie cada botão para um botão do RPG Maker ou **qualquer tecla do teclado**, para que
  jogos feitos para teclado de PC rodem no Vita.
- **Tela sensível ao toque e touchpad traseiro** como botões: superfície inteira, metades
  ou quatro cantos.
- **Tocar para andar:** toque num ponto do mapa e seu personagem anda até lá.
- **Analógico direito:** imita o analógico esquerdo, ou funciona como ponteiro de mouse, ou
  cada direção pode ser qualquer botão ou tecla.
- **Botões turbo:** segure um botão e ele se repete, na velocidade que você escolher.
- Um **teclado na tela** para jogos que pedem para digitar: toque no ícone do teclado na
  borda da tela durante o jogo. Jogos que pedem um nome abrem o teclado sozinhos.
- Os ajustes são salvos por jogo.

**Durante o jogo**

- **Menu do jogo:** toque no ícone ☰ na borda da tela (ou no dock que se esconde sozinho
  nos jogos MV/MZ em tela cheia), ou segure L + R + Start, para mudar controles, tela, áudio
  e velocidade sem sair do jogo. Ele ocupa a tela 16:9 sobre o jogo pausado. O ícone do
  teclado fica logo abaixo.
- **Trapaças** (jogos XP, VX, VX Ace, MV, MZ e Pokémon Essentials), no menu do jogo:
  dinheiro, itens, armas e armaduras, níveis e atributos do grupo, modo deus e cura, vencer
  ou sair de uma batalha, velocidade de movimento, teletransporte com pontos salvos,
  switches e variáveis. As trapaças básicas funcionam em quase todo jogo; jogos que mudam o
  código do próprio RPG Maker podem não aceitar algumas das outras.
- **Avanço rápido** (L + R), até o dobro da velocidade do jogo.
- **Aumento de volume** de até 400% para jogos baixos.
- Opções de tela: proporção, escala, filtro Sharp ou suave, e qualidade de imagem (imagens
  de 16 bits na metade da memória, ou de 32 bits).
- Um **indicador de FPS e desempenho** (tempo por quadro, CPU, memória, bateria).

**Segurança**

- **Resgate após falha:** se um jogo parar, abra de novo e continue da última troca de mapa
  ou batalha. Seus próprios jogos salvos nunca são mexidos.
- **Sair e continuar:** com o resgate após falha ligado, sair de um jogo guarda seu lugar
  para a próxima vez.
- **Cópias dos jogos salvos:** cada jogo salvo que um jogo substitui é guardado fora da
  pasta do jogo (5 versões por arquivo, por padrão) e pode ser recuperado na página Jogos
  salvos do jogo, mesmo depois de removê-lo da biblioteca.
- **Salvamento seguro:** um salvamento interrompido por falha ou queda de energia mantém o
  anterior em vez de um arquivo quebrado.
- Relatórios de erro que você pode ler e exportar, para mandar junto com um relato de bug.
- Fontes do Windows que faltam são trocadas por fontes embutidas equivalentes, ou use as suas.

<a id="using-hardrpg"></a>
## Usando o HardRPG

Os botões de confirmar e voltar (Xis e Círculo) seguem, por padrão, a configuração do
sistema do Vita.

| Botão | Na biblioteca |
| --- | --- |
| Esquerda / Direita | Passar entre os jogos |
| Confirmar | Mostrar os detalhes do jogo; aperte de novo para jogar |
| Voltar | Voltar |
| Triângulo | Opções: favorito, imagens, ajustes do jogo, renomear |
| Quadrado | Mostrar ou esconder os detalhes |
| Baixo (nos detalhes) | Capturas de tela; Confirmar mostra uma em tela cheia |
| Cima | Barra de ferramentas: visualização (carrossel, grade ou lista), abas de motor, busca, ordenação e filtro |
| L / R | Mostrar só um motor (XP, VX, Ace, 2000/2003, MV, MZ, Dante 98) |
| Select | Buscar pelo nome |
| Start | Abrir o navegador de pastas |
| Toque | Arraste para rolar, toque para selecionar, toque de novo para jogar |

| Botões | Num jogo |
| --- | --- |
| **L + R + Start** (segurar), ou toque em ☰ na borda da tela | Menu do jogo: controles, tela, áudio, velocidade, trapaças, voltar à biblioteca |
| **L + R** | Liga e desliga o avanço rápido |
| **L + R + Select** (segurar) | Voltar à biblioteca; com o resgate após falha ligado, **Retomar de onde parou** volta para esse momento |

O menu do jogo também abre pelo pequeno ícone na borda vazia da tela (ou pelo dock lateral
arrastável que se esconde sozinho nos jogos MV/MZ em tela cheia). Ele pausa o jogo, e as
mudanças valem na hora. Jogos MV e MZ têm o mesmo menu do jogo, teclado na tela, trapaças,
controles personalizados, resgate após falha e combinações de botões dos jogos XP, VX e
VX Ace. Nos jogos de RPG Maker 2000/2003 (EasyRPG), L + R + Select volta à biblioteca; o
menu do próprio EasyRPG fica no Start. Jogos Dante 98 têm o mesmo menu do jogo e botões
dos jogos XP, VX e VX Ace (exceto o resgate após falha).

<a id="per-game-settings-and-controls"></a>
## Ajustes e controles por jogo

Selecione um jogo, aperte **Triângulo** e depois **Ajustes do jogo**:

- **Controles:** remapeie os controles do jogo numa imagem do Vita (veja abaixo).
- **Tela:** proporção, escala, filtro e qualidade de imagem.
- **Áudio e MIDI:** aumento de volume (até 400% para jogos que continuam baixos mesmo com o
  volume do Vita no máximo, como Hylics), som, reverb e chorus do MIDI.
- **Desempenho e velocidade:** um indicador no jogo (FPS, tempo por quadro ou dados
  completos com CPU, memória e bateria), avanço rápido, resgate após falha e cópias dos
  jogos salvos.
- **Jogos salvos:** cada versão guardada de cada salvamento, com mapa, líder, nível e tempo
  de jogo; recupere uma (o salvamento que ela substitui também é guardado), faça uma cópia
  agora ou devolva salvamentos que sumiram do jogo.
- **Renomear**, **Informações do jogo** e **Jogar**.
- **Remover da biblioteca:** tira o jogo da lista e depois pergunta se apaga os arquivos
  também (e, num jogo ZIP, a cópia descompactada). A resposta é Não, a menos que você
  escolha Sim.
- **Apagar o ZIP e manter o jogo:** num jogo ZIP que um HardRPG anterior já descompactou,
  libera o espaço do ZIP; o jogo continua rodando pela cópia descompactada.

Em **Controles**, cada botão do Vita, e partes da tela sensível ao toque e do touchpad
traseiro, podem virar um botão do RPG Maker ou **qualquer tecla do teclado**. Assim dá para
jogar jogos feitos para teclado de PC.

- **Botões:** escolha um botão na imagem, aperte Confirmar e escolha um botão do RPG Maker
  ou uma tecla do teclado na tela.
- **Tela sensível ao toque e touchpad traseiro:** use a superfície inteira como um botão,
  ou divida em metades ou quatro cantos, mostrados na frente e atrás do Vita. Nada é
  desenhado sobre o jogo.
- **Tocar para andar:** toque num ponto do mapa e seu personagem anda até lá.
- **Analógico direito:** imita o analógico esquerdo por padrão; ou ponteiro de mouse,
  desligado, ou qualquer botão ou tecla por direção.
- **Turbo:** Quadrado na lista de teclas de um botão liga o turbo para ele; a velocidade é
  ajustada em Controles.
- **Testar botões** mostra o que cada botão e toque faz antes de jogar.

Os mesmos ajustes de controles, tela, aumento de volume e velocidade estão no menu do jogo
(**L + R + Start**), onde valem enquanto você joga.

*Exemplo: LISA usa W, A, S e D para os combos. Coloque o touchpad traseiro em Quatro cantos
e dê uma dessas teclas a cada canto.*

Detalhes: [guia de controles](../vita-controls.md) (em inglês).

<a id="artwork-game-info-and-title-music"></a>
## Imagens, info dos jogos e música de título

O HardRPG procura sozinho capas, fundos, logos, capturas de tela e detalhes (ano,
desenvolvedor, descrição) de cada jogo novo, em segundo plano, enquanto está aberto e
conectado. Fontes: Steam, DLsite, VNDB e itch.io funcionam direto; SteamGridDB, IGDB e RAWG
precisam de uma chave gratuita, adicionada em **Ajustes → Info e imagens dos jogos**, onde
as buscas automáticas também podem ser desligadas. Quando nenhuma fonte conhece um jogo, a
própria tela de título dele é usada.

**Triângulo → Trocar imagens e info** busca o jogo de novo e deixa você escolher a capa, o
fundo e o logo entre o que cada fonte encontrou.

**Suas próprias imagens e músicas:** coloque em `ux0:/data/hardrpg/art/<nome do jogo>/`
(o nome do jogo, ou o nome da pasta ou do ZIP). Elas são usadas no lugar das baixadas:

| Arquivo | O que é |
| --- | --- |
| `cover.png` ou `.jpg` | A capa na biblioteca |
| `hero.png` ou `.jpg` | O fundo atrás dela |
| `logo.png` | O logo do título na página de detalhes |
| `shot1.png` … `shot4.png` | Capturas de tela |
| `theme.ogg`, `.mp3` ou `.wav` | Música de título |

Fora isso, a música de título vem do próprio jogo: a faixa que toca na tela de título. Ela
não é baixada. Volume e liga/desliga ficam em **Ajustes → Som**.

<a id="compatibility"></a>
## Compatibilidade

O HardRPG roda jogos de RPG Maker XP, VX, VX Ace, 2000, 2003, Dante 98 e (em alfa inicial)
MV e MZ. Alguns jogos param com um erro de script, e jogos muito pesados podem rodar
devagar.

**Taxa de quadros:** cada versão do RPG Maker tem seu próprio limite de velocidade. Jogos
XP rodam a no máximo **40 fps**, então 40 fps é a velocidade total de um jogo XP; alguns
definem seu próprio limite (Pokémon Uranium vai até 50). Jogos VX, VX Ace, 2000, 2003, MV e
MZ miram até **60 fps** (jogos MV e MZ pesados muitas vezes ficam abaixo de 60 fps no Vita
ou pausam rapidamente ao carregar mapas e recursos pesados). Jogos Dante 98 rodam aos
**56 fps** do PC-98.

**Dá para jogar … no Vita?** Jogos populares, testados num PS Vita de verdade:

| Jogo | Motor | No HardRPG |
| --- | --- | --- |
| To the Moon | XP | ✅ Sim (lentidão em algumas áreas) |
| Finding Paradise (Steam) | XP | ✅ Sim, 35–40 fps |
| LISA: The Painful, LISA: The Joyful | VX Ace | ✅ Sim |
| Ao Oni | XP | ✅ Sim, jogado do início ao fim |
| Ao Oni R | VX Ace | ✅ Sim |
| The Witch's House (original) | VX | ✅ Sim |
| Hylics | VX Ace | ✅ Sim (lento em algumas áreas) |
| BLACK SOULS, BLACK SOULS II | VX Ace | ✅ Sim |
| Hello Charlotte EP1, EP2, EP3 | VX Ace | ✅ Sim, todos jogados do início ao fim |
| Pocket Mirror (edição original de 2016) | VX Ace | 🟡 Roda, partes finais não testadas |
| Mogeko Castle (inglês) | VX Ace | ✅ Sim |
| FNaF b Final Mix | VX Ace | ✅ Sim |
| The Endless Empty | VX Ace | ✅ Sim |
| Red Hood's Woods | VX Ace | ✅ Sim |
| Shin Megami Tensei VX: The Genesis | VX | ✅ Sim |
| N.P.C. Dreams | VX Ace | ✅ Sim |
| Exit Fate | XP | ✅ Sim, jogado do início ao fim |
| The Music Box (Mario) | XP | 🟡 Roda, partes finais não testadas |
| OFF, Ib, Yume Nikki, Flow | 2000/2003 | ✅ Sim, pelo EasyRPG Player embutido |
| Peret em Heru: For the Prisoners | Dante 98 | ✅ Sim, nativamente (OpenDT) |
| Corpse Party (1996, original de PC-98) | Dante 98 | 🟡 Roda em velocidade total com som e salvamento, partes finais não testadas |
| Pokémon Uranium, Pokémon Insurgence | XP (Pokémon Essentials) | 🟡 Roda, progressão não testada |
| Pokémon Infinite Fusion | XP (Pokémon Essentials) | ⛔ Não: precisa de mais memória do que o Vita dá ao jogo |
| Fear & Hunger | MV | 🟡 Roda (alfa inicial; lentidão em áreas e batalhas pesadas, partes finais não testadas) |
| Fear & Hunger 2: Termina | MV | 🟡 Roda (alfa inicial; carregamentos lentos e quedas de quadros em mapas cheios, partes finais não testadas) |
| The Coffin of Andy and Leyley | MV | 🟡 Roda (alfa inicial; travadinhas ocasionais, partes finais não testadas) |
| Felvidek | MV | 🟡 Roda (alfa inicial; vídeos e mapas funcionam, partes finais não testadas) |
| Trench Face | MV | 🟡 Roda (alfa inicial; pausas curtas ao trocar de mapa, partes finais não testadas) |
| Look Outside | MZ | 🟡 Roda (alfa inicial; partes finais não testadas) |
| Saihate Station | MZ | 🟡 Roda (alfa inicial; quedas de quadros em cenas pesadas, partes finais não testadas) |

Um jogo que não está na lista ainda não foi testado. A maioria dos jogos XP, VX, VX Ace,
2000 e 2003 abre, então experimente. A [lista de compatibilidade](../COMPATIBILITY.md)
completa tem notas de cada jogo. Jogou um jogo que não está na lista?
[Conte para a gente](../COMPATIBILITY.md#tested-a-game), mesmo se rodar bem.

> [!NOTE]
> **O suporte a RPG Maker MV e MZ está em testes de alfa inicial.** Os jogos testados abrem
> e dá para jogar, mas nenhum foi jogado do início ao fim ainda, e quedas de quadros, pausas
> no carregamento, limites de memória e incompatibilidades de plugins ainda são comuns.
> Relatórios e jogos salvos de testes MV/MZ são muito bem-vindos.

> [!NOTE]
> **Jogos de Pokémon Essentials** são novos e têm suporte parcial: Pokémon Uranium e
> Pokémon Insurgence rodam, mas alguns mapas e batalhas ficam abaixo do limite de velocidade
> do jogo; Pokémon Infinite Fusion não abre. Outros fangames de Essentials não foram testados.

<a id="something-went-wrong"></a>
## Algo deu errado?

Quando um jogo para com um erro, o HardRPG mostra o erro quando você volta à biblioteca.
Você pode vê-lo de novo em **Ajustes → Histórico de erros** e apertar **Quadrado** para
exportá-lo como arquivo.

Com o **resgate após falha** ligado (o padrão para jogos XP, VX, VX Ace, MV e MZ), abrir o
jogo de novo oferece continuar de onde ele estava na última troca de mapa ou início de
batalha. A cópia fica em `ux0:/data/hardrpg/rescue/` e nunca substitui seus jogos salvos.

Para relatar um problema, [abra uma issue](https://github.com/Asukate/mkxp-z-vita/issues)
e inclua:

- o nome e a versão do jogo (e onde você conseguiu, como Steam),
- o que você estava fazendo quando aconteceu,
- o relatório de erro exportado, se houver.

**Opcional, mas ajuda muito: anexe seu jogo salvo.** Muitos problemas só acontecem num
lugar, depois de certos eventos da história ou com certos itens. Um salvamento de logo antes
do problema permite reproduzi-lo em minutos, em vez de rejogar até o mesmo ponto.

### Onde ficam os jogos salvos

| Jogo | Local dos jogos salvos |
| --- | --- |
| Uma pasta de jogo XP, VX ou VX Ace em `games/` | Dentro da própria pasta do jogo, normalmente `Save01.rxdata`, `Save01.rvdata` ou `Save01.rvdata2` |
| Um jogo ZIP descompactado por um HardRPG anterior | Dentro da cópia descompactada em `ux0:/data/hardrpg/cache/` |
| Um jogo de RPG Maker MV ou MZ | Dentro da pasta `save/` do jogo (ou `www/save/` em versões desktop de MV), normalmente `file1.rpgsave` (MV) ou `file0.rmmzsave` (MZ) |
| Um jogo de RPG Maker 2000/2003 | `ux0:/data/hardrpg/saves/easyrpg/` (arquivos chamados `Save01.lsd` e assim por diante) |
| Um jogo Dante 98 | `ux0:/data/hardrpg/saves/opendt/`, uma pasta por jogo (a imagem de disco não é alterada) |

Alguns jogos salvam numa pasta própria; se não encontrar, mencione isso no relatório.
Versões anteriores de cada salvamento (cópias dos jogos salvos) ficam em
`ux0:/data/hardrpg/save-backups/`, uma pasta por jogo.

### Problemas conhecidos

- Jogos grandes podem demorar para abrir na primeira vez.
- Na primeira vez que uma versão nova do HardRPG abre um jogo, ela prepara os gráficos por
  alguns segundos ("só uma vez").
- Jogos cuja música de título é MIDI não têm música na biblioteca.

<a id="faq"></a>
## Perguntas frequentes

**O PS Vita roda jogos de RPG Maker?**
Sim, com homebrew (HENkaku ou Ensō). O HardRPG roda jogos de RPG Maker XP, VX, VX Ace,
2000, 2003, Dante 98 e (em alfa inicial) MV e MZ. Veja [Instalar](#install).

**Dá para jogar jogos de RPG Maker XP, VX ou VX Ace no Vita?**
Sim. O HardRPG roda esses jogos nativamente, com um interpretador Ruby de verdade, como a
versão de PC do jogo. Jogos empacotados num arquivo `Game.rgssad`, `.rgss2a` ou `.rgss3a`
também funcionam.

**Dá para jogar To the Moon, LISA, Ao Oni, Hylics, BLACK SOULS ou The Witch's House no Vita?**
Sim, todos rodam no HardRPG. Veja a [tabela de jogos populares](#compatibility).

**E os jogos de RPG Maker MV e MZ, como Fear & Hunger, Look Outside ou OMORI?**
O suporte a MV e MZ está disponível em **testes de alfa inicial** a partir da 0.7.0. O
HardRPG roda jogos MV e MZ nativamente num runtime embutido de JavaScript V8 e vitaGL.
Vários jogos já abrem e dá para jogar (incluindo Fear & Hunger, Fear & Hunger 2: Termina,
The Coffin of Andy and Leyley, Felvidek, Trench Face, Look Outside e Saihate Station), mas
nenhum foi jogado do início ao fim ainda, e quedas de quadros, pausas no carregamento e
problemas de plugins ainda são comuns. Outros jogos (como OMORI) ainda não foram verificados
no hardware. Veja a [lista de compatibilidade](../COMPATIBILITY.md) e conte como seus jogos
se comportam.

**É a mesma coisa que o mkxp-vita?**
Não. O mkxp-vita é um fork antigo do mkxp para Vita, sem versões lançadas. O HardRPG é um
port para Vita do mkxp-z, o sucessor mantido do mkxp, com versões regulares que você pode
instalar.

**Qual a diferença para o EasyRPG Player do Vita?**
O EasyRPG Player roda só jogos de RPG Maker 2000 e 2003. O HardRPG inclui o EasyRPG Player
para esses e acrescenta jogos XP, VX, VX Ace, Dante 98 e MV/MZ em alfa, tudo numa biblioteca
com capas, controles por jogo, resgate após falha e o menu do jogo. Seus jogos 2000 e 2003
podem continuar na pasta do EasyRPG: adicione-a com o navegador de pastas.

**Dá para jogar meus jogos de RPG Maker da Steam no Vita?**
Se o jogo foi feito com RPG Maker XP, VX, VX Ace, 2000, 2003, MV ou MZ, sim (com MV e MZ em
testes de alfa inicial). Copie a pasta dele da pasta de instalação da Steam
(`steamapps/common/<jogo>`) para `ux0:/data/hardrpg/games/`. Copie a pasta que tem
`Game.ini`, `RPG_RT.ini` ou `index.html` / `www/`.

**Com qual RPG Maker meu jogo foi feito?**
Olhe na pasta do jogo: `Game.rgssad` ou `Data/*.rxdata` é XP, `.rvdata` é VX, `.rvdata2` ou
`Game.rgss3a` é VX Ace, `RPG_RT.ldb` é 2000/2003, `PLAYER.DAT` ou uma imagem de disco de
PC-98 (`.hdi`, `.fdi`) é Dante 98, `js/rpg_core.js` (na raiz ou dentro de `www/`) é MV, e
`js/rmmz_core.js` é MZ. No HardRPG, **L / R** na biblioteca mostra um motor por vez.

**Onde baixo o HardRPG, e como atualizo?**
Pelo VitaDB Downloader, NeoVitaDB Downloader, VitaForge ou GitHub Releases (veja
[Instalar](#install)). As três lojas do Vita mostram as atualizações e instalam. Pelo
GitHub, instale o VPK novo por cima do antigo.

**Atualizar o HardRPG apaga meus jogos ou jogos salvos?**
Não. Pastas de jogos, jogos salvos e ajustes continuam lá.

**O HardRPG vem com jogos?**
Não. Copie para o Vita jogos que você possui (veja [Adicionar jogos](#add-your-games)).

**Um jogo diz que não encontra o RTP. O que eu faço?**
Instale uma vez o RTP dessa versão do RPG Maker, como em [RTP](#rtp-only-if-a-game-needs-it).
Todo jogo que precisar dele vai encontrá-lo. Jogos de RPG Maker MV e MZ não usam RTP.

**Meu jogo veio em ZIP.**
Descompacte no PC antes e copie a pasta para `games/`. O HardRPG lista jogos em ZIP mas não
os descompacta, porque isso leva minutos no Vita.

**Meus jogos estão em outra pasta.**
Aperte **Start** na biblioteca, vá até essa pasta e aperte **Quadrado**. Os jogos ficam onde
estão.

**Um jogo não abre ou diz que faltam arquivos, mesmo com a pasta parecendo certa.**
Talvez a pasta esteja funda demais. O Vita não consegue abrir arquivos a mais de umas 10
pastas de profundidade a partir de `ux0:`. Mova a pasta do jogo direto para `games/` (veja
[Adicionar jogos](#add-your-games)).

**Dá para usar a tela sensível ao toque?**
Sim. Tocar para andar leva seu personagem até o ponto tocado, e a tela sensível ao toque e
o touchpad traseiro podem funcionar como botões ou teclas. Ligue em
**Triângulo → Ajustes do jogo → Controles**.

**Tem trapaças?**
Sim. Abra o menu do jogo (**L + R + Start**, ou toque em ☰ na borda da tela) e escolha
**Trapaças**: dinheiro, itens, armas e armaduras, níveis do grupo, experiência e atributos,
modo deus, cura, vencer ou sair de uma batalha, velocidade de movimento, teletransporte,
switches e variáveis. Funcionam em jogos XP, VX, VX Ace, MV, MZ e Pokémon Essentials. As
básicas funcionam em quase todo jogo; um jogo que muda o código do próprio RPG Maker pode
não aceitar algumas das outras, e o HardRPG avisa em vez de mudar qualquer coisa. Nada muda
até você confirmar, e salvar no jogo mantém o que as trapaças deram.

**Sobrescrevi um jogo salvo sem querer. Dá para recuperar?**
Sim, com as cópias dos jogos salvos (ligadas por padrão para jogos XP, VX, VX Ace, 2000 e
2003; as cópias para MV e MZ ainda não existem, mas o resgate após falha funciona). Toda
vez que um jogo compatível substitui um salvamento, o HardRPG guarda o antigo fora da pasta
do jogo. Selecione o jogo, aperte **Triângulo → Ajustes do jogo → Jogos salvos**, escolha o
salvamento e a versão a recuperar. O salvamento substituído também é guardado como cópia,
então dá para voltar. As cópias de um jogo removido ficam em
**Ajustes → Cópias dos jogos salvos**; adicione o jogo de novo e os salvamentos voltam.

**Dá para jogar jogos de RPG Maker de PC-98 (Dante 98)?**
Sim. Jogos Dante 98 e Dante 98 II rodam nativamente no port embutido do OpenDT do HardRPG,
na velocidade total do PC-98, com som e salvamento. Coloque a imagem de disco do jogo
(`.hdi`, `.fdi`, `.d88` e parecidos) numa pasta própria dentro de `games/`; não há nada para
extrair. Outros discos de PC-98 rodam no NP2kai embutido. Veja
[Adicionar jogos](#add-your-games).

**Dá para usar o analógico direito ou turbo?**
Sim. Em **Controles**, o analógico direito imita o esquerdo por padrão, ou funciona como
ponteiro de mouse, ou cada direção pode ser qualquer botão ou tecla. Qualquer botão pode ser
um botão turbo que se repete enquanto você segura.

**O texto aparece com quadradinhos, sobreposto ou cortado.**
Provavelmente o jogo quer uma fonte do Windows que ele não inclui. Veja
[Fontes originais dos jogos](#original-game-fonts) para usar sua própria cópia.

**O jogo precisa de uma tecla do teclado, ou pede para digitar um nome.**
Mapeie qualquer tecla do teclado para um botão do Vita em **Controles**
([Ajustes por jogo](#per-game-settings-and-controls)). Para digitar, toque no botão do
teclado na borda esquerda da tela; jogos que pedem texto abrem o teclado sozinhos.

**Um jogo está baixo demais.**
Aumente o **Aumento de volume** (até 400%) nos ajustes de áudio do jogo ou no menu do jogo.

**Um jogo está lento.**
Veja a [lista de compatibilidade](../COMPATIBILITY.md): alguns jogos são conhecidos por
ficar abaixo de 60 fps. Jogos MV e MZ em especial pesam mais na CPU e na memória do Vita, e
podem perder quadros ou pausar rapidamente ao carregar mapas, scripts ou imagens grandes. A
primeira abertura depois de uma atualização prepara os gráficos por alguns segundos.
**L + R** liga o avanço rápido para cenas lentas.

**Um jogo travou. Perdi meu progresso?**
Normalmente não. Com o resgate após falha ligado, abrir o jogo de novo oferece continuar da
última troca de mapa ou batalha. Um salvamento interrompido pela falha mantém o anterior.
Por favor, [relate](#something-went-wrong), com seu jogo salvo se puder.

<a id="screenshots"></a>
## Capturas de tela

Jogos MV e MZ (alfa), num PS Vita com HardRPG 0.7.0:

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

O launcher, num PS Vita com HardRPG 0.7.0:

<table>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-home.png"><img src="../images/screenshots/launcher-home.png" width="420" alt="The HardRPG library on PS Vita"></a><br>
      <sub>A biblioteca</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-details.png"><img src="../images/screenshots/launcher-details.png" width="420" alt="A game's details page in HardRPG"></a><br>
      <sub>Os detalhes de um jogo, com capturas de tela</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-mv-tab.png"><img src="../images/screenshots/launcher-mv-tab.png" width="420" alt="The MV tab of the HardRPG library"></a><br>
      <sub>Uma aba por motor, MV e MZ incluídos</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-filter.png"><img src="../images/screenshots/launcher-filter.png" width="420" alt="The filter panel in HardRPG"></a><br>
      <sub>Ordene e filtre a biblioteca</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-options.png"><img src="../images/screenshots/launcher-options.png" width="420" alt="The options menu of a game in HardRPG"></a><br>
      <sub>Opções de um jogo</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-game-settings.png"><img src="../images/screenshots/launcher-game-settings.png" width="420" alt="Per-game settings in HardRPG"></a><br>
      <sub>Ajustes de cada jogo</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-controls.png"><img src="../images/screenshots/launcher-controls.png" width="420" alt="The controls map in HardRPG"></a><br>
      <sub>Controles numa imagem do Vita</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-resume.png"><img src="../images/screenshots/launcher-resume.png" width="420" alt="The Resume screen in HardRPG"></a><br>
      <sub>Continue de onde parou, mesmo após uma falha</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/launcher-settings.png"><img src="../images/screenshots/launcher-settings.png" width="420" alt="HardRPG settings"></a><br>
      <sub>Ajustes</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-whats-new.png"><img src="../images/screenshots/launcher-whats-new.png" width="420" alt="The What's new screen in HardRPG 0.7.0"></a><br>
      <sub>Novidades, mostradas uma vez após atualizar</sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="../images/screenshots/in-game-keyboard.png"><img src="../images/screenshots/in-game-keyboard.png" width="420" alt="The in-game keyboard over Ao Oni R"></a><br>
      <sub>O teclado na tela, para jogos que pedem digitação</sub>
    </td>
    <td align="center">
      <a href="../images/screenshots/launcher-about.png"><img src="../images/screenshots/launcher-about.png" width="420" alt="The About page in HardRPG"></a><br>
      <sub>Notas da versão</sub>
    </td>
  </tr>
</table>

Mais jogos, capturados num PS Vita com HardRPG 0.3.0:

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

Para desenvolvedores: o [guia de compilação](../BUILDING.md) (em inglês) cobre o container
do VitaSDK, as dependências e o empacotamento do VPK. A
[prévia do launcher no desktop](../LAUNCHER-PREVIEW.md) (em inglês) roda o launcher num PC
para trabalhar rápido na interface.

| Diretório | Para quê |
| --- | --- |
| `src/`, `binding/`, `shader/`, `assets/` | Motor, bindings Ruby, renderizador e recursos embutidos |
| `backends/` | Integração do EasyRPG Player para RPG Maker 2000/2003; runtimes OpenDT (Dante 98) e NP2kai (PC-98); o runtime MV/MZ (`backends/mvmz/`) |
| `launcher/` | Padrões do pacote, scripts carregados nos jogos, recursos do LiveArea |
| `deps/` | Dependências fixadas e seus patches |
| `scripts/`, `ci/` | Compilação, empacotamento, verificação e CI |
| `docs/` | Guias, compatibilidade e imagens do README |

<a id="support-hardrpg"></a>
## Apoie o HardRPG

O HardRPG é grátis e feito por uma só pessoa. Cada correção, melhoria de velocidade e motor
novo leva muitas horas de trabalho, versão após versão. Uma estrela ajuda mais jogadores de
PS Vita a encontrá-lo, e não custa nada. Patrocinar, mesmo com um valor mensal pequeno, paga
o tempo e as ferramentas que trazem mais jogos e motores para o Vita.

<table>
<tr>
<td align="center" width="50%"><a href="https://github.com/Asukate/mkxp-z-vita"><img src="../images/how-to-star.gif" alt="Star"></a><br><b>Estrela:</b> aperte <b>Star</b> no canto superior direito da página do projeto.</td>
<td align="center" width="50%"><a href="https://github.com/sponsors/Asukate"><img src="../images/how-to-sponsor.gif" alt="Sponsor"></a><br><b>Patrocinar:</b> <a href="https://github.com/sponsors/Asukate">github.com/sponsors/Asukate</a>, todo mês ou uma vez só, qualquer valor.</td>
</tr>
</table>

No Vita, os mesmos dois links são códigos QR: abra a página de informações (i, canto
superior direito do launcher) e aperte Triângulo.

<a id="credits-and-licenses"></a>
## Créditos e licenças

O HardRPG é desenvolvido por [Asukate](https://github.com/Asukate).
Feito sobre o [mkxp-z](https://github.com/mkxp-z/mkxp-z) e o mkxp original de Ancurio, com
[EasyRPG Player](https://easyrpg.org/), [OpenDT](https://github.com/MaxSignal/OpenDT) para
jogos Dante 98, [NP2kai](https://github.com/libretro/NP2kai),
[V8](https://v8.dev/) para o runtime MV/MZ, [VitaSDK](https://vitasdk.org/),
[vitaGL](https://github.com/Rinnegatamante/vitaGL) e
[vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) de Rinnegatamante, Ruby e as outras
bibliotecas listadas nos [avisos de terceiros](../../THIRD-PARTY-NOTICES.md).

O motor mantém a licença GPL-2.0-or-later; componentes com GPL v3 e outros termos mantêm
seus avisos e textos de licença. Veja [COPYING](../../COPYING) e [LICENSES/](../../LICENSES/).
Os jogos pertencem a seus respectivos donos.

Ilustração do cabeçalho: [Tokyoship, Wikimedia Commons](https://commons.wikimedia.org/wiki/File:PlayStation_Vita_illustration.svg),
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), modificada com uma imagem de jogo
na tela.
