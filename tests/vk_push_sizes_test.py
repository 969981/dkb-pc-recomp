"""Builds and runs tests/vk_push_sizes.c on this machine's Vulkan device: the length() a compute shader reads for a
storage buffer bound through a push descriptor set and through an ordinary set.

MoltenVK binds no buffer size table for a push set (runtime/vk_pipeline.c push_fits), so the lowered shaders' length()
guards read 0 there. The test fails when an ordinary set reads wrong lengths, or when a push set does on a driver the
runtime still pushes storage buffers on (any but MoltenVK). Skipped without glslc or a Vulkan loader.
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cc', default='clang')
    ap.add_argument('--prefix', default='/opt/homebrew', help='where include/vulkan and lib/libvulkan are')
    args = ap.parse_args()
    if not shutil.which('glslc') or not (Path(args.prefix) / 'include/vulkan/vulkan.h').exists():
        print('skipped: no glslc or Vulkan headers')
        return
    pipeline = (ROOT / 'runtime/vk_pipeline.c').read_text(encoding='utf-8')
    if 'rt_knob("PUSH_SSBO", vk_caps.moltenvk ? "0" : "1")' not in pipeline:
        raise SystemExit('vk_pipeline.c: storage buffers are no longer kept out of push sets on MoltenVK')
    with tempfile.TemporaryDirectory(prefix='vk-push-sizes-') as tmp:
        tmp = Path(tmp)
        spv = tmp / 'len.spv'
        subprocess.run(['glslc', '-fshader-stage=comp', str(ROOT / 'tests/vk_push_sizes.comp'), '-o', str(spv)],
                       check=True)
        data = spv.read_bytes()
        rows = ', '.join(f'0x{b:02x}' for b in data)
        (tmp / 'vk_push_sizes_spv.h').write_text(
            f'static const unsigned char spv[] __attribute__((aligned(4))) = {{{rows}}};\n'
            f'static const unsigned spv_len = {len(data)};\n')
        exe = tmp / 'vk_push_sizes'
        subprocess.run([args.cc, '-O1', '-Wall', '-Werror', '-I', str(tmp), '-I', str(ROOT / 'runtime'),
                        '-I', f'{args.prefix}/include', str(ROOT / 'tests/vk_push_sizes.c'),
                        str(ROOT / 'runtime/spirv_ssbo_len.c'), f'-L{args.prefix}/lib', '-lvulkan', '-o', str(exe)],
                       check=True)
        rc = subprocess.run([str(exe)]).returncode
    if rc & 1:
        raise SystemExit('an ordinary descriptor set reads wrong storage buffer lengths')
    if rc & 4:
        raise SystemExit('a push set with the lengths in push constants (runtime/spirv_ssbo_len.c) reads wrong lengths')
    if rc & 2:
        mvk = sys.platform == 'darwin'
        print('push sets read wrong storage buffer lengths on this driver' +
              (' (MoltenVK: the runtime keeps storage buffers out of push sets)' if mvk else ''))
        if not mvk:
            raise SystemExit('push sets read wrong lengths on a driver the runtime pushes storage buffers on')


if __name__ == '__main__':
    main()
