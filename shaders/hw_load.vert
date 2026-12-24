// fullscreen triangle for loading a target from GS memory (hw_load.frag, 24 Dec 2026)
void main() { const vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }
