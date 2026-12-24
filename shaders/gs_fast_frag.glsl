// TS2 own renderer, fast draw path (22 Dec 2026, user: "the renderer must work like PCSX2, the stitched-together way must go").
// The pixel shader of a triangle the way a hardware renderer does it (model: PCSX2's GS hardware renderer): colour, S/T/Q or
// U/V and fog arrive interpolated by the rasterizer (gs_hw_vert.glsl with HW_VARY + HW_FAST), the state of the draw run as
// 16 uniform words, the texture as a real GPU texture. One texture read, the GS colour function, fog, alpha test. No list is
// read per pixel. The integer steps are those of gs_raster.comp (sampleHi, combineTexture, fog, alphaPass).
// Which draw runs take this shader: ts2gs_core.h hwFastWhyOf. All others keep the full shader (gs_hw_frag.glsl) for now.
layout(binding = 0) uniform sampler2D u_tex;
noperspective in vec4 v_col;      // colour 0..255
noperspective in vec4 v_stqf;     // S, T, Q, fog
noperspective in vec2 v_uv;       // triangle: U, V in 1/16 texels; sprite: U, V in texels
flat in vec4 v_uvBox, v_stqBox, v_dST;
flat in vec2 v_dQ;
flat in vec4 v_colF;              // colour of the last corner (flat shading)
layout(location = 0) out vec4 o_col;
// u_fw: 0 mode bits (1 IIP, 2 TME, 4 FGE, 8 FST, 16 TCC, 32|64 TFX, 128 mip gradients, 256 resolution above 1x, 1024|2048 wrap U,
// 4096|8192 wrap V, 16384 sprite, 32768 the blend is Cd * (1 + C): put out C = As, or with 65536 the FIX value in bits 17-24), 1 TEST, 2 texture width, 3 height (texels), 4 copy scale F, 5 copy width, 6 copy height, 7-10 region
// clamp (min U, max U, min V, max V), 11 fog colour, 12-15 scissor x0, x1, y0, y1
uniform uint u_fw[18];            // 16: texture format (TEX0 PSM), 17: TEXA, both for a run that reads its own pixel
// 23 Dec 2026 (GTX 1050, title screen at 3x: 54.3 pictures/s with one program for everything, 59.9 with the shader of the
// afternoon of 22 Dec): this file is built twice. With FAST_PLAIN (ts2gs_core.h puts the define in front) it is the program
// for the ordinary run: no block for a run that reads its own pixel, alpha test only with the fail mode "keep nothing".
// Without it, it is the program for the two special kinds (own-pixel read, another fail mode). hwFlushPass picks per run.
#ifndef FAST_PLAIN
uniform uint u_atMode;            // as gs_hw_frag.glsl: 0 alpha test as the GS, 1 the passing fragments only, 2 the failing ones only
uniform uint u_fbRead;            // 1: the run reads the pixel it draws to
layout(binding = 2) uniform sampler2D u_fb;   // the target (or its copy) for such a run
#endif
uniform float u_scale;            // resolution factor
// the exact quotient of gs_raster.comp (fdiv): reciprocal refined once, quotient corrected once
float fdivF(float a, float b)
{
    precise float y = 1.0 / b;
    precise float e = fma(-b, y, 1.0); y = fma(e, y, y);
    precise float q = a * y;
    precise float r = fma(-q, b, a); q = fma(r, y, q);
    return q;
}
void main()
{
    const uint sel = u_fw[0];
    {
        const int ix = int(floor(gl_FragCoord.x / u_scale)), iy = int(floor(gl_FragCoord.y / u_scale));
        if (ix < int(u_fw[12]) || ix > int(u_fw[13]) || iy < int(u_fw[14]) || iy > int(u_fw[15])) discard;   // GS scissor
    }
    uvec4 c = (sel & 1u) != 0u ? uvec4(clamp(ivec4(v_col), 0, 255)) : uvec4(v_colF);
    if ((sel & 2u) != 0u)
    {
        const bool hires = (sel & 256u) != 0u;
        const float tw = float(u_fw[2]), th = float(u_fw[3]);
        float texUf, texVf; vec2 gdx = vec2(0.0), gdy = vec2(0.0);
        if ((sel & 16384u) != 0u)
        {   // sprite (gs_raster.comp spriteColorAt): U/V rounded to 1/16 texel, or carried through S/T like there
            // 22 Dec 2026 late: from the fragment's own place with the same exact steps as spriteColorAt (flat words from the vertex
            // shader: v_uvBox = first pixel x, y and box width, height; v_stqBox = U, V of both corners). The value carried by the
            // rasterizer fell to the other side where U*16 sits on a rounding boundary (the t of the menu font, 1/16 texel off).
            // 23 Dec 2026 (GTX 1050, title screen at 3x): the exact steps only for small sprites (the letters of the menu font,
            // where 1/16 texel shows); a large sprite takes the value the rasterizer carries, as before 22 Dec late. The vertex
            // shader says which (v_dQ.x, unused for sprites otherwise).
            precise float su = v_uv.x; precise float sv = v_uv.y;
            if (v_dQ.x != 0.0)
            {
                const float spx = gl_FragCoord.x / u_scale, spy = gl_FragCoord.y / u_scale;
                const int six = int(floor(spx)), siy = int(floor(spy));
                precise float stx = fdivF(float(six - int(v_uvBox.x)) + (spx - float(six)), v_uvBox.z);
                precise float sdu = (v_stqBox.z - v_stqBox.x) * stx; su = v_stqBox.x + sdu;
                precise float sty = fdivF(float(siy - int(v_uvBox.y)) + (spy - float(siy)), v_uvBox.w);
                precise float sdv = (v_stqBox.w - v_stqBox.y) * sty; sv = v_stqBox.y + sdv;
            }
            if ((sel & 8u) != 0u)
            {
                precise float fu = su * 16.0 + 0.5, fv = sv * 16.0 + 0.5;
                texUf = float(uint(clamp(int(fu), 0, 0xFFFF))) * 0.0625; texVf = float(uint(clamp(int(fv), 0, 0xFFFF))) * 0.0625;
            }
            else { precise float ss = fdivF(su, tw), tt = fdivF(sv, th); texUf = ss * tw; texVf = tt * th; }
        }
        else if ((sel & 8u) != 0u)
        {
            float uu = v_uv.x, vv = v_uv.y;
            if (hires)
            {   // half a texel inside the primitive's own texture range (gs_raster.comp shadeTriangle)
                if (v_uvBox.y - v_uvBox.x > 16.0) uu = clamp(uu, v_uvBox.x + 8.0, v_uvBox.y - 8.0);
                if (v_uvBox.w - v_uvBox.z > 16.0) vv = clamp(vv, v_uvBox.z + 8.0, v_uvBox.w - 8.0);
            }
            texUf = float(uint(int(uu)) & 0xFFFFu) * 0.0625; texVf = float(uint(int(vv)) & 0xFFFFu) * 0.0625;
        }
        else
        {
            float is = v_stqf.x, it = v_stqf.y; const float iq = v_stqf.z;
            if (hires && abs(iq) > 1.0e-20 && (v_stqBox.y > v_stqBox.x || v_stqBox.w > v_stqBox.z))
            {
                const float hu = 0.5 / tw, hv = 0.5 / th;
                float uq = is / iq, vq = it / iq;
                if (v_stqBox.y - v_stqBox.x > 4.0 * hu) uq = clamp(uq, v_stqBox.x + hu, v_stqBox.y - hu);
                if (v_stqBox.w - v_stqBox.z > 4.0 * hv) vq = clamp(vq, v_stqBox.z + hv, v_stqBox.w - hv);
                is = uq * iq; it = vq * iq;
            }
            if ((sel & 128u) != 0u)
            {   // footprint for mipmaps / anisotropic: d(S/Q)/dx = (dS*Q - S*dQ)/Q^2, times the texture size, per display pixel
                const float q2 = max(iq * iq, 1.0e-12), k = 1.0 / u_scale;
                const vec2 dU = (v_dST.xy * iq - is * v_dQ) / q2 * tw * k, dV = (v_dST.zw * iq - it * v_dQ) / q2 * th * k;
                gdx = vec2(dU.x, dV.x); gdy = vec2(dU.y, dV.y);
            }
            const float rq = 1.0 / (abs(iq) > 1.0e-8 ? iq : 1.0);
            texUf = is * rq * tw; texVf = it * rq * th;
        }
        const float F = float(u_fw[4]); const vec2 sz = vec2(float(u_fw[5]), float(u_fw[6]));
        float xr = texUf * F, yr = texVf * F;
        if (((sel >> 10) & 3u) == 2u) xr = clamp(xr, float(u_fw[7] * u_fw[4]) + 0.5, float((u_fw[8] + 1u) * u_fw[4]) - 0.5);
        if (((sel >> 12) & 3u) == 2u) yr = clamp(yr, float(u_fw[9] * u_fw[4]) + 0.5, float((u_fw[10] + 1u) * u_fw[4]) - 0.5);
        const vec2 uv = vec2(xr, yr) / sz;
        uvec4 tx;
#ifndef FAST_PLAIN
        if (u_fbRead != 0u)
        {   // the run reads the pixel it draws to (gs_raster.comp sampleTexture under HW_FBFETCH): the target's value at this
            // fragment; pixels of a 24-bit or 16-bit format take their alpha from TEXA (applyTexa)
            tx = uvec4(clamp(round(texelFetch(u_fb, ivec2(gl_FragCoord.xy), 0) * vec4(255.0, 255.0, 255.0, 128.0)), 0.0, 255.0));
            const uint psm = u_fw[16];
            if (psm != 0u)
            {
                const uint texa = u_fw[17], ta0 = texa & 0xFFu, aem = (texa >> 8) & 1u, ta1 = (texa >> 16) & 0xFFu;
                const bool rgbZero = tx.r == 0u && tx.g == 0u && tx.b == 0u;
                if (psm == 1u) tx.a = (aem != 0u && rgbZero) ? 0u : ta0;
                else if (psm == 2u || psm == 10u) tx.a = ((tx.a & 0x80u) != 0u) ? ta1 : ((aem != 0u && rgbZero) ? 0u : ta0);
            }
        }
        else
#endif
        {
            vec4 t;
            if ((sel & 128u) != 0u) t = textureGrad(u_tex, uv, gdx * F / sz * 0.5, gdy * F / sz * 0.5);
            else t = textureLod(u_tex, uv, 0.0);
            tx = uvec4(clamp(t * 255.0 + 0.5, 0.0, 255.0));
        }
        const bool tcc = (sel & 16u) != 0u; const uint tfx = (sel >> 5) & 3u;
        if (tfx == 0u) c = uvec4(uvec3(clamp(ivec3((tx.rgb * c.rgb) >> 7), 0, 255)), tcc ? uint(clamp(int((tx.a * c.a) >> 7), 0, 255)) : c.a);
        else if (tfx >= 2u)
        {
            const uvec3 r = uvec3(clamp(ivec3((tx.rgb * c.rgb) >> 7) + int(c.a), 0, 255));
            const uint a = tcc ? (tfx == 2u ? uint(clamp(int(tx.a + c.a), 0, 255)) : tx.a) : c.a;
            c = uvec4(r, a);
        }
        else c = uvec4(tx.rgb, tcc ? tx.a : c.a);
    }
    if ((sel & 4u) != 0u)
    {
        const uint fog = uint(clamp(int(v_stqf.w), 0, 255)), fc = u_fw[11], inv = 255u - fog; const uvec3 fcol = (uvec3(fc) >> uvec3(0, 8, 16)) & 0xFFu;
        c.rgb = (((uvec3(fog) * c.rgb) >> 8) + ((uvec3(inv) * fcol) >> 8)) & 0xFFu;
    }
    {
        const uint test = u_fw[1];
#ifdef FAST_PLAIN
        if ((test & 1u) != 0u && ((test >> 12) & 3u) == 0u)
        {   // alpha test, fail mode "keep nothing": the failing fragments are dropped (the only kind this program is given)
            const uint atst = (test >> 1) & 7u, aref = (test >> 4) & 0xFFu, a = c.a;
            const bool ap = atst == 0u ? false : atst == 1u ? true : atst == 2u ? a < aref : atst == 3u ? a <= aref : atst == 4u ? a == aref : atst == 5u ? a >= aref : atst == 6u ? a > aref : a != aref;
            if (!ap) discard;
        }
#else
        bool ap = true;
        if ((test & 1u) != 0u)
        {
            const uint atst = (test >> 1) & 7u, aref = (test >> 4) & 0xFFu, a = c.a;
            ap = atst == 0u ? false : atst == 1u ? true : atst == 2u ? a < aref : atst == 3u ? a <= aref : atst == 4u ? a == aref : atst == 5u ? a >= aref : atst == 6u ? a > aref : a != aref;
        }
        // as gs_hw_frag.glsl: fail mode "keep nothing" drops the failing fragments; with another fail mode the run is drawn twice,
        // first the passing fragments (1), then the failing ones (2) with the write masks of the fail mode (ts2gs_core.h hwFlushPass)
        if (u_atMode == 1u ? !ap : u_atMode == 2u ? ap : (!ap && ((test >> 12) & 3u) == 0u)) discard;
#endif
    }
    o_col = vec4(vec3(c.rgb) / 255.0, float(c.a) / 128.0);   // GS alpha: 0x80 = 1.0, as the full shader writes it
    if ((sel & 0x2000000u) != 0u) o_col.rgb = vec3(min((c.rgb * ((sel & 65536u) != 0u ? (sel >> 17) & 0xFFu : c.a)) >> 7, uvec3(255u))) / 255.0;   // Cs * C as the GS cuts it off (ts2gs_core.h hwMulOn)
    if ((sel & 32768u) != 0u) o_col.rgb = vec3((sel & 65536u) != 0u ? float((sel >> 17) & 0xFFu) / 128.0 : o_col.a);   // Cd * (1 + C): gs_hw_frag.glsl outCol
}
