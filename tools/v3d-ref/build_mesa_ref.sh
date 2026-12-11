#!/bin/bash
# build_mesa_ref.sh - dev-PC reference tool for the V3D bring-up (run in WSL
# Ubuntu, no sudo needed). Builds Mesa's v3dv + the v3d drm-shim, then runs
# tri.c (one Vulkan triangle) on the shim so Mesa dumps the exact control
# lists, shader records, uniforms and QPU code it would send to a V3D 4.2:
#   V3D_DEBUG=cl            -> decoded CLs + all BO contents (tri_v3dv_cl_dump.txt)
#   V3D_DEBUG=vs,fs,cs,qpu  -> NIR + QPU disassembly   (tri_v3dv_shaders_dump.txt)
# src/kernel/v3d_tri_shaders.h was generated from these dumps. Nothing here
# runs on the Pi. Mesa is MIT; libdrm is MIT.
#
# Shaders: glslangValidator -V --vn tri_vert -o tri_vert.h tri.vert (and frag),
# from the Windows Vulkan SDK.
set -e
export PATH=$HOME/.local/bin:/usr/local/bin:/usr/bin:/bin
export PKG_CONFIG_PATH=$HOME/.local/lib/x86_64-linux-gnu/pkgconfig
HERE=$(cd "$(dirname "$0")" && pwd)
W=~/v3dtool; mkdir -p $W && cd $W
python3 -m pip install --user meson ninja mako pyyaml packaging pkgconf
[ -e $HOME/.local/bin/pkg-config ] || ln -s $HOME/.local/bin/pkgconf $HOME/.local/bin/pkg-config
[ -d drm ]  || git clone --depth 1 https://gitlab.freedesktop.org/mesa/drm.git
[ -d mesa ] || git clone --depth 1 https://gitlab.freedesktop.org/mesa/mesa.git
(cd drm && [ -d build ] || meson setup build --prefix=$HOME/.local -Dauto_features=disabled -Dtests=false) && ninja -C drm/build install
cd mesa
[ -d build ] || meson setup build -Dvulkan-drivers=broadcom -Dgallium-drivers= -Dplatforms= \
    -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
    -Dllvm=disabled -Dzstd=disabled -Dlibunwind=disabled -Dvalgrind=disabled -Dbuildtype=debug \
    -Dtools=drm-shim
ninja -C build
mkdir -p $W/tri && cd $W/tri
cp $HERE/tri.c $HERE/tri_vert.h $HERE/tri_frag.h .
gcc -O1 -g -I$W/mesa/include -o tri tri.c -ldl
export LD_LIBRARY_PATH=$HOME/.local/lib/x86_64-linux-gnu
export LD_PRELOAD=$W/mesa/build/src/broadcom/drm-shim/libv3d_noop_drm_shim.so
export V3D_GPU_ID=42          # the shim defaults to 7.1 (Pi 5)
V3D_DEBUG=cl ./tri $W/mesa/build/src/broadcom/vulkan/libvulkan_broadcom.so 2>&1 | sed 's/^MESA: info: //' > tri_v3dv_cl_dump.txt
V3D_DEBUG=vs,fs,cs,qpu ./tri $W/mesa/build/src/broadcom/vulkan/libvulkan_broadcom.so 2>&1 | sed 's/^MESA: info: //' > tri_v3dv_shaders_dump.txt
echo "dumps in $W/tri"
