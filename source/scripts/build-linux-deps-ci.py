#!/usr/bin/env python3
"""Build the Linux runtime's shared libraries on a guarded CI runner.

Runs the restored engine's tools/linux/build_deps.sh (the script that built the
v2.0.2 AppImage's libraries): SDL 3.4.16, an LGPL-only FFmpeg 9.0.2 and shaderc
2026.3, each fetched from a pinned URL and SHA256 (shaderc's glslang/SPIRV
sources by pinned git commit). The output folder holds lib/ (the six SONAMEs,
checked against the frozen link interfaces), licenses/ and DEPS-RECEIPT.json.
No game files are used and nothing is executed from the built libraries.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

from linux_link_interfaces import bundle_libraries, load_interfaces

ROOT = Path(__file__).resolve().parents[1]
INTERFACES = ROOT / 'third_party/linux-link-interfaces-v202.json'
# The engine base tree's tools/linux/build_deps.sh: its pins decide every library byte, so a change is refused.
BUILD_DEPS = 'tools/linux/build_deps.sh'
BUILD_DEPS_SHA256 = '71ed9560c06383ea7a7af03ee9941526d231b051b97e8debc20453874210d290'
SOURCES = {
    'SDL3': dict(license='Zlib', version='3.4.16',
                 url='https://github.com/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-3.4.16.tar.gz',
                 sha256='7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68'),
    'FFmpeg': dict(license='LGPL-2.1-or-later', version='9.0.2', url='https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz',
                   sha256='8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e'),
    'shaderc': dict(license='Apache-2.0 (glslang: BSD-3-Clause and others; SPIRV-Tools: Apache-2.0; SPIRV-Headers: MIT)',
                    version='2026.3', url='https://github.com/google/shaderc/archive/refs/tags/v2026.3.tar.gz',
                    sha256='ee493ccf1b3038b4ef2fe024664c5eb2dc4bcc1f6b05b33e3909de0e19c81024'),
}
# Notices copied from the unpacked sources (deps-build/<folder>): component -> (folder, required file names).
NOTICES = {
    'SDL3': ('sdl', ('LICENSE.txt',)),
    'FFmpeg': ('ffmpeg', ('COPYING.LGPLv2.1', 'LICENSE.md')),
    'shaderc': ('shaderc', ('LICENSE',)),
    'glslang': ('shaderc/third_party/glslang', ()),
    'SPIRV-Tools': ('shaderc/third_party/spirv-tools', ()),
    'SPIRV-Headers': ('shaderc/third_party/spirv-headers', ()),
}

def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()

def collect_notices(work, destination):
    """licenses/<component>/<file>: the required files plus any top-level LICENSE*/COPYING*/NOTICE*."""
    copied = {}
    for component, (folder, required) in NOTICES.items():
        source = Path(work) / folder
        names = set(required) | {p.name for p in source.iterdir() if p.is_file() and not p.is_symlink()
                                 and p.name.upper().startswith(('LICENSE', 'COPYING', 'NOTICE'))} if source.is_dir() else set()
        # FFmpeg's GPL/LGPLv3 texts are not this build's licence; leave them out.
        names -= {'COPYING.GPLv2', 'COPYING.GPLv3', 'COPYING.LGPLv3'}
        if not names or not all((source / name).is_file() for name in required):
            raise RuntimeError(f'Licence notice missing for {component} in {source}')
        for name in sorted(names):
            data = (source / name).read_bytes()
            if b'\0' in data:
                raise RuntimeError('Unexpected non-text licence notice ' + name)
            target = Path(destination) / component / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            copied[f'{component}/{name}'] = sha(target)
    return copied

def build(output):
    if os.environ.get('GITHUB_ACTIONS') != 'true' or not os.environ.get('SST_RESOURCE_RUNNER_PID'):
        raise RuntimeError('Use the guarded GitHub Actions worker; it downloads and compiles the pinned sources')
    config = load_interfaces(INTERFACES)
    engine = ROOT / 'engine'
    script = engine / BUILD_DEPS
    if script.is_symlink() or sha(script) != BUILD_DEPS_SHA256:
        raise RuntimeError('The engine dependency build script differs from the pinned one')
    output = Path(output)
    output.mkdir(parents=True, exist_ok=False)
    with (output.parent / (output.name + '.log')).open('x') as log:
        subprocess.run(['bash', str(script), 'x86_64'], cwd=engine, stdout=log, stderr=subprocess.STDOUT, check=True,
                       env=dict(os.environ, MAKEFLAGS='', MFLAGS=''))
    prefix = engine / 'build/linux/x86_64/deps'
    configuration = (prefix / 'lib/pkgconfig/libavcodec.pc').read_text()
    if any(flag in configuration for flag in ('--enable-gpl', '--enable-nonfree', '--enable-version3')):
        raise RuntimeError('FFmpeg must be the LGPL-2.1-or-later build')
    libraries = bundle_libraries(prefix / 'lib', output / 'lib', config)
    notices = collect_notices(engine / 'build/linux/x86_64/deps-build', output / 'licenses')
    receipt = dict(scope='Linux runtime shared libraries from pinned sources; no game files',
                   build_script=BUILD_DEPS, build_script_sha256=BUILD_DEPS_SHA256, sources=SOURCES,
                   libraries=libraries, licenses=notices, interface_metadata_sha256=sha(INTERFACES),
                   compiler=subprocess.check_output(['clang', '--version'], text=True).splitlines()[0],
                   glibc=os.confstr('CS_GNU_LIBC_VERSION'))
    (output / 'DEPS-RECEIPT.json').write_text(json.dumps(receipt, indent=2) + '\n')
    shutil.rmtree(engine / 'build/linux/x86_64/deps-build')  # (sources and objects; lib/ was copied)
    print(json.dumps(dict(libraries=libraries)), flush=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, default=ROOT / 'build/linux-deps')
    build(parser.parse_args().out)

if __name__ == '__main__':
    main()
