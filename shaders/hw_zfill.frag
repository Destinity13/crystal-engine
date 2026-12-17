// hardware path (17 Dec 2026): the GPU depth buffer from the R32F depth copy (after an upload). Multisampled (HW_MS): run per
// sample so every sample gets its own depth.
#ifdef HW_MS
layout(r32f, binding = 1) uniform readonly image2DMS rtZ;
void main() { gl_FragDepth = imageLoad(rtZ, ivec2(gl_FragCoord.xy), gl_SampleID).r; }
#else
layout(r32f, binding = 1) uniform readonly image2D rtZ;
void main() { gl_FragDepth = imageLoad(rtZ, ivec2(gl_FragCoord.xy)).r; }
#endif
