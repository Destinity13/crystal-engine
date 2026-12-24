// TS2 own renderer, hardware path (24 Dec 2026, OpenGL): GS memory -> colour and depth target, drawn like any other picture. Until now a
// compute shader stored the pixels into the target as an image and a second pass filled the depth buffer. A target that is written both
// by the rasterizer and as an image is the driver's rare case: on an RX 7900 XT (Mesa 26.3) rows of wrong pixels stayed in it unless the
// colour compression of the card was switched off. Now targets are only ever drawn to, never stored into.
//  P1 psm P2 frame block P3 fbw P8 N | P9 zpsm P10 z block P11 depth wanted P12 colour wanted P13 24-bit depth
// The box is the scissor rectangle; what is not wanted is masked by the caller. Planes as in hw_sync.comp.
uniform uint P[16];
layout(location = 0) out vec4 o_col;
#ifndef HW_NOZC
layout(location = 1) out float o_z;
#endif
vec4 unpackC4(uint v) { return vec4(float(v & 0xFFu), float((v >> 8) & 0xFFu), float((v >> 16) & 0xFFu), float(v >> 24)) / vec4(255.0, 255.0, 255.0, 128.0); }
void main()
{
    const uvec2 t = uvec2(gl_FragCoord.xy); const uint N = max(P[8], 1u);
#ifdef HIRES
    const uint x = t.x / N, y = t.y / N;
    g_plane = SSK > 1u ? 1u + (t.x % N) + N * (t.y % N) : 0u;
#else
    const uint x = t.x, y = t.y;
#ifdef HW_MS
    g_plane = SSK > 1u ? 1u + uint(gl_SampleID) % (SSK - 1u) : 0u;
#else
    g_plane = 0u;
#endif
#endif
    o_col = P[12] != 0u ? unpackC4(gsRead(P[1], P[2], P[3], x, y)) : vec4(0.0);
    float z = 0.0;
    if (P[11] != 0u)
    {
        const uint w = gsRead(P[9], P[10], P[3], x, y);
        z = float(P[13] != 0u ? (w & 0xFFFFFFu) : w) / (P[13] != 0u ? 16777216.0 : 4294967296.0);
    }
    gl_FragDepth = z;
#ifndef HW_NOZC
    o_z = z;
#endif
}
