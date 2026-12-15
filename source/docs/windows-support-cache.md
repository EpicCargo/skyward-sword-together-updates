# Restore a Windows support cache offline

The pinned SkyRecomp 2.0.2 Windows support download returned HTTP 404. If you
already have a matching SST dependency-cache backup and its separately preserved
SHA256 receipt, import it from this checkout's `source` directory:

```sh
python3 scripts/import-windows-support.py \
  --archive /path/to/verified-windows-v202-support-cache.zip \
  --sha256 HASH_FROM_THE_BACKUPS_SEPARATE_RECEIPT
```

Use the `archive_sha256` from the backup's `RESTORATION.json`, or the independently
preserved checksum from whoever supplied your trusted backup. A checksum embedded
only inside an otherwise untrusted ZIP does not establish its provenance.

The importer checks the outer ZIP hash, every member's inner SHA256, the selected
Windows release recipe, the complete support manifest and its CRC/SHA256 checks.
It rejects duplicate names, symlinks, traversal paths, unsupported members and
oversized archives. It imports only the allowlisted support files, manifests and
all required third-party notices. Archived generated import libraries and source
configuration are skipped. No executable is started and no HTTP request is made.

Existing identical files are reused. Conflicting files cause an error before
publication; keep them and use a fresh matching source checkout. Publication
cannot overwrite a file delivered concurrently. An interruption during publication
can leave verified files in the cache; rerun the same import to finish. The complete
support manifest is published last.

After a successful import, the existing command can reuse the complete cache and
notices without contacting the unavailable release:

```sh
python3 scripts/fetch-windows-support.py
```

The real preserved backup passed import and reuse with HTTP disabled: 341 archived
file hashes, 85 support files and 100 imported files including manifests/notices.
Twenty-one synthetic regressions also pass normally and with `python3 -O`.
See [the scalar validation record](../validation/windows-support-import-20261111.json).

This recovers dependencies from an existing backup. It does not provide a new
download source, cross compiler, system headers, game files or a complete Windows
build. Full builds retain their existing resource guards.

## Rebuild the cache from public sources

The upstream repository (`Apolinario-coder/SkyRecomp`) returned 404 on 2026-12-10, not just the
release asset. `engine-patches/windows-support-sources.json` pins a public origin
for 82 of the 85 support files. Each entry keeps the size, CRC32 and SHA256 that
was recorded from the official v2.0.2 ZIP, so the accepted bytes are unchanged:

```sh
python3 scripts/restore-engine.py   # engine checkout first; 8 files come from its base tree
python3 scripts/fetch-windows-support.py --public-sources --extra /path/to/separately-obtained-files
```

Every source archive is downloaded over HTTPS from an allowlisted host
(repo.msys2.org, www.python.org, files.pythonhosted.org, api.nuget.org; the
four FFmpeg DLLs below come as single files from raw.githubusercontent.com). Its
pinned SHA256 is checked before it is opened. Only the named members are read in
memory. Nothing is unpacked to disk or executed, and the MSYS2 `.pkg.tar.zst`
packages need the `zstd` command. Each file is then checked against its own pin
and published without overwriting. `support-manifest.json` is written only after
all 85 files verify, and the normal command reuses it afterwards. Verified
archives stay in `.deps/windows-upstream-v202/public-sources/`. That is 193 MB,
mostly the 157 MB Windows SDK NuGet package. The resulting manifest is
byte-identical to one from the official release, including its original
`validation` text. A clean-cache run on 2026-12-10 downloaded all 11 archives
and reproduced the preserved 85-file support folder and manifest exactly. The then
unsourced 7 files were supplied with `--extra`.

