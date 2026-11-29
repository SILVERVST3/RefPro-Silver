#pragma once

#include "Demucs.h"

// Vocal Balance por IA (HTDemucs).
//  - A thread de áudio só copia amostras para um buffer circular (sem travas, sem alocação).
//  - Janela deslizante: a cada 2 s uma thread de baixa prioridade pega os últimos 3 s, converte para
//    44,1 kHz, separa a voz e mede voz / resto da mix na faixa 250 Hz - 5 kHz, só no miolo da janela
//    (0,5-2,5 s; as bordas não têm contexto). As regiões de 2 s se emendam sem buracos.
//  - 1 thread do ONNX Runtime: ~1,7 s por janela, ou seja ~0,85 núcleo enquanto toca. Primeiro valor
//    em ~5 s; depois atualiza a cada 2 s mostrando o áudio de ~2-4 s atrás. Em CPU lenta o passo
//    aumenta sozinho (sempre pega a janela mais recente). A média segue o "Averaging" do plugin.
class VocalAI : private juce::Thread
{
public:
    VocalAI() : juce::Thread ("RefPro vocal AI")
    {
        ringL.assign ((size_t) ringSize, 0.0f);
        ringR.assign ((size_t) ringSize, 0.0f);
    }

    ~VocalAI() override { shutdown(); }

    void shutdown()
    {
        signalThreadShouldExit();
        notify();
        model->cancel (token);
        stopThread (15000);
    }

    // chamada antes do áudio (prepareToPlay) ou na troca de taxa do modo áudio do sistema
    void prepare (double sr)
    {
        sampleRate.store (sr);
        written.store (0);
        requestReset();
        if (! isThreadRunning() && ! threadShouldExit()) startThread (juce::Thread::Priority::low);
    }

    // thread de áudio
    void push (const float* l, const float* r, int n)
    {
        if (! enabled.load (std::memory_order_relaxed)) return;
        juce::int64 w = written.load (std::memory_order_relaxed);
        for (int i = 0; i < n; ++i, ++w)
        {
            const size_t k = (size_t) (w % ringSize);
            ringL[k] = l[i];
            ringR[k] = r[i];
        }
        written.store (w, std::memory_order_release);
    }

    void requestReset()                      { resetFlag.store (true); notify(); }
    void setAveragingSeconds (float s)       { tau.store (s); }
    void setEnabled (bool b)                 { if (enabled.exchange (b) != b) requestReset(); }
    bool isEnabled() const                   { return enabled.load(); }

    // A IA está em uso (ligada e com o modelo carregado ou ainda carregando)? Se não, o plugin usa o heurístico.
    bool isActive() const                    { return enabled.load() && ! modelFailed(); }
    bool modelFailed() const                 { return modelTried.load() && ! modelOk.load(); }
    juce::String getStatus() const           { return model->getStatus(); }

    std::atomic<float> vocalDb { -6.0f }, vocalConf { 0.0f };
    static constexpr float presentConf = 0.3f;      // vocalConf acima disso = há voz
    // Voz "presente" num trecho: energia da voz > 4% da mix na faixa (-14 dB). Trechos com voz ficam em
    // 0,3-0,7; sem voz, a janela de 3 s ainda vaza ~2% (a de 7,8 s vazava ~0,05%), por isso não dá para usar menos.
    static constexpr double presentRatio = 0.04;
    std::atomic<bool>  hasResult { false };

    // Separa um trecho a 44,1 kHz de 'DemucsModel::segment' amostras e mede, só no miolo
    // [regionStart, regionEnd), as potências da faixa 250 Hz - 5 kHz da voz, do resto e da mix.
    // Devolve false se não deu para separar.
    static bool measureSegment (DemucsModel& m, const float* l, const float* r,
                                double& vocalEnergy, double& restEnergy, double& mixEnergy,
                                DemucsModel::CancelToken* tok = nullptr)
    {
        std::vector<float> vl, vr;
        if (! m.separateVocals (l, r, vl, vr, tok)) return false;
        const int a = DemucsModel::regionStart, n = DemucsModel::regionEnd - DemucsModel::regionStart;
        std::vector<float> rest ((size_t) n);
        vocalEnergy = restEnergy = mixEnergy = 0.0;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* x = (ch == 0 ? l : r) + a;
            const float* v = (ch == 0 ? vl : vr).data() + a;
            for (int i = 0; i < n; ++i) rest[(size_t) i] = x[i] - v[i];
            vocalEnergy += bandEnergy (v, n);
            restEnergy  += bandEnergy (rest.data(), n);
            mixEnergy   += bandEnergy (x, n);
        }
        return true;
    }

    // potência na faixa 250 Hz - 5 kHz (FFT de 4096 pts com Hann, passo de 2048), a 44,1 kHz
    static double bandEnergy (const float* x, int n)
    {
        constexpr int order = 12, N = 1 << order, hop = N / 2;
        static const std::vector<float> win = []
        {
            constexpr int len = 1 << 12;
            std::vector<float> w ((size_t) len);
            for (int i = 0; i < len; ++i) w[(size_t) i] = (float) (0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * i / len));
            return w;
        }();
        const double binHz = (double) DemucsModel::sampleRate / N;
        const int k0 = (int) std::ceil (250.0 / binHz), k1 = (int) std::floor (5000.0 / binHz);
        juce::dsp::FFT fft (order);
        std::vector<float> buf ((size_t) N * 2);
        double e = 0.0;
        for (int s = 0; s + N <= n; s += hop)
        {
            for (int i = 0; i < N; ++i) buf[(size_t) i] = x[s + i] * win[(size_t) i];
            std::fill (buf.begin() + N, buf.end(), 0.0f);
            fft.performFrequencyOnlyForwardTransform (buf.data(), true);
            for (int k = k0; k <= k1; ++k) e += (double) buf[(size_t) k] * buf[(size_t) k];
        }
        return e;
    }

    // reamostragem simples (Lagrange) de 'in' (taxa 'sr') para 'outLen' amostras a 44,1 kHz
    static void resampleTo44k (const float* in, int inLen, double sr, float* out, int outLen)
    {
        if (std::abs (sr - DemucsModel::sampleRate) < 0.5)
        {
            std::copy (in, in + std::min (inLen, outLen), out);
            if (inLen < outLen) std::fill (out + inLen, out + outLen, 0.0f);
            return;
        }
        juce::LagrangeInterpolator li;
        const int used = li.process (sr / DemucsModel::sampleRate, in, out, outLen, inLen, 0);
        juce::ignoreUnused (used);
    }

