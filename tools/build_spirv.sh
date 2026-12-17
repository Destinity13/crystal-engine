#!/usr/bin/env bash
# SPIR-V for the Vulkan path of the own renderer (TS2_GS_API=vulkan): tools/build_spirv.sh [out dir]
# Same GLSL as the OpenGL path; per anti-aliasing level one variant (SSK 1 = off, 5 = 4x, 9 = 8x).
set -e
D="$(cd "$(dirname "$0")" && pwd)"; O="${1:-$D/spv}"; mkdir -p "$O"; T="$(mktemp -d)"
for k in 1 5 9; do
  def=""; [ "$k" -gt 1 ] && def="#define SSK ${k}u"
  for n in gs_raster gs_ops; do
    { printf '#version 450\n%s\n' "$def"; cat "$D/gs_common.glsl"; printf '\n'; cat "$D/$n.comp"; } > "$T/${n}_s$k.comp"
    glslangValidator -V --target-env vulkan1.2 -S comp -o "$O/${n}_s$k.spv" "$T/${n}_s$k.comp" > "$T/log.txt" || { cat "$T/log.txt"; exit 1; }
  done
done
# real higher resolution (TS2_GS_SCALE=N): SSK N*N+1 with the NxN sub-pixel grid (2x, 3x, 4x)
for N in 2 3 4; do k=$((N*N+1))
for n in gs_raster gs_ops; do
  { printf '#version 450\n#extension GL_EXT_control_flow_attributes : require\n#define NO_UNROLL [[dont_unroll]]\n#define SSK %su\n#define HIRES %s\n' $k $N; cat "$D/gs_common.glsl"; printf '\n'; cat "$D/$n.comp"; } > "$T/${n}_s${k}h.comp"
  glslangValidator -V --target-env vulkan1.2 -S comp -o "$O/${n}_s${k}h.spv" "$T/${n}_s${k}h.comp" > "$T/log.txt" || { cat "$T/log.txt"; exit 1; }
done
done
# 17 Dec 2026: hardware rasterization (vertex + fragment shader with pixel interlock) for the same variants
for v in "1:" "5:" "9:" "5:2" "10:3" "17:4"; do k=${v%%:*}; N=${v#*:}; suf="_s$k"; [ -n "$N" ] && suf="_s${k}h"
  hdr="#version 450\n#extension GL_EXT_control_flow_attributes : require\n#extension GL_ARB_fragment_shader_interlock : require\n#define NO_UNROLL [[dont_unroll]]\n#define HW_FRAG\n"
  [ "$k" -gt 1 ] && hdr="$hdr#define SSK ${k}u\n"; [ -n "$N" ] && hdr="$hdr#define HIRES $N\n"
  { printf "$hdr"; cat "$D/gs_common.glsl"; printf '\n'; cat "$D/gs_raster.comp"; printf '\n'; cat "$D/gs_hw_vk.frag"; } > "$T/hw$suf.frag"
  glslangValidator -V --target-env vulkan1.2 -S frag -o "$O/gs_hw_vk${suf}_f.spv" "$T/hw$suf.frag" > "$T/log.txt" || { cat "$T/log.txt"; exit 1; }
  { printf '#version 450\nlayout(std430, binding = 2) readonly buffer Prims { uint prim[]; };\n'; cat "$D/gs_hw_vk.vert"; } > "$T/hw$suf.vert"
  glslangValidator -V --target-env vulkan1.2 -S vert -o "$O/gs_hw_vk${suf}_v.spv" "$T/hw$suf.vert" > "$T/log.txt" || { cat "$T/log.txt"; exit 1; }
done
{ printf '#version 450\n'; cat "$D/gs_fsr.comp"; } > "$T/gs_fsr.comp"
glslangValidator -V --target-env vulkan1.2 -S comp -o "$O/gs_fsr.spv" "$T/gs_fsr.comp" > "$T/log.txt" || { cat "$T/log.txt"; exit 1; }
spirv-val --target-env vulkan1.2 "$O"/gs_raster_s1.spv
echo "SPIR-V in $O: $(ls "$O" | tr '\n' ' ')"
