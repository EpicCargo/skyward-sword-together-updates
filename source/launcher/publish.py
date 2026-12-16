#!/usr/bin/env python3
"""Build public SST update assets and publish them with GitHub CLI; never stage project files."""
from __future__ import annotations
import argparse,hashlib,importlib.util,json,os,re,shutil,stat,subprocess,sys,time,zipfile
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
from sst_launcher import APP_ID,UpdateError,atomic_json,safe_name,digest,validate_manifest,runtime_file_mode

def source_protocol(root:Path=Path(__file__).resolve().parents[1])->int:
    """Wire protocol from SST_PROTO in client/src/sst_net.h; launcher copy when sources are absent."""
    try:return int(re.search(r'^#define SST_PROTO (\d+)$',(root/'client/src/sst_net.h').read_text(),re.M)[1])
    except (OSError,TypeError):
        from sst_online import SST_PROTO
        return SST_PROTO

def zip_date()->tuple:
    """Fixed member time so the same inputs give the same ZIP bytes; SOURCE_DATE_EPOCH overrides 1980-01-01."""
    epoch=os.environ.get('SOURCE_DATE_EPOCH')
    if epoch and epoch.isdigit():return max(time.gmtime(min(int(epoch),4354819198))[:6],(1980,1,1,0,0,0))  # ZIP dates end 2107-12-31 23:59:58
    return (1980,1,1,0,0,0)

def zip_add(z:zipfile.ZipFile,arcname:str,path:Path|None=None,data:bytes|None=None,executable:bool|None=None):
    """Add one member with no build-machine metadata: fixed time, 0644/0755 only, deflate level 6."""
    if data is None:data=Path(path).read_bytes()
    if executable is None:executable=path is not None and bool(Path(path).stat().st_mode&0o111)
    info=zipfile.ZipInfo(str(arcname).replace(os.sep,'/'),zip_date());info.create_system=3
    info.external_attr=(stat.S_IFREG|(0o755 if executable else 0o644))<<16
    z.writestr(info,data,compress_type=zipfile.ZIP_DEFLATED,compresslevel=6)

def enforce_clean(path:Path,label:str):
    """Fail closed unless scripts/package_guard.py finds no game data or personal info."""
    guard=Path(__file__).resolve().parents[1]/'scripts/package_guard.py'
    if guard.is_symlink() or not guard.is_file():raise UpdateError('scripts/package_guard.py is required before packaging or publishing.')
    spec=importlib.util.spec_from_file_location('sst_package_guard',guard);module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
    try:return module.enforce(path,label=label)
    except module.PackageGuardError as error:raise UpdateError(str(error)) from None

def windows_release(source: Path,out:Path,rid:str,platform='windows-x86_64',previous:Path|None=None):
    out.mkdir(parents=True,exist_ok=True);prefix='Skyward Sword Together/'
    name=f'SST-runtime-{platform}-{rid}.zip';archive=out/name
    manifest_name=f'sst-manifest-{platform}-{rid}.json'
    if archive.exists() or archive.is_symlink() or (out/manifest_name).exists() or (out/manifest_name).is_symlink():
        raise UpdateError('Output already exists; choose a new release ID/directory.')
    old=None
    if previous:
        old=json.loads(previous.read_text());validate_manifest(old)
        # A patch is keyed by its exact base build; the launcher refuses it on any other base.
        if old.get('platform')!=platform:raise UpdateError(f'The previous manifest is for {old.get("platform")}, not {platform}; no patch was built.')
        if not isinstance(old.get('release_id'),str) or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}',old['release_id']) or old['release_id']==rid:
            raise UpdateError('The previous manifest must name a different, valid release ID.')
    files={}
    with zipfile.ZipFile(source) as z:
        for info in z.infolist():
            if info.is_dir():continue
            if not info.filename.startswith(prefix):raise UpdateError('Unexpected source package root.')
            relative=safe_name(info.filename[len(prefix):])
            if relative in files:raise UpdateError('Duplicate filenames in source package.')
            with z.open(info) as f:sha=hashlib.file_digest(f,'sha256').hexdigest()
            files[relative]={'sha256':sha,'size':info.file_size}
    manifest={'schema':1,'app':APP_ID,'release_id':rid,'platform':platform,'entrypoint':'skyrecomp.exe','files':files}
    validate_manifest(manifest);shutil.copyfile(source,archive)
    atomic_json(out/manifest_name,manifest)
    entry={'url':archive.name,'size':archive.stat().st_size,'sha256':digest(archive),'prefix':prefix,'kind':'full',
           'manifest':manifest_name,'manifest_sha256':digest(out/manifest_name)}
    if old:
        changed={n for n,m in files.items() if old['files'].get(n)!=m};patch=out/f'SST-patch-{platform}-{old["release_id"]}-to-{rid}.zip'
        with zipfile.ZipFile(source) as src,zipfile.ZipFile(patch,'x',zipfile.ZIP_DEFLATED,compresslevel=6) as dst:
            for n in sorted(changed):zip_add(dst,prefix+n,data=src.read(prefix+n),executable=False)
        entry['patches']={old['release_id']:{'url':patch.name,'size':patch.stat().st_size,'sha256':digest(patch),'prefix':prefix}}
    return entry,manifest

