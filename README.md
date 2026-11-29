# RefPro SILVER (VST3 · Windows · REAPER)

Plugin de análise de equilíbrio tonal inspirado no iZotope Tonal Balance Control 3.
O áudio passa intacto; o plugin só mede.

## Recursos
- Interface em tema **prata** com texto azul-marinho (painel de alvos e controles do EQ dinâmico na barra lateral, gráfico com regiões Low / Low-Mid / High-Mid / High, medidores embaixo)
- Curva de referência **All-Purpose** com faixa de tolerância
- Medidores de Análise: **Vocal Balance**, **Dynamics**, **Stereo Width**
- **Loudness (LUFS)** segundo ITU-R BS.1770-4 / EBU R128: *Momentary* (400 ms), *Short-term* (3 s) e *Integrated* (gate absoluto -70 LUFS + relativo -10 LU). Conferido com os casos 1-4 do EBU Tech 3341 (erro ≤ 0,03 LU em 44,1/48/96 kHz). Mede no mesmo ponto da análise (Pre/Post-EQ) e também no modo áudio do sistema; *Reset analysis* zera o Integrated
- **Correlation**: correlação estéreo de -1 (fase invertida) a +1 (mono); bolinha = valor instantâneo (~300 ms), traço = média da análise inteira (com *Extra Meters* o número aparece embaixo). A metade negativa fica em âmbar porque indica problema de fase / cancelamento em mono
- **Equalizador de 10 bandas** (Bell, Low/High Shelf, Low/High Cut, Notch): dois cliques no gráfico criam uma banda, arraste o nó (freq/ganho), roda do mouse muda o Q, clique direito abre o menu. Botão *Equalizer* liga/desliga; na engrenagem, escolha analisar Pre-EQ ou Post-EQ
- **Leveled View** (3º botão do cabeçalho): o alvo vira a linha de 0 dB e a música aparece como desvio dele; os nós do EQ usam a mesma escala, então dá para "empurrar" a curva até a linha 0
- **Biblioteca de alvos**: busca, filtro de favoritos (coração), clique direito para favoritar, renomear, exportar ou apagar, até 32 alvos
- **Blend**: o alvo "Blend" mistura dois alvos (A e B) com um controle de proporção, ao vivo
- **Importar/exportar alvos** (`.rptarget`, JSON) e **analisar arquivos de áudio** (botão `...` ao lado da busca): analisa vários arquivos ou uma pasta (WAV, AIFF, FLAC, OGG, MP3) e cria um alvo com a média das curvas; com 3 arquivos ou mais, a tolerância vem do desvio entre eles. Para criar alvos de gênero, aponte a pasta com músicas de referência
- **EQ de 10 bandas, recursos extras**: bandas **dinâmicas** (botão Dyn: Thresh e Ratio; corte ou boost só quando o nível da banda passa do limiar), cortes de **12/24/36/48 dB/oit**, modo **Stereo/Mid/Side** por banda, **Solo** da banda, **ganho de saída** do EQ e comparação **A/B**
- **EQ dinâmico automático (botão Dynamic)**: 31 bandas de 1/3 de oitava que seguem a curva de referência, cortando o que passa da tolerância e **acentuando o que está abaixo dela**. Sem latência. Ordem do sinal: EQ estático → EQ dinâmico
  - *Amount* (% do excesso corrigido), *Max Cut*, *Max Boost* (padrão +3 dB), *Tolerance* (folga extra), *Speed* (média de 1,5 / 3 / 6 s)
  - *Adapt* (0-100%): 0 = curva fixa. Quanto maior, mais a referência absorve o caráter **amplo** da música (inclinação/brilho geral, ~2,7 oitavas) e só desvios estreitos (picos e buracos) são corrigidos. A referência adaptada aparece tracejada no gráfico
  - A âncora de nível usa a **mediana** dos desvios (um pico isolado não desloca a referência inteira)
  - Piso de ruído: não acentua bandas com quase nenhum sinal
  - *Level Comp*: ganho automático (até ±6 dB) que mantém o volume geral estável
  - Display: faixa "Dynamic EQ (dB)" com cortes para baixo (laranja) e boosts para cima (azul-esverdeado), mais a curva do ganho total em laranja. Os limites de frequência (Dynamic Low/High Limit) ficam nos parâmetros do plugin no REAPER
