#!/usr/bin/env python3
"""Package verified SST runtimes with the portable updater. No user data is read."""
from pathlib import Path
import argparse,json,os,re,shutil,subprocess,sys,tempfile,textwrap,zipfile,hashlib,importlib.util
sys.path.insert(0,str(Path(__file__).resolve().parent))
import sst_launcher as updater
from publish import windows_release,linux_release,linux_generator,source_protocol,enforce_clean,zip_add
ROOT=Path(__file__).resolve().parents[1]
RELEASE='2026.10.29-scenes48'
SEQUENCE=202610290048

def seed_version(stage,feed,manifest,source_zip):
    updater.validate_manifest(manifest)
    rid=feed['release']['id']
    if not isinstance(rid,str) or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}',rid) or manifest.get('release_id')!=rid:
        raise updater.UpdateError('Portable release identity does not match its runtime manifest.')
    folder=stage/'versions'/rid
    if folder.exists() or folder.is_symlink():
        raise updater.UpdateError('Portable runtime already exists; choose a fresh destination.')
    prefix=feed['release']['platforms'][manifest['platform']].get('prefix','')
    if not isinstance(prefix,str) or (prefix and not prefix.endswith('/')):
        raise updater.UpdateError('Invalid portable runtime prefix.')
    if prefix:updater.safe_name(prefix[:-1])
    with zipfile.ZipFile(source_zip) as z:
        members={}
        for info in z.infolist():
            if info.is_dir():continue
            if not info.filename.startswith(prefix):
                raise updater.UpdateError('Unexpected portable runtime root.')
            name=info.filename[len(prefix):] if prefix else info.filename;updater.safe_name(name)
            if name in members:
                raise updater.UpdateError('Duplicate portable runtime member.')
            members[name]=info
        if members.keys()!=manifest['files'].keys():
            raise updater.UpdateError('Portable runtime does not contain the complete manifest file set.')
        if any(info.file_size!=manifest['files'][name]['size'] for name,info in members.items()):
            raise updater.UpdateError('Portable runtime file size differs from its manifest.')
        folder.parent.mkdir(parents=True,exist_ok=True)
        # Failed copies/checksums leave no partial version or active launcher state.
        with tempfile.TemporaryDirectory(prefix='.seed-',dir=folder.parent) as temporary:
            staged=Path(temporary)/'runtime';staged.mkdir()
            for name,info in members.items():
                path=staged/name;path.parent.mkdir(parents=True,exist_ok=True)
                with z.open(info) as src,path.open('wb') as dst:shutil.copyfileobj(src,dst,1024*1024)
                if updater.digest(path)!=manifest['files'][name]['sha256']:
                    raise updater.UpdateError('Portable runtime checksum differs from its manifest.')
                if manifest['platform'].startswith('linux'):path.chmod(updater.runtime_file_mode(name,manifest['entrypoint']))
            updater.atomic_json(staged/'installed-manifest.json',manifest)
            staged.rename(folder)
    updater.atomic_json(stage/'launcher-state.json',{'active':{'id':rid,'sequence':feed['release']['sequence'],'protocol':feed['release']['protocol'],'entrypoint':manifest['entrypoint']},'previous':None})

def markdown_text(markdown:str)->str:
    """Plain text of a player doc: no HTML comments, emphasis or link targets; tables become lists."""
    lines=re.sub(r'<!--.*?-->\n?','',markdown,flags=re.S).split('\n')
    def link(match):
        text,target=match[1],match[2]
        if target.startswith(('#','http://','https://')):return text
        return 'docs/'+target if text==target else f'{text} (docs/{target})'
    def inline(text):
        return re.sub(r'\[([^\]]+)\]\(([^)\s]+)\)',link,text).replace('**','').replace('`','"')
    separator=lambda line:bool(re.fullmatch(r'\|[\s|:-]+\|',line.strip()))
    out=[]
    for index,line in enumerate(lines):
        heading=re.match(r'^(#+)\s+(.*)$',line)
        if heading:
            title=inline(heading[2].strip());out+=[title,('=' if len(heading[1])==1 else '-')*len(title)]
        elif line.startswith('|'):
            # Header rows (followed by the |---| row) and separators are dropped.
            if separator(line) or (index+1<len(lines) and separator(lines[index+1])):continue
            cells=[inline(cell.strip()) for cell in line.strip().strip('|').split('|')]
            out+=textwrap.wrap('- '+cells[0]+': '+' | '.join(cells[1:]),100,subsequent_indent='  ',break_on_hyphens=False)
        else:
            out.append(inline(line).rstrip())
    return re.sub(r'\n{3,}','\n\n','\n'.join(out)).strip()+'\n'