# Linux game code generator: the Windows skygen.exe is PyInstaller-frozen from the PRISTINE engine base tree
# (engine-patches/base.txt; .github/workflows/windows-support-rebuild.yml), so Linux ships the same base-tree
# sources run by the player's Python. The patched tree's gen.py/patches.py add test-only Windows-CRT site patches.
# Git blob ids (found in any restored engine, whatever its commit ids) and SHA256 of the exact bytes.
LINUX_GENERATOR={
    'skygen/gen.py':('a62d6955f93484c974b53eb3e30bc9b01214b4e2','fad9419cbfc4b7538bc659749819173de20d2eb984f0c231a3a476a27dd9e5ec'),
    'skygen/lifter.py':('ab9987e5012cd8d966be2b2e8cb2df111920c91b','698cc14400b3c9f83530fa2a3c1c9fdc5c9a6819cca7c76d7708f970039dba79'),
    'skygen/analyze.py':('b9091ede3ebf4d4758d024710a236f1a2cac290a','6839cbaee754a6c58669c58b77fb0ab543ac2be70ecf0ca32c9adf8f0e6b4283'),
    'skygen/nso.py':('a4c81abbadeaf771af61a57d0ceb2f1bf7a0e02c','edff083720f9ccdd6074a81197a718e4ee3c63f5aad5e5005423ec6b43ff14ab'),
    'skygen/patches.py':('5575e5491e244ff2ca6593c7e9e52dd69e5635ef','11bb56a620f0a4045055191eed452e14afdbc482ff1d42db985b43891c186292'),
    'skygen/simd_c.py':('ab82f3826f68d6eda8e7b651391def8515343a95','1db85aaa51e1bd95281744e53c8199e7f745044f735124aef567ec00da28fbeb'),
    'skygen/rando/patch_variants.json':('61449ce5d869e03cf418f7474218e2169b988b40','1fad38a70e6b8470d0340b89a27c3e17702a13e64c8ec21508f604b3d559eb76'),
}
# The runtime (engine runtime/gamebuild.c find_tools) runs <exe dir>/skygen/skygen with the same arguments as
# gen.py. The launcher sets SST_GEN_PYTHON to a Python with capstone, unicorn and lz4; hash seed 0 as in skygen.spec.
LINUX_GENERATOR_WRAPPER=(b'#!/bin/sh\n'
    b'# SST game code generator for Linux: the engine base tree\'s tools/gen.py, run with the launcher\'s Python.\n'
    b'PYTHONHASHSEED=0\nPYTHONDONTWRITEBYTECODE=1\nexport PYTHONHASHSEED PYTHONDONTWRITEBYTECODE\n'
    b'exec "${SST_GEN_PYTHON:-python3}" "$(dirname "$0")/gen.py" "$@"\n')

def linux_generator(project:Path)->dict:
    """The pinned generator files by package name, read from the restored engine's git objects."""
    engine=project/'engine';files={}
    for name,(blob,sha) in LINUX_GENERATOR.items():
        try:data=subprocess.run(['git','-C',str(engine),'cat-file','blob',blob],capture_output=True,check=True,timeout=60).stdout
        except (OSError,subprocess.SubprocessError):data=None
        if data is None or hashlib.sha256(data).hexdigest()!=sha:
            raise UpdateError(f'The Linux game code generator source {name} (engine base blob {blob}) is missing or different; restore the engine with scripts/restore-engine.py.')
        files[name]=data
    files['skygen/skygen']=LINUX_GENERATOR_WRAPPER
    return files

