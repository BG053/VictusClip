# VictusClip

**Criado e desenvolvido por [BG053](https://github.com/BG053).**

Um substituto leve para o NVIDIA App em notebooks: replay instantâneo, gravação, saturação da tela, estatísticas ao vivo e atualização de drivers. Um único .exe, sem conta e sem telemetria.

**Grava a área de trabalho em notebook híbrido.** Nesses notebooks a tela pertence à placa Intel, e a gravação da área de trabalho do NVIDIA App não funciona. O VictusClip captura pela placa que controla a tela e codifica no NVENC da NVIDIA.

![VictusClip](docs/painel.png)

> Projeto pessoal, sem ligação com NVIDIA, Intel ou HP.

## Instalar

Baixe o **VictusClip-Setup** em [Releases](https://github.com/BG053/VictusClip/releases/latest). Precisa de Windows 10 2004 ou mais novo e de uma placa NVIDIA com NVENC. O painel usa o WebView2, que já vem no Windows 11; sem ele, abre uma versão simples.

O que melhorou em cada versão está em [O que mudou](CHANGELOG.md) e na página de cada uma, em [Releases](https://github.com/BG053/VictusClip/releases).

## Atalhos

Todos podem ser trocados no painel (engrenagem, Configurações): clique no atalho e aperte a tecla nova.

| Padrão | O que faz |
|---|---|
| Ctrl + Alt + F10 | Salva o clipe |
| Alt + F9 | Inicia ou para a gravação |
| Alt + Shift + F10 | Liga ou desliga o replay |
| Alt + Z | Abre ou fecha o painel (clicar fora também fecha) |
| Ctrl + Alt + M | Liga ou desliga o microfone |
| Alt + R | Mostra ou esconde as estatísticas |

Alguns coincidem com os do NVIDIA App. Com ele aberto, esses ficam ocupados; o VictusClip assume sozinho quando ele fecha.

## O que tem

- **Áudio:** volume separado do microfone e do computador nos clipes, de 0 a 200%.
- **Indicadores:** ícones de microfone, clipe e gravação no canto da tela que você escolher.
- **Avisos:** cartão de vidro com a miniatura, o jogo e a duração ao salvar. Desenhado pelo próprio app, sem abrir o painel.
- **Captura:** clipes de 30 s a 10 min e gravação sem limite, em MP4 (H.264 e AAC), de 30 a 144 quadros/s. O ritmo acompanha o do monitor: a 60, o clipe sai com 60 a 75. Se o PC desligar no meio, o que já foi gravado continua legível. Cada jogo tem sua pasta; o resto vai para "Área de Trabalho".
- **Tela:** saturação de 0 a 200% no hardware de vídeo. Não altera a cor dos clipes.
- **Estatísticas:** FPS (atual, 1% pior e 1% melhor), CPU (uso, núcleos, clock, temperatura), GPU, VRAM e RAM por cima do jogo. Usa os eventos do Windows, sem injetar nada no jogo. O Windows exige uma permissão, dada uma vez pelo instalador ou pelo painel. Não aparece sobre jogos em tela cheia exclusiva; use "tela cheia em janela" nas opções do jogo.
- **Driver:** consulta o site da NVIDIA, baixa, confere a assinatura digital e instala. Opções de instalação limpa e de instalar só o driver, sem o NVIDIA App.

## Consumo medido

Victus 15 (i5-13420H, RTX 3050 6GB), durante uma partida de CS2 com o replay ligado em 1080p a 60 quadros/s, painel fechado e estatísticas desligadas:

| | Uso |
|---|---|
| RAM do processo | 18 MB (30 MB contando o que é compartilhado com outros programas) |
| CPU | 0,9% do total |
| RTX 3050 | codificador de vídeo, cópia da imagem e 19 MB de VRAM; nada no motor 3D, que é o do jogo |
| GPU Intel | cerca de 13% a mais do que sem gravar, para o Windows entregar a imagem e o app converter |

No CS2 (tela cheia em janela, V-Sync a 144), alternando 8 vezes entre gravar e não gravar durante a partida: 142 fps sem gravar e 141 gravando. Em cenas muito pesadas a diferença pode ser maior.

No Windows 11 24H2 ou mais novo, a tela é capturada pelo Windows.Graphics.Capture com ritmo limitado, e o jogo continua indo direto para o monitor. Em versões anteriores e em telas HDR, a captura é pela duplicação da tela, que em notebook híbrido faz o Windows remontar cada quadro do jogo e custa mais fps. `capturaAntiga=1` no `config.ini` força esse modo.

O replay fica em um arquivo temporário no SSD, escrito em blocos de 1 MB e em prioridade baixa; some ao fechar o app. O painel só ocupa memória enquanto está aberto (cerca de 200 MB, do Edge embutido).

## Compilar

Instale o [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) em `%LOCALAPPDATA%\Programs\llvm-mingw` (ou aponte `LLVM_MINGW`) e o Node.js, e rode `build.cmd`. A interface fica em `ui/`; depois de mexer nela, rode `npm run build` lá dentro antes. O cabeçalho da Intel (IGCL) é baixado na primeira compilação por causa da licença dele.

`VictusClip.exe --test 10 C:\pasta --sync` grava 10 s com um padrão de teste para conferir a sincronia entre som e imagem.

## Licença

MIT. `third_party/nvEncodeAPI.h` é da NVIDIA, também sob MIT. O painel usa o [Liquid Glass UI](https://liquidglass.onemorethink.dev) (MIT) e o Microsoft Edge WebView2 (licença em `third_party/webview2`).