private:
    static constexpr int ringSize = 1 << 21;            // ~10,9 s a 192 kHz por canal (8 MB no total)
    static constexpr double hopSeconds = (double) (DemucsModel::regionEnd - DemucsModel::regionStart) / DemucsModel::sampleRate;   // 2 s

    void run() override
    {
        double avgV = 0.0, avgR = 0.0, confAvg = 0.0;
        int count = 0;
        juce::int64 lastUsed = 0;
        const int L = DemucsModel::segment;
        std::vector<float> hostL, hostR, segL ((size_t) L), segR ((size_t) L);

        while (! threadShouldExit())
        {
            if (resetFlag.exchange (false))
            {
                avgV = avgR = confAvg = 0.0; count = 0; lastUsed = 0;
                hasResult.store (false); vocalConf.store (0.0f); vocalDb.store (-6.0f);
            }
            if (! enabled.load()) { wait (500); continue; }

            if (! modelTried.load())
            {
                modelOk.store (model->isReady());       // carrega uma vez (alguns segundos, aqui na thread de fundo)
                modelTried.store (true);
            }
            if (! modelOk.load()) { wait (1000); continue; }

            const double sr = sampleRate.load();
            const int need = (int) std::ceil ((double) L * sr / DemucsModel::sampleRate) + 4;
            const juce::int64 hopHost = (juce::int64) (hopSeconds * sr);
            const juce::int64 w = written.load (std::memory_order_acquire);
            if (need > ringSize - 65536 || w < need || (lastUsed > 0 && w - lastUsed < hopHost)) { wait (40); continue; }   // espera áudio novo

            hostL.resize ((size_t) need); hostR.resize ((size_t) need);
            for (int i = 0; i < need; ++i)
            {
                const size_t k = (size_t) ((w - need + i) % ringSize);
                hostL[(size_t) i] = ringL[k];
                hostR[(size_t) i] = ringR[k];
            }
            const double dt = (double) (w - (lastUsed > 0 ? lastUsed : w - need)) / sr;   // tempo coberto desde a última análise
            lastUsed = w;

            double rms = 0.0;
            for (int i = 0; i < need; ++i) rms += 0.5 * ((double) hostL[(size_t) i] * hostL[(size_t) i] + (double) hostR[(size_t) i] * hostR[(size_t) i]);
            if (rms / need < 1.0e-6) continue;          // ~ -60 dBFS: silêncio, não gasta CPU

            resampleTo44k (hostL.data(), need, sr, segL.data(), L);
            resampleTo44k (hostR.data(), need, sr, segR.data(), L);

            double v = 0, r = 0, m = 0;
            const bool ok = measureSegment (*model, segL.data(), segR.data(), v, r, m, &token);
            if (threadShouldExit()) break;
            if (! ok || resetFlag.load()) continue;

            // média: exponencial com o tempo do "Averaging" ou média corrida (música inteira)
            ++count;
            const float t = tau.load();
            double a = 1.0 / count;
            if (t > 0.0f) a = std::max (a, 1.0 - std::exp (-dt / (double) t));
            avgV += a * (v - avgV);
            avgR += a * (r - avgR);
            const double present = (m > 0.0 && v / m > presentRatio) ? 1.0 : 0.0;
            confAvg += (count == 1 ? 1.0 : std::max (a, 0.2)) * (present - confAvg);

            vocalConf.store ((float) confAvg);
            if (avgV > 0.0 && avgR > 0.0)
                vocalDb.store ((float) juce::jlimit (-30.0, 30.0, 10.0 * std::log10 (avgV / avgR)));
            hasResult.store (true);
        }
    }

    juce::SharedResourcePointer<DemucsModel> model;
    DemucsModel::CancelToken token;

    std::vector<float> ringL, ringR;
    std::atomic<juce::int64> written { 0 };
    std::atomic<double> sampleRate { 44100.0 };
    std::atomic<float>  tau { 10.0f };
    std::atomic<bool>   enabled { true }, resetFlag { false }, modelOk { false }, modelTried { false };
};
