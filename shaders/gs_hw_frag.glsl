// TS2 own renderer, hybrid path: fragment shader = the exact GS pixel pipeline of gs_raster.comp (same functions), evaluated
// at the fragment's own position in PS2 pixels. Coverage and the depth compare come from the hardware.
// Prepended at build: #version, SSK/HIRES defines, #define HW_FRAG, gs_common.glsl, gs_raster.comp.
flat in uint v_p;
#ifdef HW_VARY
noperspective in vec3 v_w;   // 19 Dec 2026: barycentric weights from the rasterizer (gs_hw_vert.glsl)
flat in vec4 v_g01;
flat in vec2 v_g2;
#endif
layout(location = 0) out vec4 o_col;
#ifndef HW_NOZC
layout(location = 1) out float o_z;   // 17 Dec 2026: depth copy (R32F) for the sync with GS memory
#endif
#ifndef HW_FBFETCH
uniform float u_scale;    // N (real resolution factor)
#endif
uniform uint u_atMode;    // 17 Dec: 0 alpha test as the GS (fail = keep nothing), 1 passing fragments only, 2 failing only
uniform float u_zs;       // 2^-24 for 24-bit depth (exact in a float), 2^-32 for 32-bit
// 18 Dec 2026 (Deck 2x: GPU busy 90 %, draw 8.4 ms per frame): TS2_GS_HWZ=2 takes the depth from the vertex stage (linear in screen
// space like the GS, no perspective) and never writes gl_FragDepth, so the GPU tests depth before shading (early-Z) and covered
// fragments cost nothing. TS2_GS_HWZ=1: per-fragment depth in float with fma instead of double (doubles: 1/16 speed on AMD, 1/64 on
// RTX 30). 0 = exact double depth per fragment (as before).
#ifndef HWK_MASK
#define HWK_MASK 15   // 19 Dec 2026: primitive kinds in this draw (1 triangle, 2 sprite, 4 point, 8 line); specialised shaders get only theirs
#endif
#if defined(HW_NOZC) && defined(HWZ) && HWZ == 2
#define SETZ(v)
#elif defined(HW_NOZC)
#define SETZ(v) gl_FragDepth = (v)
#elif defined(HWZ) && HWZ == 2
#define SETZ(v) o_z = gl_FragCoord.z
#else
#define SETZ(v) gl_FragDepth = (v); o_z = gl_FragDepth
#endif
// GS alpha: 0x80 = 1.0 (blend factors use it unclamped on a float target). 23 Dec 2026: for Cd * (1 + C) the colour put out is C (As or
// FIX), the blend unit multiplies it with the target (ts2gs_core.h hwBlendMap)
vec4 outCol(uvec4 c, uint s)
{
    vec4 o = vec4(vec3(c.rgb) / 255.0, float(c.a) / 128.0);
    const uint ar = S(s, 12u);
#ifdef HW_MULSH
    if ((S(s, 15u) & 8u) != 0u && (ar & 15u) == 8u && (ar & 0x10u) == 0u && ((ar >> 6) & 3u) != 0u && ((ar >> 6) & 3u) != 3u)
    {   // Cs * C as the GS cuts it off (ts2gs_core.h hwMulOn)
        o.rgb = vec3(min((c.rgb * ((ar & 0x20u) != 0u ? S(s, 13u) & 0xFFu : c.a)) >> 7, uvec3(255u))) / 255.0; return o;
    }
#endif
    if ((S(s, 15u) & 8u) != 0u && (ar & 0xDFu) == 0x49u) o.rgb = vec3((ar & 0x20u) != 0u ? float(S(s, 13u) & 0xFFu) / 128.0 : o.a);
    return o;
}
void main()
{
    const uint p = v_p, s = pu(p, 1u);
    const float px = gl_FragCoord.x / u_scale, py = gl_FragCoord.y / u_scale;
    const int ix = int(floor(px)), iy = int(floor(py));
    if (ix < int(S(s, 7u)) || ix > int(S(s, 8u)) || iy < int(S(s, 9u)) || iy > int(S(s, 10u))) discard;   // GS scissor
#ifdef HW_FBFETCH
    if (u_date != 0u)
    {   // destination alpha test, on the copy of the target taken right before this draw
        const uint da = uint(clamp(round(texelFetch(u_fb, ivec2(gl_FragCoord.xy), 0).a * 128.0), 0.0, 255.0));
        if (((da & 0x80u) != 0u) != (u_date == 2u)) discard;
    }
#endif
    if ((HWK_MASK & 12) != 0 && ((HWK_MASK & 3) == 0 || pu(p, 0u) >= 2u))
    {   // 17 Dec 2026: point (flat) or line (kind 3: position along the major axis at this fragment, smooth at full resolution)
        uvec4 c; uint z, fog;
        if ((HWK_MASK & 8) != 0 && ((HWK_MASK & 4) == 0 || pu(p, 0u) == 3u))
        {
            const vec2 a = vec2(float(int(pf(p, 6u))), float(int(pf(p, 7u)))) + 0.5, b = vec2(float(int(pf(p, 8u))), float(int(pf(p, 9u)))) + 0.5;
            const vec2 d = b - a;
            const float t = abs(d.x) >= abs(d.y) ? (abs(d.x) > 0.0 ? (px - a.x) / d.x : 0.0) : (py - a.y) / d.y;
            lineColor(p, s, t, c, z, fog);
        }
        else { c = unpackC(pu(p, 20u)); z = pu(p, 44u); fog = pu(p, 23u) & 0xFFu; }
        if ((S(s, 15u) & 4u) != 0u)
        {
            const uint fc = S(s, 17u), inv = 255u - fog; const uvec3 fcol = (uvec3(fc) >> uvec3(0, 8, 16)) & 0xFFu;
            c.rgb = (((uvec3(fog) * c.rgb) >> 8) + ((uvec3(inv) * fcol) >> 8)) & 0xFFu;
        }
        { const bool ap = alphaPass(S(s, 11u), c.a); if (u_atMode == 1u ? !ap : u_atMode == 2u ? ap : (!ap && ((S(s, 11u) >> 12) & 3u) == 0u)) discard; }
        SETZ(float(z) * u_zs);
        o_col = outCol(c, s);
        return;
    }
    if ((HWK_MASK & 2) != 0 && ((HWK_MASK & 1) == 0 || pu(p, 0u) != 0u))
    {   // 17 Dec 2026 (step 3): sprite, sampled at the fragment's own spot inside the PS2 pixel like the compute sub-pixels
        g_plane = 1u;
        uvec4 c; uint z, fog; spriteColorAt(p, s, ix, iy, vec2(px - float(ix), py - float(iy)), c, z, fog);
        if ((S(s, 15u) & 4u) != 0u)
        {
            const uint fc = S(s, 17u), inv = 255u - fog; const uvec3 fcol = (uvec3(fc) >> uvec3(0, 8, 16)) & 0xFFu;
            c.rgb = (((uvec3(fog) * c.rgb) >> 8) + ((uvec3(inv) * fcol) >> 8)) & 0xFFu;
        }
        { const bool ap = alphaPass(S(s, 11u), c.a); if (u_atMode == 1u ? !ap : u_atMode == 2u ? ap : (!ap && ((S(s, 11u) >> 12) & 3u) == 0u)) discard; }
        SETZ(float(z) * u_zs);
        o_col = outCol(c, s);
        return;
    }
#if (HWK_MASK & 1) == 0
    discard;   // not reached: this variant has no triangles
#else
#if defined(HWABL) && HWABL == 1
    SETZ(float(pu(p, 44u)) * u_zs); o_col = vec4(0.5, 0.5, 0.5, 1.0); return;   // research: no shading at all
#endif
#ifdef HW_VARY
    float w0 = v_w.x, w1 = v_w.y, w2 = 1.0 - v_w.x - v_w.y;
    g_g0 = v_g01.xy; g_g1 = v_g01.zw; g_g2 = v_g2;
#else
    float w0, w1, w2; baryAt(p, px, py, w0, w1, w2);
    {   // footprint gradients for mipmaps/anisotropic: the weights' change over one PS2 pixel (constant per triangle)
        const float wi = pf(p, 12u) * pf(p, 13u);
        const float fx0 = pf(p, 6u), fy0 = pf(p, 7u), fx1 = pf(p, 8u), fy1 = pf(p, 9u), fx2 = pf(p, 10u), fy2 = pf(p, 11u);
        g_g0 = vec2(fy1 - fy2, fx2 - fx1) * wi; g_g1 = vec2(fy2 - fy0, fx0 - fx2) * wi; g_g2 = -(g_g0 + g_g1);
    }
#endif
    g_plane = 1u;   // a display sample: the decoded/sharper texture copies, like the sub-pixels of the compute path
    uvec4 c; uint fog; shadeTriangle(p, s, w0, w1, w2, c, fog);
    if ((S(s, 15u) & 4u) != 0u)
    {   // fog (writePixelL)
        const uint fc = S(s, 17u), inv = 255u - fog; const uvec3 fcol = (uvec3(fc) >> uvec3(0, 8, 16)) & 0xFFu;
        c.rgb = (((uvec3(fog) * c.rgb) >> 8) + ((uvec3(inv) * fcol) >> 8)) & 0xFFu;
    }
    { const bool ap = alphaPass(S(s, 11u), c.a); if (u_atMode == 1u ? !ap : u_atMode == 2u ? ap : (!ap && ((S(s, 11u) >> 12) & 3u) == 0u)) discard; }   // alpha test
    SETZ(float(zAt(p, w0, w1, w2)) * u_zs);
    o_col = outCol(c, s);
#endif
}
