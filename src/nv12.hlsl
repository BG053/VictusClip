// Imagem da tela -> NV12 (BT.709, faixa 16-235), escrito direto em memoria que a CPU le.
// Cada thread cobre 8x2 pontos: 16 bytes de Y e 8 de UV. Croma alinhado a esquerda, como o H.264 espera.
// Depois de mudar: gerar nv12.h de novo (fxc /T cs_5_0 /O3 /Qstrip_debug /Qstrip_reflect /Vn kNv12 /Fh nv12.h nv12.hlsl).
Texture2D<float4> src : register(t0);
SamplerState lin : register(s0);
RWByteAddressBuffer dst : register(u0);
cbuffer C : register(b0) { uint P, H; float2 k; };          // bytes por linha, altura, 1/largura e 1/altura do video
static const float3 cy = float3(.2126, .7152, .0722) * 219. / 255., cu = float3(-.114572, -.385428, .5) * 224. / 255., cv = float3(.5, -.454153, -.045847) * 224. / 255.;
uint pack(float4 v) { uint4 b = uint4(v * 255. + .5); return b.x | b.y << 8 | b.z << 16 | b.w << 24; }
float3 at(float2 p) { return src.SampleLevel(lin, p * k, 0).rgb; }   // esticado ate' encher o quadro
float Y(uint2 p) { return dot(at(p + .5), cy) + 16. / 255.; }
float2 UV(uint2 p) { float3 c = .5 * (at(p + float2(0, 1)) + at(p + float2(1, 1))); return float2(dot(c, cu), dot(c, cv)) + 128. / 255.; }
[numthreads(8, 16, 1)] void main(uint3 id : SV_DispatchThreadID) {
    uint2 p = id.xy * uint2(8, 2); if (p.x >= P || p.y >= H) return;
    uint a = p.y * P + p.x;
    [unroll] for (uint r = 0; r < 2; r++) dst.Store2(a + r * P, uint2(pack(float4(Y(p + uint2(0, r)), Y(p + uint2(1, r)), Y(p + uint2(2, r)), Y(p + uint2(3, r)))), pack(float4(Y(p + uint2(4, r)), Y(p + uint2(5, r)), Y(p + uint2(6, r)), Y(p + uint2(7, r))))));
    dst.Store2((H + p.y / 2) * P + p.x, uint2(pack(float4(UV(p), UV(p + uint2(2, 0)))), pack(float4(UV(p + uint2(4, 0)), UV(p + uint2(6, 0))))));
}
