#pragma once

#include "Common.h"

#include <memory>
#include <mutex>
#include <vector>

// Separação de fontes com HTDemucs (Meta, licença MIT) rodando no ONNX Runtime (Microsoft, licença MIT).
//
//  - O núcleo da rede vem de tools/export_demucs_onnx.py (htdemucs_3s.onnx); a STFT de entrada e a
//    iSTFT de saída são feitas aqui, reproduzindo exatamente HTDemucs._spec / _ispec.
//  - O runtime (refpro_onnxruntime.dll) e o modelo são carregados em tempo de execução, a partir
//    da pasta do plugin (Contents/x86_64-win e Contents/Resources) ou do .exe do app. Se faltarem,
//    isReady() devolve false e o plugin usa o detector de voz heurístico.
//  - Uma única instância é compartilhada por todas as cópias do plugin no processo
//    (juce::SharedResourcePointer<DemucsModel>): o modelo é carregado uma vez só.
class DemucsModel
{
public:
    static constexpr int sampleRate  = 44100;
    // Janela curta de 3 s (o treino usou 7,8 s): ~4x menos CPU por janela. As bordas não têm contexto,
    // então só o miolo [regionStart, regionEnd) é medido (erro ~0,5 dB contra a janela de 7,8 s).
    static constexpr int segment     = 132300;                    // 3 s
    static constexpr int regionStart = 22050;                     // 0,5 s
    static constexpr int regionEnd   = 110250;                    // 2,5 s
    static constexpr int nfft        = 4096;
    static constexpr int hop         = 1024;
    static constexpr int bins        = nfft / 2;                  // o bin de Nyquist é descartado
    static constexpr int frames      = (segment + hop - 1) / hop; // 130
    static constexpr int numSources  = 4;                         // drums, bass, other, vocals
    static constexpr int vocalsIndex = 3;

    DemucsModel();
    ~DemucsModel();

    // Carrega runtime + modelo na primeira chamada (pode levar alguns segundos). Thread-safe.
    bool isReady();
    juce::String getStatus() const;

    // Permite interromper uma inferência em andamento a partir de outra thread.
    struct CancelToken
    {
        std::mutex lock;
        void* runOptions = nullptr;   // OrtRunOptions* enquanto uma inferência roda
        bool  cancelled  = false;
    };
    void cancel (CancelToken&);

    // mix: 2 canais x 'segment' amostras a 44,1 kHz -> voz (2 x 'segment'). Bloqueia por alguns segundos.
    bool separateVocals (const float* l, const float* r, std::vector<float>& vocL, std::vector<float>& vocR,
                         CancelToken* token = nullptr);

    // STFT / iSTFT idênticas às do HTDemucs (públicas para os testes).
    //  spec : x[length] -> re/im [bins x frames], índice f * frames + t
    //  ispec: re/im [bins x frames] -> out[length]
    static void spec  (const float* x, int length, std::vector<float>& re, std::vector<float>& im);
    static void ispec (const float* re, const float* im, int length, float* out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