def package_readme(root:Path=ROOT)->str:
    """READ-ME-FIRST.txt for the launcher ZIPs: a short header, then docs/playing.md as plain text."""
    header=('Skyward Sword Together - Update & Play\n\n'
            'Extract this ENTIRE ZIP into a writable folder. Open SST Update and Play.exe on Windows\n'
            'or Start SST.sh on Linux. The launcher opens a local browser window. No GitHub account\n'
            'is needed. Game files are not included: you need your own prepared game folder.\n\n'
            'Updates are checked at:\n'+updater.DEFAULT_FEED+'\n\n'
            'The rest of this file is docs/playing.md from the SST source.\n\n')
    return header+markdown_text((root/'docs/playing.md').read_text(encoding='utf-8'))

SOURCE_SUFFIXES={'.py','.c','.txt'}

def source_files(folder):
    """Launcher sources for the public source ZIP; links and unlisted file types are refused/skipped."""
    for current,dirs,files in os.walk(folder,followlinks=False):
        current=Path(current)
        for name in dirs+files:
            if (current/name).is_symlink():raise updater.UpdateError('Symlink in launcher sources: '+str(current/name))
        dirs[:]=sorted(d for d in dirs if d!='__pycache__' and not d.startswith('.'))
        for name in sorted(files):
            path=current/name
            if path.suffix in SOURCE_SUFFIXES and not name.startswith('.') and path.is_file():yield path

def stage_executable(relative:str,linux:bool)->bool:
    """Exec bits by policy, never from the checkout: only Start SST.sh and seeded Linux runtime programs."""
    parts=relative.split('/')
    if not linux:return False
    if relative=='Start SST.sh':return True
    return len(parts)>=3 and parts[0]=='versions' and updater.runtime_file_mode('/'.join(parts[2:]),'skyrecomp')==0o755

def zip_stage(stage,target,linux=False):
    try:
        with zipfile.ZipFile(target,'x',zipfile.ZIP_DEFLATED,compresslevel=6) as z:
            for p in sorted(stage.rglob('*'),key=lambda p:p.relative_to(stage).as_posix()):
                relative=p.relative_to(stage).as_posix()
                if p.is_file():zip_add(z,'SST/'+relative,p,executable=stage_executable(relative,linux))
    except FileExistsError:
        raise updater.UpdateError('Portable ZIP already exists; choose a new output path.') from None

def missing_inputs(root:Path,windows:Path,linux:Path)->list:
    """Every input a bundle needs that is absent, with how to get it; checked before any output is written."""
    needed=[(windows,'the verified Windows package ZIP (scripts/build-windows.py --package-only)'),
            (linux,'the Linux runtime (engine/build/skyrecomp)'),
            (root/'.deps/sst-launcher/python-windows/pythonw.exe','the embedded Windows Python (.deps/sst-launcher/python-windows)'),
            (root/'.deps/sst-launcher/ca-bundle.pem','a current public PEM CA bundle'),
            (root/'build/SST-Update-and-Play.exe','the launcher exe: copy SST-Update-and-Play.exe from the CI windows-runtime artifact (built from launcher/bootstrap_windows.c, see launcher/README.txt)'),
            (root/'client/build/sst-session-host','the Linux online helper (from the CI linux-runtime artifact, or make -C client build/sst-session-host)'),
            (root/'scripts/package_guard.py','the package guard'),
            *((root/'engine'/name,'the restored engine (scripts/restore-engine.py)') for name in
              ('runtime/cpu.h','runtime/simd.h','runtime/simd_fp.h','runtime/gamelib.h','tools/gamelib_entry.c','runtime/hle/hle_symbols.txt'))]
    missing=[f'{path} ({why})' for path,why in needed if Path(path).is_symlink() or not Path(path).is_file()]
    if not missing:missing+=unpinned_inputs(root)
    return missing