# The Linux runtime ZIP is self-contained like the Windows one: the CI artifact (scripts/build-linux-runtime-ci.py)
# ships skyrecomp with RUNPATH $ORIGIN/lib, these real libraries in lib/ and their licences in licenses/.
LINUX_LIBRARIES=('libSDL3.so.0','libavformat.so.63','libavcodec.so.63','libavutil.so.61','libswscale.so.10','libshaderc_shared.so.1')
LINUX_RUNPATH='$ORIGIN/lib'

def linux_bundle(binary:Path)->dict:
    """lib/ and licenses/ of the CI artifact beside binary, checked against its BUILD-RECEIPT.json."""
    folder=Path(binary).parent;missing='The Linux runtime must come from the CI linux-runtime artifact (skyrecomp, lib/, licenses/, BUILD-RECEIPT.json)'
    try:receipt=json.loads((folder/'BUILD-RECEIPT.json').read_text())
    except (OSError,ValueError):raise UpdateError(missing+'; BUILD-RECEIPT.json is missing.') from None
    if receipt.get('runtime_search_path')!=LINUX_RUNPATH or receipt.get('binary_sha256')!=digest(binary):
        raise UpdateError(missing+'; this skyrecomp is not the one its receipt describes.')
    if not isinstance(receipt.get('bundled_libraries'),dict) or sorted(receipt['bundled_libraries'])!=sorted(LINUX_LIBRARIES):
        raise UpdateError(missing+'; the receipt does not list the six bundled libraries.')
    files={}
    for name in LINUX_LIBRARIES:
        path=folder/'lib'/name
        if path.is_symlink() or not path.is_file() or digest(path)!=receipt['bundled_libraries'][name]:
            raise UpdateError(f'The bundled library lib/{name} is missing or differs from BUILD-RECEIPT.json.')
        files['lib/'+name]=path
    extra=sorted({p.name for p in (folder/'lib').iterdir()}-set(LINUX_LIBRARIES))
    if extra:raise UpdateError('Unexpected file in the Linux lib/ folder: '+extra[0])
    licenses=folder/'licenses'
    for required in ('linux-third-party.txt','linux-libraries/FFmpeg/COPYING.LGPLv2.1','linux-libraries/SDL3/LICENSE.txt','linux-libraries/shaderc/LICENSE'):
        if not (licenses/required).is_file():raise UpdateError(f'The licence notice licenses/{required} is missing.')
    for path in sorted(licenses.rglob('*')):
        if path.is_symlink():raise UpdateError('Licence notices must be regular files.')
        if path.is_file():files['licenses/'+path.relative_to(licenses).as_posix()]=path
    return files

def linux_release(binary:Path,out:Path,rid:str,project:Path):
    platform='linux-x86_64';archive=out/f'SST-runtime-{platform}-{rid}.zip'
    mn=f'sst-manifest-{platform}-{rid}.json'
    if archive.exists() or archive.is_symlink() or (out/mn).exists() or (out/mn).is_symlink():
        raise UpdateError('Output already exists; choose a new release ID/directory.')
    online={'sst-session-host':project/'client/build/sst-session-host'}
    for source,name in [('sst_online_init.py','__init__.py'),('sst_online.py','sst_online.py'),('sst_online_transport.py','sst_online_transport.py')]:
        online['online/'+name]=project/'launcher'/source
    if any(path.is_symlink() or not path.is_file() for path in online.values()):
        raise UpdateError('The Linux online helper and all three companion modules are required regular files.')
    mapping={'skyrecomp':binary,**online,**linux_bundle(binary)}
    # Optional: the launcher's Test connection button runs this checksum-verified checker.
    # `make build/sst-network-check` and the test build's `network_check` come from the same source.
    for checker in (project/'client/build/sst-network-check',project/'client/build/network_check'):
        if checker.is_file() and not checker.is_symlink():mapping['sst-network-check']=checker;break
    # Checksum-verified copy for the launcher's Save diagnostics guard.
    guard=project/'scripts/package_guard.py'
    if guard.is_file() and not guard.is_symlink():mapping['online/package_guard.py']=guard
    font=project/'engine/fonts/Baloo2-SemiBold.ttf'
    if font.exists():mapping[font.name]=font
    for n in ['cpu.h','simd.h','simd_fp.h','gamelib.h']:mapping['gamelib-src/'+n]=project/'engine/runtime'/n
    mapping['gamelib-src/gamelib_entry.c']=project/'engine/tools/gamelib_entry.c';mapping['gamelib-src/hle_symbols.txt']=project/'engine/runtime/hle/hle_symbols.txt'
    mapping['README-SST.txt']=project/'docs/windows-package-readme.txt'
    data={n:p.read_bytes() for n,p in mapping.items()};data.update(linux_generator(project))
    manifest={'schema':1,'app':APP_ID,'release_id':rid,'platform':platform,'entrypoint':'skyrecomp','files':{n:{'sha256':hashlib.sha256(b).hexdigest(),'size':len(b)} for n,b in data.items()}}
    validate_manifest(manifest)
    out.mkdir(parents=True,exist_ok=True)
    with zipfile.ZipFile(archive,'x',zipfile.ZIP_DEFLATED,compresslevel=6) as z:
        for n,b in sorted(data.items()):zip_add(z,n,data=b,executable=runtime_file_mode(n,'skyrecomp')==0o755)
    atomic_json(out/mn,manifest)
    return {'url':archive.name,'size':archive.stat().st_size,'sha256':digest(archive),'prefix':'','kind':'full','manifest':mn,'manifest_sha256':digest(out/mn)},manifest