- **Auto ±2 dB (Vocal Balance)**: botão sob o medidor. Quando o nível da voz sai da faixa ótima (±1,5 dB do alvo), aplica até ±2 dB de correção no canal **centro (mid)** da região vocal (~300 Hz-3,5 kHz), com ataque lento (1,5 s) e release de 3 s. Só atua quando há voz detectada. A medição vem do detector antes da correção (sem realimentação). O limite (*Vocal Auto Max*) é um parâmetro do plugin. Ordem do sinal: EQ estático -> EQ dinâmico -> ajuste da voz
- **Vocal Balance com IA (HTDemucs)**: a voz é separada da mix por rede neural (HTDemucs da Meta, licença MIT, rodando no ONNX Runtime da Microsoft) e o medidor compara voz ÷ resto da mix na faixa 250 Hz-5 kHz. Selo **AI** ao lado do título quando está em uso.
  - **Janela deslizante**: a cada 2 s uma thread de baixa prioridade separa os últimos 3 s e mede só o miolo (0,5-2,5 s), então as medidas se emendam sem buracos. O primeiro valor aparece em ~5 s (antes: ~15 s) e depois atualiza a cada 2 s (antes: 12-15 s), mostrando o áudio de ~2-4 s atrás. Antes do primeiro resultado aparece *Analyzing vocals (AI)...*. A média segue o *Averaging* (ou a música inteira). Silêncio não gasta CPU
  - Custo: ~1,7 s de CPU (1 núcleo) por janela, ou seja ~0,85 núcleo enquanto toca. Em CPU lenta o passo aumenta sozinho
  - Precisão: a janela de 3 s erra em média ~0,5 dB por medida de 2 s contra a janela de treino de 7,8 s (média da música: ≤ 0,4 dB), medido em 4 músicas
  - Funciona no DAW e no modo áudio do sistema. *Analyze audio files* mede 10 janelas de 3 s em cada arquivo (5% a 95%)
  - Cada alvo guarda **duas** medidas da voz: a da IA (`vocalAI` no `.rptarget`) e a heurística (`vocal`). Elas não são intercambiáveis (nos testes a diferença variou de 0,2 a 10 dB, e o heurístico às vezes nem detecta uma voz evidente), então a IA só é usada contra alvos que têm o valor da IA: All-Purpose, alvos do TBC e alvos novos de *Capture* / *Analyze*. Alvos antigos continuam com o heurístico (sem o selo AI) até serem recriados
  - O alvo de voz da IA no All-Purpose (-1 dB) é provisório: vem de um único master comercial (-0,6 dB). Para um alvo confiável, analise as suas referências com *Analyze audio files*
  - Liga/desliga em ⚙ → *AI vocal detection (Demucs)* (parâmetro *Vocal AI*). Sem o runtime ou o modelo, o item mostra o motivo e o plugin usa o heurístico
  - O **Auto ±2 dB** continua usando o detector heurístico (a IA tem segundos de atraso, lenta demais para um ajuste contínuo)
- **Vocal Balance** heurístico (sem IA, usado quando a IA está desligada ou indisponível): considera só o que está no centro estéreo, com espectro tonal e modulação silábica (1,2-8 Hz), comparando a voz com o resto da mix. Mostra "No vocal detected" quando não encontra voz
- **Capture**: salva a curva média atual como novo alvo (até 8, gravados no projeto)
- Visualização em curva ou barras, médias de 3 s / 10 s / 30 s / música inteira (menu da engrenagem)
- Extra Meters: curva rápida + valores numéricos em dB
- **Importar alvos do Tonal Balance Control**: botão *...* → *Import target file* aceita os `.json` de alvo do TBC 2/3 que você já tem instalado (ex.: `C:\Program Files\iZotope\Tonal Balance Control 3\Target Curves\Pop.json`; pode selecionar vários). O espectro por bin de FFT é integrado nas mesmas bandas de 1/3 de oitava do analisador, então o alvo fica na mesma escala das capturas; a faixa low/high do TBC vira a faixa de tolerância (limitada a ±6 dB). O arquivo não traz Dynamics / Width / Vocal, então esses alvos usam os valores padrão. Nenhuma curva da iZotope é embutida no plugin

## Compilar no GitHub
1. Crie um repositório e envie todo o conteúdo desta pasta (inclusive `.github/`).
2. Abra a aba **Actions** → *Build RefPro SILVER* (roda a cada push, ou use *Run workflow*).
3. Ao terminar, baixe o artefato **RefPro-SILVER-VST3-Windows**.

O workflow também exporta o modelo de IA (`tools/export_demucs_onnx.py`: baixa o HTDemucs pré-treinado, exporta o núcleo da rede para ONNX e quantiza as camadas lineares em int8, ~110 MB; fica em cache) e baixa o ONNX Runtime 1.32.0 do NuGet (hash SHA-256 conferido). Compilando localmente:

```
python tools/export_demucs_onnx.py build/htdemucs_3s.onnx      # requisitos no topo do script
cmake -B build -G "Visual Studio 17 2022" -A x64 -DREFPRO_DEMUCS_MODEL=build/htdemucs_3s.onnx
cmake --build build --config Release --target RefProSilver_VST3 RefProSilver_Standalone
```

`-DREFPRO_ORT_DIR=<pacote NuGet extraído>` evita o download do runtime; `-DREFPRO_VOCAL_AI=OFF` compila sem IA. O bundle `.vst3` leva `refpro_onnxruntime.dll` (em `Contents/x86_64-win`), `htdemucs_3s.onnx` e as licenças (em `Contents/Resources`); o app leva os mesmos arquivos ao lado do `.exe`.

## Instalar no REAPER
1. Copie a pasta `RefPro SILVER.vst3` inteira (com `Contents/Resources`) para `C:\Program Files\Common Files\VST3\`.
2. REAPER → Options → Preferences → Plug-ins → VST → **Re-scan**.
3. Coloque o plugin no **Master** (ou no canal a analisar), por último na cadeia.

## Ajustes
- Curva All-Purpose: `Source/Targets.h` (pontos freq / dB / tolerância).
- Alvos de Dynamics (PSR) e Stereo Width: campos `psr` e `widthDb` do mesmo arquivo.

## Observações
- A curva All-Purpose é uma aproximação original, não são dados da iZotope. Para referências reais, toque uma faixa que você admira e use **Capture**.
- Não inclui: EQ embutido, app standalone, Target Blender, controle remoto de outros EQs.
- Vocal Balance, Dynamics e Stereo Width são estimativas próprias, não os algoritmos da iZotope. Vocal Balance: nível da voz (centro + tonal + silábico) vs. resto da mix; Dynamics: pico ÷ RMS de 3 s; Stereo Width: energia Side ÷ Mid.
- O ajuste automático da voz age no centro estéreo inteiro naquela faixa (voz, mas também caixa, base, etc.); não separa a voz como um stem. Se a voz estiver muito baixa para ser detectada, ele não atua.
- Licenças de terceiros: HTDemucs (MIT, Meta) e ONNX Runtime (MIT, Microsoft), em `licenses/` e dentro do bundle (`Contents/Resources/licenses`).
- Limite do Vocal Balance heurístico: instrumento tonal exatamente no centro com notas bem separadas pode ser confundido com voz. O alvo padrão (-6 dB) é ajustável em `Source/Targets.h` (`vocalDb`); o **Capture** grava o valor medido numa faixa de referência.
- O EQ dinâmico usa um detector próprio (média de 1,5 / 3 / 6 s) que mede o sinal antes do corte, para não corrigir a própria correção. Sem latência. Se soar "vivo" demais ou "achatado", ajuste Amount e Max Cut.
- O EQ, o EQ dinâmico e o novo Vocal Balance foram testados só com sinais sintéticos e compilação no Linux; teste no REAPER antes de usar em trabalho final.

## Aplicativo (.exe) — analisar Spotify / YouTube

Além do `.vst3`, o workflow do GitHub agora gera o artefato **RefPro-SILVER-App-Windows**
(`RefPro SILVER.exe`).

1. Abra o `.exe`, toque música no Spotify, YouTube ou navegador.
2. Clique na engrenagem → **Analyze system audio (Spotify / YouTube)**.
3. O app mede o áudio que sai pelo dispositivo de saída padrão do Windows (loopback WASAPI) e mostra
   Tonal Balance, Vocal Balance, Dynamics e Stereo Width. Nada é gravado ou salvo.
4. Use "Capture" para guardar a curva como alvo e `.rptarget` para exportar.

Observações:
- É só **medição**: o EQ e o EQ dinâmico não alteram o som do Spotify (a saída do app fica muda).
- Se você trocar de fones/alto-falantes, o app reabre a captura sozinho em ~1 s.
- Ajuste o volume do player normalmente; a análise é relativa e não depende do volume do Windows
  na maioria dos drivers (o loopback pega o sinal antes do volume mestre, mas isso varia).
- Se o dispositivo estiver em modo exclusivo (alguns DACs/ASIO), o loopback não funciona.
- Streaming com DRM não bloqueia o loopback de saída do Windows, mas respeite os termos de uso dos serviços.
