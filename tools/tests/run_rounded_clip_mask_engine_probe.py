#!/usr/bin/env python3
"""Compile the real ShaderProgram and overflow mask, then exercise software GLES2/GLES3.

This standalone Linux diagnostic stubs metrics and asynchronous cache writes only. It
requires a C++23 compiler and EGL/GLES development headers. CXXFLAGS and LDFLAGS can
supply nonstandard include or library paths. --bench runs the shallow-shader comparison.
"""
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import tomllib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--bench', action='store_true')
parser.add_argument('--repo', type=Path, default=Path(__file__).resolve().parents[2])
args = parser.parse_args()
repo = args.repo.resolve()
ui = repo / 'andromeda-ui'
shader_path = ui / 'src/render/core/shader_program.cpp'
smooth_path = ui / 'src/render/programs/smooth_corner_glsl.h'
tokens = repo / 'protocol/design-tokens.toml'
smoothing = tomllib.loads(tokens.read_text())['radius']['smoothing']

# Keep the oracle's SDF and coverage function identical to the source; omit only the overflow branch.
clip = re.search(r'constexpr std::string_view kClipGlsl = R"\(([\s\S]*?)\)";', shader_path.read_text()).group(1)
smooth = re.search(r'inline constexpr std::string_view kGlsl = R"\(([\s\S]*?)\)";', smooth_path.read_text()).group(1)
clip = clip.replace('CLIP_COORD_X', 'gl_FragCoord.x').replace('CLIP_COORD_Y', 'gl_FragCoord.y')
clip = re.sub(r'#ifndef gl_FragCoord\.x\n.*?#endif\n', '', clip, flags=re.S)
clip = re.sub(r'#if CLIP_MASK_SUPPORTED\n.*?#endif\n', '', clip, flags=re.S)
clip = clip.replace('    } else if (u_clip_count == -2) {\n        coverage = 0.0;\n', '')
# The removed branch starts with the previous if's close brace; the final brace closes that if.
reference = (
    '#extension GL_OES_standard_derivatives : enable\n#define main unclipped_main\n'
    'precision mediump float;\nvoid main(){gl_FragColor=vec4(1.0);}\n'
    '#undef main\n#undef CORNER_SMOOTHING\n'
    f'#define CORNER_SMOOTHING {smoothing:.4f}\n'
    '#define smooth_rounded_box clip_rounded_box\nprecision highp float;\n' + smooth + clip
)
with tempfile.TemporaryDirectory(prefix='rounded-clip-proof-') as scratch:
    tmp = Path(scratch)
    (tmp / 'current.frag').write_text(reference)
    subprocess.run([
        'python3', str(ui / 'protocols/gen-design-tokens.py'), str(tokens),
        str(repo / 'protocol/theme-vocabulary.toml'), str(tmp / 'design_tokens.h')
    ], check=True)
    exe = tmp / 'probe'
    cmd = shlex.split(os.environ.get('CXX', 'c++')) + [
        '-std=c++23', '-O2', '-pthread', '-I' + str(ui / 'src'), '-I' + str(ui), '-I' + scratch,
        *shlex.split(os.environ.get('CXXFLAGS', '')),
        str(repo / 'tools/tests/rounded_clip_mask_engine_probe.cpp'), str(shader_path),
        '-Wl,--wrap=glTexImage2D,--wrap=glCheckFramebufferStatus,--wrap=glCompileShader,--wrap=glGenTextures,--wrap=glGenFramebuffers',
        *shlex.split(os.environ.get('LDFLAGS', '')), '-Wl,-l:libEGL.so.1', '-Wl,-l:libGLESv2.so.2', '-o', str(exe)
    ]
    subprocess.run(cmd, check=True)
    env = dict(os.environ, EGL_PLATFORM='surfaceless', LIBGL_ALWAYS_SOFTWARE='1',
               MESA_SHADER_CACHE_DISABLE='true', XDG_CACHE_HOME=str(tmp / 'cache'))
    if args.bench:
        for count in ('', '1'):
            bench_env = env.copy()
            if count:
                bench_env['LP_NUM_THREADS'] = count
            else:
                bench_env.pop('LP_NUM_THREADS', None)
            subprocess.run([str(exe), '--bench'], cwd=tmp, env=bench_env, check=True)
    else:
        for version in ('3.0', '2.0'):
            for flags in ([], ['--nibbles']):
                print('GLES', version, flags, flush=True)
                subprocess.run([str(exe), *flags], cwd=tmp, env=dict(env, MESA_GLES_VERSION_OVERRIDE=version), check=True)
