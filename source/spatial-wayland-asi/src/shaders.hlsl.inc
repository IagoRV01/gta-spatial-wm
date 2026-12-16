// shaders.hlsl.inc — HLSL embebido; se compila en tiempo de ejecución con D3DCompile
// (vs_4_0 / ps_4_0 para máxima compatibilidad con DXVK y el d3dcompiler de Proton).
#pragma once

static const char kSpatialShaderSource[] = R"HLSL(
cbuffer PanelConstants : register(b0)
{
    row_major float4x4 g_wvp;
    float4 g_cursor;   // xy = UV del cursor, z = escala del cursor, w = 1 si visible
    float4 g_params;   // x = opacidad, y = resaltado (bit0 apuntado, bit1 foco), z = modo, w = textura opaca
    float4 g_tex_size; // xy = tamaño de la textura en píxeles, zw = 1/tamaño
    float4 g_border;   // color del borde (premultiplicado en el shader)
};

Texture2D g_texture : register(t0);
SamplerState g_sampler : register(s0);

struct VSInput
{
    float3 pos : POSITION;
    float2 uv  : TEXCOORD0;
};

struct PSInput
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

PSInput VSMain(VSInput input)
{
    PSInput o;
    o.pos = mul(float4(input.pos, 1.0f), g_wvp);
    o.uv = input.uv;
    return o;
}

// Distancia con signo (en píxeles de cursor) al triángulo de la flecha; > 0 dentro.
float edge_distance(float2 p, float2 a, float2 b)
{
    float2 e = b - a;
    float2 q = p - a;
    return -(e.x * q.y - e.y * q.x) / length(e);
}

float arrow_distance(float2 p)
{
    const float2 a = float2(0.0f, 0.0f);
    const float2 b = float2(0.0f, 17.0f);
    const float2 c = float2(12.0f, 12.0f);
    return min(min(edge_distance(p, a, b), edge_distance(p, b, c)), edge_distance(p, c, a));
}

// Flecha blanca con contorno negro, alfa premultiplicado.
float4 arrow_color(float2 p)
{
    float d = arrow_distance(p);
    float alpha = saturate((d + 1.6f) * 1.5f);
    float white = saturate(d * 1.5f);
    return float4(white.xxx * alpha, alpha);
}

float4 PSMain(PSInput input) : SV_TARGET
{
    // Modo 1: cursor en pantalla (fuera de cualquier ventana). La UV (0,0) es el punto activo.
    if (g_params.z > 0.5f)
    {
        float2 p = input.uv * 24.0f;
        return arrow_color(p);
    }

    float4 color = g_texture.Sample(g_sampler, input.uv);
    if (g_params.w > 0.5f)
    {
        color.a = 1.0f;
    }
    color *= g_params.x;

    // Borde de resaltado (4 px de textura).
    uint highlight = (uint)(g_params.y + 0.5f);
    if (highlight != 0u)
    {
        float2 px = input.uv * g_tex_size.xy;
        float edge = min(min(px.x, g_tex_size.x - px.x), min(px.y, g_tex_size.y - px.y));
        float k = saturate(4.0f - edge);
        float4 border = float4(g_border.rgb * g_border.a, g_border.a);
        color = lerp(color, border, k);
    }

    // Cursor virtual sobre la superficie apuntada.
    if (g_cursor.w > 0.5f)
    {
        float2 p = (input.uv - g_cursor.xy) * g_tex_size.xy / max(g_cursor.z, 0.01f);
        if (p.x > -3.0f && p.y > -3.0f && p.x < 16.0f && p.y < 21.0f)
        {
            float4 arrow = arrow_color(p);
            color = arrow + color * (1.0f - arrow.a);
        }
    }
    return color;
}
)HLSL";
