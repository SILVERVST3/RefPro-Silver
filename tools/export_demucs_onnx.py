"""Exporta o núcleo do HTDemucs (sem STFT/iSTFT) para ONNX, com int8 nas camadas lineares.

Uso:  pip install torch --index-url https://download.pytorch.org/whl/cpu
      pip install julius einops openunmix pyyaml tqdm onnx onnxruntime onnxscript
      pip install demucs==4.1.0 --no-deps
      python tools/export_demucs_onnx.py build/htdemucs_3s.onnx [segundos=3]

Janela curta (3 s = 132300 amostras @ 44,1 kHz) em vez do segmento de treino de 7,8 s: o plugin separa
uma janela deslizante a cada 2 s e só usa o miolo dela (as bordas sem contexto são descartadas).
Medido contra a janela de 7,8 s: erro médio ~0,4 dB no Vocal Balance, ~4x menos CPU por janela.

Entradas : mix [1, 2, L]  (L = segundos * 44100 amostras)
           mag [1, 4, 2048, T]  (STFT complexa da mistura, re/im como canais; T = ceil(L/1024))
Saídas   : zspec [1, 4 fontes, 4, 2048, T]  espectro complexo de cada fonte (re/im como canais)
           xt    [1, 4 fontes, 2, L]         ramo temporal de cada fonte
Fonte final = xt + iSTFT(zspec), feito em Source/Demucs.cpp.
Modelo: htdemucs (Meta, licença MIT; ver licenses/Demucs-LICENSE.txt).
"""
import math, sys
import torch
from einops import rearrange
from demucs.pretrained import get_model


class Core(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m

    def forward(self, mix, mag):
        m = self.m
        x = mag
        B, C, Fq, T = x.shape
        mean = x.mean(dim=(1, 2, 3), keepdim=True)
        std = x.std(dim=(1, 2, 3), keepdim=True)
        x = (x - mean) / (1e-5 + std)

        xt = mix
        meant = xt.mean(dim=(1, 2), keepdim=True)
        stdt = xt.std(dim=(1, 2), keepdim=True)
        xt = (xt - meant) / (1e-5 + stdt)

        saved, saved_t, lengths, lengths_t = [], [], [], []
        for idx, encode in enumerate(m.encoder):
            lengths.append(x.shape[-1])
            inject = None
            if idx < len(m.tencoder):
                lengths_t.append(xt.shape[-1])
                tenc = m.tencoder[idx]
                xt = tenc(xt)
                if not tenc.empty:
                    saved_t.append(xt)
                else:
                    inject = xt
            x = encode(x, inject)
            if idx == 0 and m.freq_emb is not None:
                frs = torch.arange(x.shape[-2], device=x.device)
                emb = m.freq_emb(frs).t()[None, :, :, None].expand_as(x)
                x = x + m.freq_emb_scale * emb
            saved.append(x)

        if m.crosstransformer:
            if m.bottom_channels:
                b, c, f, t = x.shape
                x = rearrange(x, "b c f t-> b c (f t)")
                x = m.channel_upsampler(x)
                x = rearrange(x, "b c (f t)-> b c f t", f=f)
                xt = m.channel_upsampler_t(xt)
            x, xt = m.crosstransformer(x, xt)
            if m.bottom_channels:
                x = rearrange(x, "b c f t-> b c (f t)")
                x = m.channel_downsampler(x)
                x = rearrange(x, "b c (f t)-> b c f t", f=f)
                xt = m.channel_downsampler_t(xt)

        for idx, decode in enumerate(m.decoder):
            skip = saved.pop(-1)
            x, pre = decode(x, skip, lengths.pop(-1))
            offset = m.depth - len(m.tdecoder)
            if idx >= offset:
                tdec = m.tdecoder[idx - offset]
                length_t = lengths_t.pop(-1)
                if tdec.empty:
                    pre = pre[:, :, 0]
                    xt, _ = tdec(pre, None, length_t)
                else:
                    skip = saved_t.pop(-1)
                    xt, _ = tdec(xt, skip, length_t)

        S = len(m.sources)
        x = x.view(B, S, -1, Fq, T)
        x = x * std[:, None] + mean[:, None]
        L = mix.shape[-1]
        xt = xt.view(B, S, -1, L)
        xt = xt * stdt[:, None] + meant[:, None]
        return x, xt


def main(out_path, seconds=3.0):
    import os, tempfile
    from onnxruntime.quantization import quantize_dynamic, QuantType
    from onnxruntime.quantization.shape_inference import quant_pre_process

    torch.backends.mha.set_fastpath_enabled(False)   # o atalho nativo de atenção não exporta para ONNX
    bag = get_model("htdemucs")
    m = bag.models[0].eval()
    L = int(round(seconds * m.samplerate))
    T = int(math.ceil(L / m.hop_length))
    assert (m.samplerate, m.nfft, m.hop_length) == (44100, 4096, 1024), "parâmetros diferentes de Source/Demucs.h"
    assert L <= int(m.segment * m.samplerate), "janela maior que o segmento de treino"
    assert m.sources == ["drums", "bass", "other", "vocals"]
    core = Core(m).eval()
    mix = torch.randn(1, 2, L) * 0.1
    mag = torch.randn(1, 4, m.nfft // 2, T) * 0.1

    with tempfile.TemporaryDirectory() as tmp:
        fp32 = os.path.join(tmp, "core.onnx")
        pre = os.path.join(tmp, "core_pre.onnx")
        with torch.no_grad():
            torch.onnx.export(core, (mix, mag), fp32, input_names=["mix", "mag"],
                              output_names=["zspec", "xt"], opset_version=17, dynamo=False,
                              do_constant_folding=True)
        # int8 só nas camadas lineares (MatMul/Gemm): -33% de tamanho, erro da voz ~ -46 dB.
        # Quantizar as convoluções estraga a separação.
        quant_pre_process(fp32, pre, skip_symbolic_shape=True)
        quantize_dynamic(pre, out_path, weight_type=QuantType.QInt8, op_types_to_quantize=["MatMul", "Gemm"])
    print("ok", out_path, "L", L, "T", T, "sources", m.sources)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "htdemucs_3s.onnx", float(sys.argv[2]) if len(sys.argv) > 2 else 3.0)
