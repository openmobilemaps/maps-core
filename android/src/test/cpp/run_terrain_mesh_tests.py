"""Run recorded-GL-call tests on a desktop host, using GLES headers from the Android NDK."""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--gles-headers', type=Path, required=True, help='NDK toolchains/llvm/prebuilt/<host>/sysroot/usr/include')
args = parser.parse_args()
core = Path(__file__).resolve().parents[4]
with tempfile.TemporaryDirectory(prefix='terrain-mesh-gl-') as scratch:
    scratch = Path(scratch)
    # The production wrapper selects OpenGLES include paths on Apple hosts.
    # Supply the same GLES3 declarations without linking any graphics library.
    if sys.platform == 'darwin':
        for folder in ['GLES3', 'KHR']:
            shutil.copytree(args.gles_headers / folder, scratch / folder)
        for name in ['ES1/glext.h', 'ES2/gl.h', 'ES2/glext.h']:
            header = scratch / 'OpenGLES' / name
            header.parent.mkdir(parents=True, exist_ok=True)
            header.write_text('#include <GLES3/gl32.h>\n')
    includes = [scratch, core / 'shared/public', core / 'external/djinni/support-lib/cpp', core / 'android/src/main/cpp/graphics', core / 'android/src/main/cpp/graphics/objects']
    helper = next((core / 'shared').rglob('WebMercatorTessellation.h')).parent
    includes.append(helper)
    if sys.platform != 'darwin':
        includes.append(args.gles_headers)
    command = ['c++', '-std=c++23', '-Werror', '-Wunused', '-Wundef', '-Wno-reorder']
    command += ['-I' + str(path) for path in includes]
    command += [str(Path(__file__).with_name('TerrainMeshOpenGlTests.cpp')), str(core / 'android/src/main/cpp/graphics/objects/TerrainMeshOpenGl.cpp'), str(core / 'shared/src/graphics/terrain/TerrainMesh.cpp'), str(core / 'shared/public/Vec3D.cpp'), str(core / 'android/src/main/cpp/graphics/TerrainShaderStateOpenGl.cpp'), '-o', str(scratch / 'tests')]
    subprocess.run(command, check=True)
    subprocess.run([str(scratch / 'tests')], check=True)
