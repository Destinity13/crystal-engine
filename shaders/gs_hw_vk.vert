// TS2 own renderer, hardware rasterization (17 Dec 2026, Vulkan): no vertex buffer. Draw = the pass's primitives, 6 vertices
// (two triangles) each = the primitive's bounding rectangle in PS2 pixels of the target frame (prim words 2..5, inclusive).
// The fragment shader does the exact coverage and the GS pixel pipeline per PS2 pixel (drawPrim, like the tile loop).
// The rasterizer's top-left rule gives every pixel of the rectangle exactly one fragment per primitive.
layout(push_constant) uniform PC { uint P[16]; } pc;   // P[0] first primitive, P[1] target width, P[2] target height
layout(location = 0) flat out uint v_p;
void main()
{
    const uint q = pc.P[0] + uint(gl_VertexIndex) / 6u, c = uint(gl_VertexIndex) % 6u;
    const uint corner = (c == 0u) ? 0u : (c == 1u || c == 4u) ? 1u : (c == 2u || c == 3u) ? 2u : 3u;
    const float W = float(pc.P[1]), H = float(pc.P[2]);
    const float x0 = clamp(float(int(prim[q * 48u + 2u])), 0.0, W), y0 = clamp(float(int(prim[q * 48u + 3u])), 0.0, H);
    const float x1 = clamp(float(int(prim[q * 48u + 4u]) + 1), 0.0, W), y1 = clamp(float(int(prim[q * 48u + 5u]) + 1), 0.0, H);
    const vec2 pos = vec2((corner & 1u) != 0u ? x1 : x0, (corner & 2u) != 0u ? y1 : y0);
    v_p = q;
    gl_Position = vec4(pos.x / W * 2.0 - 1.0, pos.y / H * 2.0 - 1.0, 0.0, 1.0);
}
