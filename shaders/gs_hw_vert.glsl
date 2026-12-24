// TS2 own renderer, hybrid path (13 Dec 2026): the GPU's fixed-function rasterizer draws the high resolution picture.
// Vertex shader: no vertex buffer, every primitive of the pass is already in the Prims buffer (gs_raster.comp layout);
// vertex i of draw = corner i%3 of primitive (first + i/3). Positions are in PS2 pixels (window offset removed).
layout(std430, binding = 2) readonly buffer PrimsV { uint primv[]; };   // own block name: the fragment stage declares Prims with other qualifiers (link error otherwise)
uniform uint u_first;     // first primitive of this draw
uniform vec2 u_target;    // size of the render target in PS2 pixels (frame width x height used)
flat out uint v_p;
#ifdef HW_VARY
// 19 Dec 2026 (Deck: the fragment shader read the triangle's corners from the buffer for every pixel): the rasterizer
// interpolates the barycentric weights itself (screen-linear like the GS = noperspective), the footprint gradients come
// once per triangle. gs_hw_frag.glsl uses them instead of baryAt and the per-pixel gradient loads. TS2_GS_HWVARY=0 = old.
noperspective out vec3 v_w;
flat out vec4 v_g01;
flat out vec2 v_g2;
// 19 Dec 2026, step 2: the triangle's colour, fog, UV and S/T/Q interpolated by the rasterizer too, the per-triangle boxes and
// footprint derivatives once per triangle (gs_raster.comp shadeTriangle reads them instead of the corners)
noperspective out vec4 v_col;
noperspective out vec4 v_stqf;   // S, T, Q, fog
noperspective out vec2 v_uv;
flat out vec4 v_uvBox, v_stqBox, v_dST;
flat out vec2 v_dQ;
#ifdef HW_FAST
flat out vec4 v_colF;   // 22 Dec 2026, fast draw path (gs_fast_frag.glsl): the last corner's colour for flat shading
#endif
#endif
#if defined(HWZ) && HWZ == 2
uniform float u_zs;       // 18 Dec (TS2_GS_HWZ=2): depth from the vertices, see gs_hw_frag.glsl
#endif
void main()
{
    // 17 Dec 2026 (step 3): six vertices per primitive. Triangle: corners 0-2, the second triangle collapses to a point.
    // Sprite: two triangles over its pixel box (prim words 2-5, inclusive, the same box the compute tiles fill).
    const uint p = u_first + uint(gl_VertexID) / 6u, c = uint(gl_VertexID) % 6u;
    float x, y;
    if (primv[p * 48u] == 0u)
    {
        const uint k = c < 3u ? c : 0u;
        x = uintBitsToFloat(primv[p * 48u + 6u + k * 2u]); y = uintBitsToFloat(primv[p * 48u + 7u + k * 2u]);
    }
    else if (primv[p * 48u] == 3u)
    {   // line (17 Dec): a band one PS2 pixel wide around it, ends half a pixel past the end pixels' centres
        const vec2 a = vec2(float(int(uintBitsToFloat(primv[p * 48u + 6u]))), float(int(uintBitsToFloat(primv[p * 48u + 7u])))) + 0.5;
        const vec2 b = vec2(float(int(uintBitsToFloat(primv[p * 48u + 8u]))), float(int(uintBitsToFloat(primv[p * 48u + 9u])))) + 0.5;
        const vec2 d = b - a; const bool xm = abs(d.x) >= abs(d.y);
        const vec2 ax = xm ? vec2(d.x >= 0.0 ? 0.5 : -0.5, 0.0) : vec2(0.0, d.y >= 0.0 ? 0.5 : -0.5);   // along, half a pixel
        const vec2 cr = xm ? vec2(0.0, 0.5) : vec2(0.5, 0.0);                                             // across, half a pixel
        const uint q = c == 0u ? 0u : c == 1u || c == 4u ? 1u : c == 2u || c == 3u ? 2u : 3u;
        const vec2 e = ((q & 1u) != 0u ? b + ax : a - ax) + ((q & 2u) != 0u ? cr : -cr);
        x = e.x; y = e.y;
    }
    else
    {
        const float x0 = float(int(primv[p * 48u + 2u])), y0 = float(int(primv[p * 48u + 3u]));
        const float x1 = float(int(primv[p * 48u + 4u])) + 1.0, y1 = float(int(primv[p * 48u + 5u])) + 1.0;
        const uint q = c == 0u ? 0u : c == 1u || c == 4u ? 1u : c == 2u || c == 3u ? 2u : 3u;   // 0 1 2 / 2 1 3
        x = (q & 1u) != 0u ? x1 : x0; y = (q & 2u) != 0u ? y1 : y0;
    }
    v_p = p;
#ifdef HW_VARY
    {
        const uint k = c < 3u ? c : 0u;
        v_w = vec3(k == 0u ? 1.0 : 0.0, k == 1u ? 1.0 : 0.0, k == 2u ? 1.0 : 0.0);
        if (primv[p * 48u] == 0u)
        {
            const uint b = p * 48u;
            const float wi = uintBitsToFloat(primv[b + 12u]) * uintBitsToFloat(primv[b + 13u]);
            const float fx0 = uintBitsToFloat(primv[b + 6u]), fy0 = uintBitsToFloat(primv[b + 7u]), fx1 = uintBitsToFloat(primv[b + 8u]);
            const float fy1 = uintBitsToFloat(primv[b + 9u]), fx2 = uintBitsToFloat(primv[b + 10u]), fy2 = uintBitsToFloat(primv[b + 11u]);
            const vec2 g0 = vec2(fy1 - fy2, fx2 - fx1) * wi, g1 = vec2(fy2 - fy0, fx0 - fx2) * wi;
            v_g01 = vec4(g0, g1); v_g2 = -(g0 + g1);
            const vec2 g2 = v_g2;
            const uint cw = primv[b + 20u + k];
            v_col = vec4(float(cw & 0xFFu), float((cw >> 8) & 0xFFu), float((cw >> 16) & 0xFFu), float(cw >> 24));
#ifdef HW_FAST
            { const uint c2 = primv[b + 22u]; v_colF = vec4(float(c2 & 0xFFu), float((c2 >> 8) & 0xFFu), float((c2 >> 16) & 0xFFu), float(c2 >> 24)); }
#endif
            const uint fg = primv[b + 23u];
            v_stqf = vec4(uintBitsToFloat(primv[b + 24u + k * 3u]), uintBitsToFloat(primv[b + 25u + k * 3u]), uintBitsToFloat(primv[b + 26u + k * 3u]), float((fg >> (8u * k)) & 0xFFu));
            const uint uk = primv[b + 33u + k];
            v_uv = vec2(float(uk & 0xFFFFu), float(uk >> 16));
            const uint u0w = primv[b + 33u], u1w = primv[b + 34u], u2w = primv[b + 35u];
            const vec3 us = vec3(float(u0w & 0xFFFFu), float(u1w & 0xFFFFu), float(u2w & 0xFFFFu)), vs = vec3(float(u0w >> 16), float(u1w >> 16), float(u2w >> 16));
            v_uvBox = vec4(min(us.x, min(us.y, us.z)), max(us.x, max(us.y, us.z)), min(vs.x, min(vs.y, vs.z)), max(vs.x, max(vs.y, vs.z)));
            const vec3 s3 = vec3(uintBitsToFloat(primv[b + 24u]), uintBitsToFloat(primv[b + 27u]), uintBitsToFloat(primv[b + 30u]));
            const vec3 t3 = vec3(uintBitsToFloat(primv[b + 25u]), uintBitsToFloat(primv[b + 28u]), uintBitsToFloat(primv[b + 31u]));
            const vec3 q3 = vec3(uintBitsToFloat(primv[b + 26u]), uintBitsToFloat(primv[b + 29u]), uintBitsToFloat(primv[b + 32u]));
            if (all(greaterThan(abs(q3), vec3(1.0e-20))))
            {
                const vec3 u3 = s3 / q3, w3 = t3 / q3;
                v_stqBox = vec4(min(u3.x, min(u3.y, u3.z)), max(u3.x, max(u3.y, u3.z)), min(w3.x, min(w3.y, w3.z)), max(w3.x, max(w3.y, w3.z)));
            }
            else v_stqBox = vec4(0.0, 0.0, 0.0, 0.0);   // no clamp (box of size 0)
            v_dST = vec4(s3.x * g0 + s3.y * g1 + s3.z * g2, t3.x * g0 + t3.y * g1 + t3.z * g2);
            v_dQ = q3.x * g0 + q3.y * g1 + q3.z * g2;
        }
#ifdef HW_FAST
        else if (primv[p * 48u] == 1u)
        {   // 22 Dec 2026, fast draw path: a sprite. Its texel coordinates run linearly over its box (gs_raster.comp spriteColorAt:
            // u = u0 + (u1 - u0) * (x - ux0) / width), so the rasterizer can carry them; colour (second corner) and fog are flat.
            const uint b = p * 48u;
            const float ux0 = float(int(primv[b + 36u])), uy0 = float(int(primv[b + 37u]));
            const float sw = uintBitsToFloat(primv[b + 38u]), sh = uintBitsToFloat(primv[b + 39u]);
            const float u0f = uintBitsToFloat(primv[b + 40u]), v0f = uintBitsToFloat(primv[b + 41u]), u1f = uintBitsToFloat(primv[b + 42u]), v1f = uintBitsToFloat(primv[b + 43u]);
            v_uv = vec2(sw != 0.0 ? u0f + (u1f - u0f) * ((x - ux0) / sw) : u0f, sh != 0.0 ? v0f + (v1f - v0f) * ((y - uy0) / sh) : v0f);
            const uint c1 = primv[b + 21u];
            v_colF = vec4(float(c1 & 0xFFu), float((c1 >> 8) & 0xFFu), float((c1 >> 16) & 0xFFu), float(c1 >> 24));
            v_col = v_colF; v_stqf = vec4(0.0, 0.0, 1.0, float((primv[b + 23u] >> 8) & 0xFFu));
            // flat words for the pixel shader: first pixel and size of the box, texel coordinates of both corners (it computes U/V itself)
            v_g01 = vec4(0.0); v_g2 = vec2(0.0); v_uvBox = vec4(ux0, uy0, sw, sh); v_stqBox = vec4(u0f, v0f, u1f, v1f); v_dST = vec4(0.0);
            v_dQ = vec2((sw <= 64.0 && sh <= 64.0) ? 1.0 : 0.0, 0.0);   // 23 Dec 2026: small sprite = exact U/V in the pixel shader
        }
#endif
        else
        {
            v_g01 = vec4(0.0); v_g2 = vec2(0.0); v_col = vec4(0.0); v_stqf = vec4(0.0); v_uv = vec2(0.0); v_uvBox = vec4(0.0); v_stqBox = vec4(0.0); v_dST = vec4(0.0); v_dQ = vec2(0.0);
#ifdef HW_FAST
            v_colF = vec4(0.0);
#endif
        }
    }
#endif
    float zn = 0.0;
#if defined(HWZ) && HWZ == 2
    {   // triangle: the corner's own depth (prim words 14/16/18 hold it as a double); sprite, point, line: their flat depth (word 44)
        const uint b = p * 48u;
        const double zd = primv[b] == 0u ? packDouble2x32(uvec2(primv[b + 14u + (c < 3u ? c : 0u) * 2u], primv[b + 15u + (c < 3u ? c : 0u) * 2u])) : double(primv[b + 44u]);
#ifdef HWZ01
        zn = float(zd) * u_zs;   // 23 Dec 2026: depth range 0..1, exact (ts2gs_core.h hwZ01)
#else
        zn = float(zd) * u_zs * 2.0 - 1.0;
#endif
    }
#endif
    gl_Position = vec4(x / u_target.x * 2.0 - 1.0, y / u_target.y * 2.0 - 1.0, zn, 1.0);   // y down in PS2 = up in NDC: the target is read flipped
}