def unpinned_inputs(root:Path)->list:
    """The CA bundle and embedded Python must be the pinned downloads (scripts/publish-deps.json), never a
    system copy: their bytes go into the launcher ZIP, so the ZIP hash depends only on the pins."""
    script=root/'scripts/fetch-publish-deps.py'
    if script.is_symlink() or not script.is_file():return [f'{script} (the publishing prerequisite pins)']
    spec=importlib.util.spec_from_file_location('sst_fetch_publish_deps',script);deps=importlib.util.module_from_spec(spec);spec.loader.exec_module(deps)
    try:pins=deps.load_pins(root/'scripts/publish-deps.json')
    except deps.PublishDepsError as error:return [str(error)]
    return [problem for name in ('ca-bundle','python-windows') if (problem:=deps.check_installed(root,name,pins))]

def main():
    p=argparse.ArgumentParser();p.add_argument('--out',type=Path,required=True);p.add_argument('--windows',type=Path,default=ROOT/f'build/dist/SST-Windows-coop-protocol{source_protocol(ROOT)}.zip');p.add_argument('--linux',type=Path,default=ROOT/'engine/build/skyrecomp');p.add_argument('--id',default=RELEASE);p.add_argument('--sequence',type=int,default=SEQUENCE);p.add_argument('--protocol',type=int,default=source_protocol(ROOT));p.add_argument('--previous',type=Path);a=p.parse_args();out=a.out.absolute()
    missing=missing_inputs(ROOT,a.windows,a.linux)
    try:linux_generator(ROOT)  # (the pinned Linux game code generator sources, before any output is written)
    except updater.UpdateError as error:missing.append(str(error))
    if missing:raise updater.UpdateError('Nothing was built; these inputs are missing: '+'; '.join(missing))
    if out.is_symlink() or (out.exists() and not out.is_dir()):raise updater.UpdateError(f'--out {out} must be a folder.')
    out.parent.mkdir(parents=True,exist_ok=True)
    # Every asset is written to a private folder beside --out and moved in only after all of them
    # passed; a failure leaves --out exactly as it was (pre-existing files are never touched).
    staging=Path(tempfile.mkdtemp(prefix='.'+out.name+'.partial-',dir=staging_parent(out)))
    umask=os.umask(0);os.umask(umask);staging.chmod(0o777&~umask)  # a fresh --out gets mkdir's usual mode
    try:build(a,staging,out)
    finally:shutil.rmtree(staging,ignore_errors=True)

def device(path)->int:return os.stat(path).st_dev

def staging_parent(out:Path)->Path:
    """Where the private staging folder goes: beside --out, or inside an existing --out that is on
    another filesystem than its parent (a mount point), since a rename cannot cross filesystems."""
    if out.is_dir() and device(out)!=device(out.parent):return out
    return out.parent

def deliver(staging:Path,out:Path):
    """Move the finished assets into --out; refuse (nothing moved) if a name is already taken there."""
    names=sorted(p.name for p in staging.iterdir())
    if not out.exists():staging.rename(out);return
    taken=[n for n in names if (out/n).exists() or (out/n).is_symlink()]
    if taken:raise updater.UpdateError(f'{out} already has '+', '.join(taken)+'; nothing was written there. Use a fresh --out.')
    moved=[]
    try:
        for n in names:
            if (out/n).exists() or (out/n).is_symlink():raise updater.UpdateError(f'{out/n} appeared during the build; nothing was kept.')
            (staging/n).rename(out/n);moved.append(n)
    except BaseException:
        for n in moved:(out/n).rename(staging/n)
        raise

