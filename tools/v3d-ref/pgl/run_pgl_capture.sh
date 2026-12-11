#!/bin/bash
# run_pgl_capture.sh - dev-PC reference tool for pgl (run in WSL Ubuntu, no
# sudo). Needs the Mesa tree built by ../build_mesa_ref.sh (~/v3dtool/mesa).
#
#  1. applies mesa_pgl_dump.patch to ~/v3dtool/mesa (once) and rebuilds v3dv;
#     the patch only prints "PGL ..." lines on stderr when PGL_DUMP is set
#  2. builds pgl_capture.c and runs it on the v3d drm-shim as a V3D 4.2:
#       PGL_DUMP=1              -> pgl_mesa_dump.txt    (variants, uniforms, slices,
#                                                        texture/sampler state, uniform streams)
#       V3D_DEBUG=cl            -> pgl_v3dv_cl_dump.txt (decoded CLs + BO contents)
#       V3D_DEBUG=vs,fs,qpu     -> pgl_v3dv_shaders_dump.txt (NIR + QPU disassembly)
#  3. runs gen_pgl_shaders.py -> pgl_shaders.h (copy to src/kernel/); it needs only the
#     three dumps + v3d_packet.xml (a copy of Mesa's src/broadcom/cle/v3d_packet.xml,
#     MIT, Mesa git as in pgl_mesa_dump.txt), so it can also be rerun on Windows.
#
# The project lives on a network share WSL does not mount, so copy this
# directory into WSL first and the results back, e.g. from Windows:
#   robocopy \\<server>\<share>\<project>\tools\v3d-ref\pgl \\wsl.localhost\Ubuntu\home\%USERNAME%\v3dtool\pgl
#   wsl -d Ubuntu -e bash -lc 'bash ~/v3dtool/pgl/run_pgl_capture.sh'   (run wsl from C:\, not the UNC cwd)
#   copy the three *_dump.txt files back, and pgl_shaders.h to src/kernel/
#
# SPIR-V headers come from the Windows Vulkan SDK:
#   glslangValidator -V --vn pgl_tex_vert -o pgl_tex_vert.h pgl_tex.vert   (etc. for all 5)
set -e
export PATH=$HOME/.local/bin:/usr/local/bin:/usr/bin:/bin
export PKG_CONFIG_PATH=$HOME/.local/lib/x86_64-linux-gnu/pkgconfig
HERE=$(cd "$(dirname "$0")" && pwd)
W=~/v3dtool
cd $W/mesa
if ! grep -q pgl_dump_variant src/broadcom/vulkan/v3dv_pipeline.c; then
    git apply "$HERE/mesa_pgl_dump.patch"
fi
ninja -C build
cd "$HERE"
gcc -O1 -g -Wall -I$W/mesa/include -o pgl_capture pgl_capture.c -ldl
export LD_LIBRARY_PATH=$HOME/.local/lib/x86_64-linux-gnu
export LD_PRELOAD=$W/mesa/build/src/broadcom/drm-shim/libv3d_noop_drm_shim.so
export V3D_GPU_ID=42                 # the shim defaults to 7.1 (Pi 5)
export MESA_SHADER_CACHE_DISABLE=true
ICD=$W/mesa/build/src/broadcom/vulkan/libvulkan_broadcom.so
clean() { sed 's/^MESA: info: //' | grep -v 'Opening  failed\|failed to stat DRM'; }
(echo "PGL MESA_REV $(git -C $W/mesa rev-parse --short=12 HEAD)"
 PGL_DUMP=1 ./pgl_capture $ICD 2>&1 | grep '^PGL \|^device') > pgl_mesa_dump.txt
V3D_DEBUG=cl ./pgl_capture $ICD 2>&1 | clean > pgl_v3dv_cl_dump.txt
V3D_DEBUG=vs,fs,qpu ./pgl_capture $ICD 2>&1 | clean > pgl_v3dv_shaders_dump.txt
python3 gen_pgl_shaders.py -o pgl_shaders.h
echo "dumps + pgl_shaders.h in $HERE"
