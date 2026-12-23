# O que mudou em cada versão

## 1.2.1

**Correções**
- O clipe não derruba mais o FPS do jogo. Antes, com ele ligado, o Windows remontava cada quadro do jogo na placa Intel. No CS2 com V-Sync a 144, em um Victus 15: 142 fps sem gravar, 141 gravando e 135 gravando com a 1.2.0. Em cenas muito pesadas ainda pode haver alguma perda.
- Clipes mais lisos: os quadros seguem o ritmo do monitor. A 60 quadros/s, o clipe sai com 60 a 75; no mesmo teste, foram cerca de 20% a mais que na 1.2.0.

**Bom saber**
- A correção do FPS vale no Windows 11 24H2 ou mais novo. Em versões anteriores e em telas HDR, o app usa a captura antiga, que custa mais FPS.

## 1.2.0

**Melhorias**
- Cerca de um décimo da memória RAM e um quarto do processador da versão anterior: 13 MB e 0,25%, gravando a 60 com a tela em movimento.
- Nada mais roda no motor 3D da placa NVIDIA, que é o do jogo.
- O replay escreve no SSD em blocos grandes e em prioridade baixa, para não atrapalhar os outros programas.
- Clipes de jogo cerca de 34% menores, com perda de qualidade muito pequena.

**Correções**
- O clipe preenche a tela inteira mesmo quando o jogo roda em 4:3. Antes saía com barras pretas.

**Problema conhecido**
- Com o clipe ligado, jogos podem perder FPS em notebooks com duas placas de vídeo. Corrigido na 1.2.1.

## 1.1.0

**Correções**
- Clipes lisos: metade dos quadros saía repetida, e um vídeo de 60 fps parecia 30.
- Mais leve durante o jogo: o app não passa mais na frente dele e usa os núcleos econômicos do processador.

**Novidades**
- Avisos em vidro ao gravar e clipar, com miniatura, jogo e duração.
- Só jogos têm pasta própria; o resto vai para "Área de Trabalho".

## 1.0.0

**Primeira versão**
- Replay: salva o que acabou de acontecer, de 30 segundos a 10 minutos, na área de trabalho ou no jogo.
- Gravação sem limite de tempo. A placa NVIDIA faz o vídeo.
- Volume separado para o microfone e para o som do computador.
- Ícones de microfone, clipe e gravação no canto da tela que você escolher.
- Saturação da tela de 0 a 200%.
- Estatísticas por cima do jogo: FPS, processador, placa de vídeo e memória.
- Busca e instala o driver da NVIDIA, com opção de instalação limpa.
- Atalhos de teclado que você pode trocar.
