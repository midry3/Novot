#pragma once

Texture2D<float4> Texture0 : register(t0, space2);
SamplerState Sampler0 : register(s0, space2);

struct PS_INPUT
{
    float4 Diffuse : COLOR0;
    float2 UV : TEXCOORD0;
};


