// SPDX-License-Identifier: GPL-3.0-only
// Quad data is laid out in the host using the public GIMIv8 TextParams and font atlas.
struct Glyph {
    float4 rect;
    float4 texels;
    float4 colour;
};
struct Varying {
    float4 pos : SV_Position;
    float2 texel : TEXCOORD0;
    nointerpolation float4 colour : COLOR0;
};

#ifdef VERTEX_SHADER
StructuredBuffer<Glyph> Glyphs : register(t112);
Varying main(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    const uint corners[6] = {0, 1, 2, 2, 1, 3};
    const uint corner = corners[vertex];
    const float2 uv = float2(corner & 1, corner >> 1);
    const Glyph glyph = Glyphs[instance];
    Varying result;
    result.pos = float4(lerp(glyph.rect.xy, glyph.rect.zw, uv), 0, 1);
    result.texel = lerp(glyph.texels.xy, glyph.texels.zw, uv);
    result.colour = glyph.colour;
    return result;
}
#endif

#ifdef PIXEL_SHADER
Texture2D<float> Font : register(t100);
float4 main(Varying input) : SV_Target0 {
    return input.texel.x < 0 ? input.colour : input.colour * Font.Load(int3(input.texel, 0));
}
#endif