| Support files | Public source (version) |
|---|---|
| `SDL3.dll`, `libshaderc_shared.dll`, `libgcc_s_seh-1.dll`, `libstdc++-6.dll`, `libwinpthread-1.dll`, `libiconv-2.dll` | MSYS2 UCRT64 packages: sdl3 3.4.18-1, shaderc 2026.4-1, libgcc and libstdc++ 16.2.0-4, libwinpthread 14.0.0.r426.g4564ee4b5-1, libiconv 1.19-1 |
| `skygen/_internal/python313.dll`, `VCRUNTIME140*.dll`, `libffi-8.dll`, 7 `.pyd` | python.org `python-3.13.7-embed-amd64.zip` |
| 43 `skygen/_internal/api-ms-win-*.dll` and `ucrtbase.dll` | NuGet `Microsoft.Windows.SDK.CPP` 10.0.26100.4654, `c/Redist/10.0.26100.0/ucrt/DLLs/x64` |
| `unicorn.dll`, `capstone.dll`, lz4 `.pyd` and dist-info files | PyPI wheels unicorn 2.1.4 (cp37-abi3), capstone 5.0.9, lz4 4.4.5 (cp313) |
| lz4 `INSTALLER` and `RECORD` | pip-generated text, pinned inline |
| `Baloo2-*`, `icon.png`, `LICENSE*`, `skygen/_internal/rando/patch_variants.json` | Git blobs of the engine base tree (`patch_variants.json` with CRLF line endings, as in the Windows checkout) |
| `avcodec-63.dll`, `avformat-63.dll`, `avutil-61.dll`, `swscale-10.dll` | Upstream's first commit `98665773c7` (2026-10-17) at the repo root, still served by the unofficial forks `iWas-Coder/SkyRecomp` and `Tell-Shanks/SkyRecomp-Android` via raw.githubusercontent.com |

The FFmpeg DLLs are the LGPL FFmpeg 9.0.2 that `engine/tools/build_deps_windows.sh`
built in MSYS2 (embedded configure line: no `--enable-gpl` or `--enable-nonfree`;
`libavcodec license: LGPL version 2.1 or later`). Upstream committed them to the
repo before removing them in `cdf98b629c`. The forks are third-party copies with no
licence assertion of their own, so they are trusted only by pin: every URL names
the commit SHA, each download must match the file's size, CRC32 and SHA256, and a
missing or different mirror is skipped. If both mirrors are gone the files fall
through to `--extra` like the three below. Verified 2026-12-14: all 8 mirror URLs
served the pinned bytes, and a Wayback capture of upstream's `avutil-61.dll`
matches too.

These 3 files have no public binary origin. They are PyInstaller 6.12.0 output of
`tools/skygen.spec` under Python 3.13.7 that existed only in the deleted release
(not in any commit or branch of the surviving forks; the Wayback Machine has no
capture of them under the upstream repo or release URLs):

- `skygen/skygen.exe`, `skygen/lasgen.exe` (identical copies)
- `skygen/_internal/base_library.zip`

**Rebuilt byte-identically in CI.** `.github/workflows/windows-support-rebuild.yml`
("Rebuild unsourced Windows support files", `workflow_dispatch`) rebuilds these 3
and the 4 FFmpeg DLLs (the durable route if the mirrors disappear), and
its `compare` job fails unless every file matches its pin (size, CRC32, SHA256).
Verified in run 48643472097 (commit e2cd195). Its `windows-support-rebuilt-7`
artifact is already in `--extra` layout, so a clean PC needs no private backup:

```
python3 scripts/fetch-windows-support.py --public-sources --extra <artifact dir>
```

Facts the rebuild depends on:

- The official `skygen.exe` was frozen from a `gen.py` without base-tree line 539
  (`os.makedirs(args.outdir, exist_ok=True)`); every code object matches once it is
  removed. The bootloader matches the PyInstaller 6.12.0 wheel, not 6.22.3.
- PE timestamps and the exe's `SOURCE_DATE_EPOCH` are taken from the official
  files; `base_library.zip` members are byte-identical but are rewritten in the
  official member order (PyInstaller orders them by the hash seed).
- The FFmpeg DLLs embed their configure line, so the workflow reproduces the
  upstream build prefix. MSYS2 toolchain packages are sha-pinned; the runner image,
  MSYS2 base and pacman's transitive dependencies are not.

Any file supplied through `--extra` is accepted only if it matches its pin, so it
can equally come from a verified backup through the offline importer. Use the
pristine `engine-patches/base.txt` tree, not the patched engine: patch 0075 depends
on the bundled generator predating the throw-site patch.

The source archive pins are SHA256 values of what each official HTTPS origin
served on 2026-12-10. MSYS2 package signatures and python.org Sigstore bundles
were not checked separately.