def build(a,out:Path,final:Path):
    windows=a.windows;runtime=ROOT/'.deps/sst-launcher/python-windows'
    # The embedded runtime is copied with links dereferenced; check it first.
    enforce_clean(runtime,'Embedded launcher Python')
    # Preserve source release ZIPs; publish update-friendly names with a separate manifest.
    wentry,wm=windows_release(windows,out,a.id,previous=a.previous)
    lentry,lm=linux_release(a.linux,out,a.id,ROOT)
    feed={'schema':1,'app':updater.APP_ID,'channel':'testing','release':{'id':a.id,'sequence':a.sequence,'protocol':a.protocol,'notes':f'Testing build {a.id}. Full campaign unverified. Boss/miniboss sync OFF.','platforms':{'windows-x86_64':wentry,'linux-x86_64':lentry}}}
    shutil.copy2(ROOT/'launcher/sst_launcher.py',out/'SST-Launcher.py')
    feed['launcher']={'version':updater.LAUNCHER_VERSION,'url':'SST-Launcher.py','size':(out/'SST-Launcher.py').stat().st_size,'sha256':updater.digest(out/'SST-Launcher.py')}
    updater.atomic_json(out/'sst-updates.json',feed)
    with tempfile.TemporaryDirectory(prefix='sst-launcher-package-',dir=ROOT/'build') as tmp:
        for platform,manifest in [('windows-x86_64',wm),('linux-x86_64',lm)]:
            stage=Path(tmp)/platform;stage.mkdir();shutil.copy2(ROOT/'launcher/sst_launcher.py',stage/'sst_launcher.py');shutil.copy2(ROOT/'.deps/sst-launcher/ca-bundle.pem',stage/'ca-bundle.pem');shutil.copy2(ROOT/'scripts/package_guard.py',stage/'package_guard.py')
            (stage/'updates').mkdir();updater.atomic_json(stage/'updates/sst-updates.json',feed)
            seed_version(stage,feed,manifest,out/feed['release']['platforms'][platform]['url'])
            (stage/'READ-ME-FIRST.txt').write_text(package_readme(ROOT),encoding='utf-8')
            if platform.startswith('windows'):
                shutil.copytree(runtime,stage/'launcher-runtime');shutil.copy2(ROOT/'build/SST-Update-and-Play.exe',stage/'SST Update and Play.exe')
                target=out/'SST-Launcher-Windows.zip'
            else:
                start=stage/'Start SST.sh';start.write_text('#!/bin/sh\nset -eu\nSST_LAUNCHER_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)\nexec python3 "$SST_LAUNCHER_DIR/sst_launcher.py" --app-dir "$SST_LAUNCHER_DIR" "$@"\n');start.chmod(0o755)
                target=out/'SST-Launcher-Linux.zip'
            zip_stage(stage,target,linux=platform.startswith('linux'))
            enforce_clean(target,target.name)
    # Public source for the launcher and publisher; no credentials or local settings.
    # Allowlist: only source and text files, never caches, logs or links.
    source=out/'SST-Launcher-Source.zip';assert not source.exists()
    with zipfile.ZipFile(source,'w',zipfile.ZIP_DEFLATED) as z:
        for p in sorted(source_files(ROOT/'launcher')):zip_add(z,p.relative_to(ROOT).as_posix(),p,executable=False)
    enforce_clean(out,'Launcher release folder')
    # SHA256SUMS.txt lists every file the finished --out will hold, pre-existing ones included.
    files={p.name:p for p in out.iterdir() if p.is_file()}
    if final.is_dir():
        enforce_clean(final,'Launcher release folder')
        for p in final.iterdir():
            if p.is_file() and p.name not in files:files[p.name]=p
    taken=[n for n in sorted(files) if final.is_dir() and files[n].parent==out and ((final/n).exists() or (final/n).is_symlink())]
    if taken:raise updater.UpdateError(f'{final} already has '+', '.join(taken)+'; nothing was written there. Use a fresh --out.')
    if 'SHA256SUMS.txt' in files:raise updater.UpdateError(f'{final} already has SHA256SUMS.txt; nothing was written there. Use a fresh --out.')
    (out/'SHA256SUMS.txt').write_text(''.join(updater.digest(files[n])+'  '+n+'\n' for n in sorted(files)))
    deliver(out,final)
    print(json.dumps({'output':str(final),'windows_launcher_bytes':(final/'SST-Launcher-Windows.zip').stat().st_size,'linux_launcher_bytes':(final/'SST-Launcher-Linux.zip').stat().st_size,'runtime':a.id,'protocol':a.protocol},indent=2))

if __name__=='__main__':
    try:main()
    except updater.UpdateError as error:sys.exit('build_bundle.py: '+str(error))