def github_publish(gh:Path,repo:str,folder:Path,tag:str,title:str,notes:str|None=None):
    if not re.fullmatch(r'[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+',repo):raise UpdateError('Invalid GitHub repository.')
    # Last gate before anything leaves this machine, ahead of every gh call: all assets that would upload.
    enforce_clean(folder,'Release folder')
    owner=repo.split('/')[0];actual=subprocess.check_output([str(gh),'api','user','--jq','.login'],text=True).strip()
    if actual.casefold()!=owner.casefold():raise UpdateError(f'GitHub CLI is signed in as {actual}; expected {owner}.')
    exists=subprocess.run([str(gh),'repo','view',repo,'--json','isPrivate'],capture_output=True,text=True)
    if not exists.returncode and json.loads(exists.stdout)['isPrivate']:raise UpdateError('The selected repository is private. It was left unchanged; use a dedicated public update repository.')
    if exists.returncode:
        subprocess.run([str(gh),'repo','create',repo,'--public','--description','Verified Skyward Sword Together testing releases. No game files, console keys or saves.','--add-readme'],check=True)
    note=folder/'release-notes.txt';note.write_text(notes or 'Skyward Sword Together testing build.\n\nExtract SST-Launcher-Windows.zip once and open SST Update and Play.exe.\nGame files and saves are not included. Boss/miniboss sync remains OFF.\nFull campaign and separate-PC internet play remain unverified.\n\nFuture builds: click Update & Play. Friends should use the same runtime build/protocol.\n',encoding='utf-8')
    assets=[p for p in folder.iterdir() if p.is_file() and p.name!='release-notes.txt']
    # Draft keeps the latest update feed unchanged until every verified asset is uploaded.
    subprocess.run([str(gh),'release','create',tag,'--repo',repo,'--draft','--title',title,'--notes-file',str(note),*[str(p) for p in assets]],check=True)
    subprocess.run([str(gh),'release','edit',tag,'--repo',repo,'--draft=false','--latest'],check=True)

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--windows',type=Path,required=True);p.add_argument('--linux',type=Path);p.add_argument('--out',type=Path,required=True);p.add_argument('--id',required=True);p.add_argument('--sequence',type=int,required=True);p.add_argument('--protocol',type=int,default=source_protocol());p.add_argument('--previous',type=Path);p.add_argument('--publish',action='store_true');p.add_argument('--repo',default='EpicCargo/skyward-sword-together-updates');p.add_argument('--gh',type=Path);a=p.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}',a.id):p.error('Invalid release ID')
    a.out.mkdir(parents=True,exist_ok=True)
    entry,manifest=windows_release(a.windows,a.out,a.id,previous=a.previous);platforms={'windows-x86_64':entry}
    if a.linux:platforms['linux-x86_64']=linux_release(a.linux,a.out,a.id,Path(__file__).resolve().parents[1])[0]
    atomic_json(a.out/'sst-updates.json',{'schema':1,'app':APP_ID,'channel':'testing','release':{'id':a.id,'sequence':a.sequence,'protocol':a.protocol,'notes':'Experimental co-op; boss/miniboss sync off.','platforms':platforms}})
    enforce_clean(a.out,'Release folder')
    print(a.out/'sst-updates.json')
    if a.publish:
        if not a.gh:p.error('--gh is required for publishing')
        github_publish(a.gh,a.repo,a.out,'sst-'+a.id,'SST '+a.id)

if __name__=='__main__':
    try:main()
    except UpdateError as error:sys.exit('publish.py: '+str(error))
