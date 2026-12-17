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
    float4 g_border;   // color del borde / relleno (premultiplicado en el shader)
    float4 g_misc;     // x = margen de sombra px, y = radio de esquinas px, z = grosor del borde px
    row_major float4x4 g_world;  // mundo relativo a la cámara (paneles 3D)
    float4 g_cam_fwd;  // xyz = adelante de la cámara
    float4 g_depth;    // x = near, y = far, z = 1 si se ocluye con la escena, w = 1 si invertida
};

Texture2D g_texture : register(t0);
SamplerState g_sampler : register(s0);
#if DEPTH_MS > 1
Texture2DMS<float, DEPTH_MS> g_scene_depth : register(t1);
#else
Texture2D<float> g_scene_depth : register(t1);
#endif

struct VSInput
{
    float3 pos : POSITION;
    float2 uv  : TEXCOORD0;
};

struct PSInput
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float view_z : TEXCOORD1;  // profundidad lineal (m) del fragmento en la vista
};

PSInput VSMain(VSInput input)
{
    PSInput o;
    o.pos = mul(float4(input.pos, 1.0f), g_wvp);
    o.uv = input.uv;
    o.view_z = dot(mul(float4(input.pos, 1.0f), g_world).xyz, g_cam_fwd.xyz);
    return o;
}

// Profundidad lineal (m) de la escena de GTA en este píxel.
float scene_view_z(int2 px)
{
#if DEPTH_MS > 1
    float d = g_scene_depth.Load(px, 0);
#else
    float d = g_scene_depth.Load(int3(px, 0));
#endif
    float n = g_depth.x, f = g_depth.y;
    if (g_depth.w > 0.5f)
        return n * f / max(d * (f - n) + n, 1e-6f);
    return n * f / max(f - d * (f - n), 1e-6f);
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

// Distancia con signo a una caja de esquinas redondeadas centrada en el origen.
float round_box(float2 p, float2 half_size, float r)
{
    float2 q = abs(p) - half_size + r;
    return length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - r;
}

float4 PSMain(PSInput input, bool front : SV_IsFrontFace) : SV_TARGET
{
    // Oclusión con el mundo: lo que GTA dibujó delante (personaje, coches, edificios) tapa
    // el panel como a cualquier objeto del juego.
    if (g_depth.z > 0.5f)
    {
        float zs = scene_view_z(int2(input.pos.xy));
        float zp = input.view_z;
        if (zs < zp - max(0.03f, zp * 0.004f))
            discard;
    }
    uint mode = (uint)(g_params.z + 0.5f);
    // Modo 5: panel 3D visto por detrás (la trasera de un cartel, no la imagen espejada).
    if (mode == 0u && g_misc.w > 0.5f && !front)
        return float4(0.085f, 0.09f, 0.10f, 1.0f);
    // Modo 1: cursor en pantalla (fuera de cualquier ventana). La UV (0,0) es el punto activo.
    if (mode == 1u)
    {
        float2 p = input.uv * 24.0f;
        return arrow_color(p);
    }
    // Modo 2: fondo del escritorio plano (imagen si w = 1; si no, degradado), opaco.
    if (mode == 2u)
    {
        if (g_params.w > 0.5f)
        {
            return float4(g_texture.Sample(g_sampler, input.uv).rgb, 1.0f);
        }
        float2 uv = input.uv;
        float3 c = lerp(float3(0.10f, 0.15f, 0.26f), float3(0.02f, 0.03f, 0.07f), uv.y);
        float2 d = (uv - float2(0.68f, 0.28f)) * float2(1.6f, 2.4f);
        c += float3(0.10f, 0.22f, 0.42f) * 0.55f * exp(-dot(d, d) * 2.0f);
        return float4(c, 1.0f);
    }
    // xy en píxeles respecto al centro del quad (g_tex_size.xy = tamaño del quad en píxeles).
    float2 size = g_tex_size.xy;
    float2 pc = input.uv * size - size * 0.5f;
    // Modo 3: sombra difusa de una ventana (el quad sobresale g_misc.x px por cada lado).
    if (mode == 3u)
    {
        float m = max(g_misc.x, 1.0f);
        float dist = round_box(pc, size * 0.5f - m, g_misc.y);
        float a = saturate(1.0f - dist / m);
        a = a * a * 0.45f;
        return float4(0.0f, 0.0f, 0.0f, a);
    }
    // Modo 4: rectángulo sólido con esquinas redondeadas (barra de tareas, botones).
    if (mode == 4u)
    {
        float dist = round_box(pc, size * 0.5f, g_misc.y);
        float a = g_border.a * saturate(0.5f - dist);
        return float4(g_border.rgb * a, a);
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
        float k = saturate((g_misc.z > 0.0f ? g_misc.z : 4.0f) - edge);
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
