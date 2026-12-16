"""Versioned ELF link interfaces for the frozen public Linux dependencies.

These objects describe symbols to the linker. Their function bodies trap and
must never be executed or packaged as runtime libraries. The runtime ZIP ships
real libraries built from the engine's pinned sources (tools/linux/build_deps.sh)
in lib/ beside the executable; bundle_libraries() checks that each one provides
every frozen symbol with its version, kind and object size.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess

SONAMES = ('libSDL3.so.0', 'libavformat.so.63', 'libavcodec.so.63',
           'libavutil.so.61', 'libswscale.so.10', 'libshaderc_shared.so.1')
# The packaged runtime finds its bundled libraries in lib/ beside it; each library finds its siblings.
RUNTIME_RUNPATH = '$ORIGIN/lib'
LIBRARY_RUNPATH = '$ORIGIN'
# Supplied by every glibc x86-64 system (the Vulkan loader must be the system's: it finds the GPU drivers).
SYSTEM_LIBRARY = re.compile(r'(?:(?:libc|libm|libdl|libpthread|librt|libresolv|libstdc\+\+|libgcc_s)\.so\.[0-9]+'
                            r'|libvulkan\.so\.1|ld-linux-x86-64\.so\.2)\Z')
FFMPEG_SONAMES = ('libavformat.so.63', 'libavcodec.so.63', 'libavutil.so.61', 'libswscale.so.10')
# SDL3 loads its video/audio/input backends at run time by these names; a build without their headers lacks them.
SDL_BACKENDS = (b'libX11.so.6', b'libwayland-client.so.0', b'libxkbcommon.so.0', b'libdecor-0.so.0',
                b'libpulse.so.0', b'libpipewire-0.3.so.0', b'libasound.so.2', b'libudev.so.1', b'libdbus-1.so.3')
IDENTIFIER = re.compile(r'[A-Za-z_][A-Za-z_0-9]*\Z')
VERSION = re.compile(r'[A-Za-z_][A-Za-z_0-9.]*\Z')

def validate_library(library):
    if library.get('soname') not in SONAMES:
        raise ValueError('Unknown Linux dependency SONAME')
    if not re.fullmatch('[0-9a-f]{64}', library.get('real_library_sha256', '')):
        raise ValueError('Missing real dependency identity')
    symbols = library.get('symbols')
    if not isinstance(symbols, list) or not 1 <= len(symbols) <= 2048:
        raise ValueError('Invalid interface symbol count')
    seen, versions = set(), set()
    for symbol in symbols:
        name, version = symbol.get('name', ''), symbol.get('version')
        if not isinstance(name, str) or not IDENTIFIER.fullmatch(name) or name in seen:
            raise ValueError('Invalid or duplicate interface symbol')
        seen.add(name)
        if symbol.get('kind') not in ('FUNC', 'OBJECT') or symbol.get('binding') not in ('GLOBAL', 'WEAK'):
            raise ValueError('Unsupported interface symbol type')
        size = symbol.get('size')
        if type(size) is not int or not 0 <= size <= 1024 * 1024:
            raise ValueError('Invalid interface symbol size')
        if version is not None and (not isinstance(version, str) or not VERSION.fullmatch(version)):
            raise ValueError('Invalid interface symbol version')
        versions.add(version)
    if len(versions) != 1:
        raise ValueError('Mixed/non-default symbol versions need explicit support')
    return library

def load_interfaces(path):
    path = Path(path)
    if path.is_symlink() or path.stat().st_size > 2 * 1024 * 1024:
        raise ValueError('Invalid link metadata file')
    config = json.loads(path.read_text())
    if config.get('format') != 1 or config.get('architecture') != 'x86_64-linux-gnu':
        raise ValueError('Unsupported interface format/architecture')
    libraries = config.get('libraries', [])
    if len(libraries) != len(SONAMES) or {r.get('soname') for r in libraries} != set(SONAMES):
        raise ValueError('Incomplete/duplicate link interfaces')
    for library in libraries:
        validate_library(library)
    return config

def interface_sources(library):
    validate_library(library)
    lines = ['// LINK ONLY: trap bodies are never runtime implementations.']
    for symbol in library['symbols']:
        name = symbol['name']
        lines.append(('.weak ' if symbol['binding'] == 'WEAK' else '.globl ') + name)
        if symbol['kind'] == 'FUNC':
            lines.extend(['.text', '.type ' + name + ', @function', name + ':',
                          '  .byte 0xcc', '.size ' + name + ', .-' + name])
        else:
            lines.extend(['.bss', '.balign 64', '.type ' + name + ', @object', name + ':',
                          '  .zero ' + str(max(1, symbol['size'])), '.size ' + name + ', ' + str(symbol['size'])])
    lines.append('.section .note.GNU-stack,"",@progbits')
    version = library['symbols'][0]['version']
    mapping = (version + ' { global:\n' + ''.join('  ' + s['name'] + ';\n' for s in library['symbols']) +
               ' local: *;\n};\n') if version else None
    return '\n'.join(lines) + '\n', mapping

def build_interfaces(config, destination, log, compiler='clang'):
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=False)
    for library in config['libraries']:
        assembly, mapping = interface_sources(library)
        name = library['soname']
        source = destination / (name + '.S')
        source.write_text(assembly)
        flags = []
        if mapping:
            version_file = destination / (name + '.map')
            version_file.write_text(mapping)
            flags.append('-Wl,--version-script=' + str(version_file))
        subprocess.run([compiler, '-shared', '-nostdlib', '-fuse-ld=lld',
            '-Wl,-soname,' + name, *flags, str(source), '-o', str(destination / name)],
            stdout=log, stderr=subprocess.STDOUT, check=True, timeout=60)
        linker_name = name.split('.so')[0] + '.so'
        (destination / linker_name).symlink_to(name)
    return destination

def inspect_elf(path):
    path = Path(path)
    with path.open('rb') as stream:
        header = stream.read(64)
    if (len(header) != 64 or header[:6] != b'\x7fELF\x02\x01' or
            struct.unpack_from('<H', header, 18)[0] != 62 or struct.unpack_from('<H', header, 16)[0] not in (2, 3)):
        raise ValueError('Expected an x86-64 ELF executable/shared object')
    env = dict(os.environ, LC_ALL='C')
    dynamic = subprocess.check_output(['readelf', '-d', str(path)], text=True, env=env, timeout=30)
    symbols = subprocess.check_output(['readelf', '--dyn-syms', '--wide', str(path)], text=True, env=env, timeout=30)
    needed = re.findall(r'\(NEEDED\).*\[([^]]+)\]', dynamic)
    imports = []
    for line in symbols.splitlines():
        fields = line.split()
        if len(fields) >= 8 and fields[6] == 'UND':
            imports.append(fields[7])
    soname = re.search(r'\(SONAME\).*\[([^]]+)\]', dynamic)
    return dict(machine='AMD64', needed=needed, imports=sorted(imports), soname=soname[1] if soname else None,
                search_path=re.findall(r'\((?:RPATH|RUNPATH)\).*\[([^]]*)\]', dynamic),
                has_runtime_search_path=bool(re.search(r'\((?:RPATH|RUNPATH)\)', dynamic)))

def defined_symbols(path):
    """name -> (version or None, kind, size) of each symbol the shared object defines (default versions only)."""
    env = dict(os.environ, LC_ALL='C')
    table = subprocess.check_output(['readelf', '--dyn-syms', '--wide', str(path)], text=True, env=env, timeout=30)
    found = {}
    for line in table.splitlines():
        fields = line.split()
        if len(fields) < 8 or not fields[0].endswith(':') or fields[6] == 'UND' or fields[3] not in ('FUNC', 'OBJECT', 'IFUNC'):
            continue
        name, default, version = fields[7].partition('@@')
        if '@' in name:
            continue  # a non-default (older) version
        found[name] = (version if default else None, 'FUNC' if fields[3] == 'IFUNC' else fields[3], int(fields[2], 0))
    return found

def validate_bundled_library(path, library):
    """A real dependency for lib/: its SONAME, every frozen symbol, $ORIGIN only, system or bundled needs."""
    validate_library(library)
    path = Path(path)
    if path.is_symlink() or not path.is_file():
        raise ValueError('Bundled library must be a regular file: ' + path.name)
    elf = inspect_elf(path)
    if elf['soname'] != library['soname'] or path.name != library['soname']:
        raise ValueError('Bundled library has the wrong SONAME: ' + path.name)
    if elf['search_path'] not in ([], [LIBRARY_RUNPATH]):
        raise ValueError('Bundled library may only search its own folder: ' + path.name)
    for name in elf['needed']:
        if name not in SONAMES and not SYSTEM_LIBRARY.fullmatch(name):
            raise ValueError(f'{path.name} needs {name}, neither bundled nor a base system library')
    defined = defined_symbols(path)
    for symbol in library['symbols']:
        have = defined.get(symbol['name'])
        if not have or have[0] != symbol['version'] or have[1] != symbol['kind'] or (
                symbol['kind'] == 'OBJECT' and have[2] != symbol['size']):
            raise ValueError(f'{path.name} does not provide the frozen symbol {symbol["name"]}')
    data = path.read_bytes()
    if library['soname'] in FFMPEG_SONAMES and (b'LGPL version 2.1 or later' not in data or any(
            flag in data for flag in (b'--enable-gpl', b'--enable-nonfree', b'--enable-version3'))):
        raise ValueError(path.name + ' is not an LGPL-2.1-or-later FFmpeg build')
    if library['soname'] == 'libSDL3.so.0' and not all(backend in data for backend in SDL_BACKENDS):
        raise ValueError('libSDL3.so.0 was built without its X11/Wayland/audio/input backends')
    return elf

def bundle_libraries(source, destination, config, patchelf='patchelf'):
    """Copy the six real libraries from source (a deps lib/ folder) into destination as regular files
    named by SONAME, make each search only its own folder, check them and return their SHA256."""
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=False)
    digests = {}
    for library in config['libraries']:
        name = library['soname']
        target = destination / name
        shutil.copyfile(Path(source) / name, target)  # (follows the deps folder's links)
        target.chmod(0o644)
        subprocess.run([patchelf, '--set-rpath', LIBRARY_RUNPATH, str(target)], check=True, timeout=60)
        validate_bundled_library(target, library)
        digests[name] = hashlib.sha256(target.read_bytes()).hexdigest()
    if sorted(p.name for p in destination.iterdir()) != sorted(digests):
        raise ValueError('Unexpected file among the bundled libraries')
    return digests

def validate_runtime(path, config, search_path=None):
    """The linked runtime: the real SONAMEs, frozen imports only, and no search path (search_path=None, as
    linked against the interfaces) or exactly the packaged one (RUNTIME_RUNPATH)."""
    elf = inspect_elf(path)
    if not set(SONAMES) <= set(elf['needed']) or elf['search_path'] != ([search_path] if search_path else []):
        raise ValueError('Runtime must reference the real dependency SONAMEs without a link-interface search path')
    exports = {s['name']:s['version'] for r in config['libraries'] for s in r['symbols']}
    for symbol in elf['imports']:
        name, _, version = symbol.partition('@')
        if name.startswith(('SDL_', 'shaderc_', 'av_', 'avcodec_', 'avformat_', 'avio_', 'avpriv_', 'sws_')):
            if name not in exports or (exports[name] or '') != version:
                raise ValueError('Runtime import not covered by the frozen ABI: ' + symbol)
    return elf
