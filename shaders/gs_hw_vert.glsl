// TS2 own renderer, hybrid path (13 Dec 2026): the GPU's fixed-function rasterizer draws the high resolution picture.
// Vertex shader: no vertex buffer, every primitive of the pass is already in the Prims buffer (gs_raster.comp layout);
// vertex i of draw = corner i%3 of primitive (first + i/3). Positions are in PS2 pixels (window offset removed).
layout(std430, binding = 2) readonly buffer PrimsV { uint primv[]; };   // own block name: the fragment stage declares Prims with other qualifiers (link error otherwise)
uniform uint u_first;     // first primitive of this draw
uniform vec2 u_target;    // size of the render target in PS2 pixels (frame width x height used)
flat out uint v_p;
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
    float zn = 0.0;
#if defined(HWZ) && HWZ == 2
    {   // triangle: the corner's own depth (prim words 14/16/18 hold it as a double); sprite, point, line: their flat depth (word 44)
        const uint b = p * 48u;
        const double zd = primv[b] == 0u ? packDouble2x32(uvec2(primv[b + 14u + (c < 3u ? c : 0u) * 2u], primv[b + 15u + (c < 3u ? c : 0u) * 2u])) : double(primv[b + 44u]);
        zn = float(zd) * u_zs * 2.0 - 1.0;
    }
#endif
    gl_Position = vec4(x / u_target.x * 2.0 - 1.0, y / u_target.y * 2.0 - 1.0, zn, 1.0);   // y down in PS2 = up in NDC: the target is read flipped
}
