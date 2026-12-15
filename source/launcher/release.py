#!/usr/bin/env python3
"""One-command publication of an already verified SST build; no project git writes."""
import argparse,datetime,hashlib,importlib.util,json,re,subprocess,sys,urllib.request,zipfile
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
from sst_launcher import digest,fetch_json,location,UpdateError
from publish import github_publish
ROOT=Path(__file__).resolve().parents[1]
ONLINE_COMPANIONS={
 'online/__init__.py':'launcher/sst_online_init.py',
 'online/sst_online.py':'launcher/sst_online.py',
 'online/sst_online_transport.py':'launcher/sst_online_transport.py',
}
ONLINE_VERIFIED=('client/build/sst-session-host',*ONLINE_COMPANIONS.values(),'launcher/sst_launcher.py')
def verify_online_inputs(windows,binaries,project=None):
 """Attest new online release inputs; legacy packages retain their old contract."""
 project=Path(project) if project is not None else ROOT
 prefix='Skyward Sword Together/'
 try:
  with zipfile.ZipFile(windows) as archive:
   members={entry.filename:entry for entry in archive.infolist() if not entry.is_dir()}
   online=any(name==prefix+'sst-session-host.exe' or name.startswith(prefix+'online/') for name in members)
   if not online:return False
   required={prefix+'sst-session-host.exe',*(prefix+name for name in ONLINE_COMPANIONS)}
   if not required<=members.keys():raise UpdateError('The verified Windows package has incomplete online support.')
   for relative in ONLINE_VERIFIED:
    path=project/relative;expected=binaries.get(relative)
    if not isinstance(expected,str) or not re.fullmatch(r'[a-f0-9]{64}',expected) or path.is_symlink() or not path.is_file() or digest(path)!=expected:
     raise UpdateError('Online release inputs differ from validation; verify the helper, companion modules and launcher before publishing.')
   for member,relative in ONLINE_COMPANIONS.items():
    with archive.open(prefix+member) as source:
     if hashlib.file_digest(source,'sha256').hexdigest()!=binaries[relative]:
      raise UpdateError('Windows online companions differ from the verified launcher sources.')
 except (OSError,zipfile.BadZipFile,KeyError):
  raise UpdateError('Online release provenance could not be verified.') from None
 return True
LAUNCHER_EXE='build/SST-Update-and-Play.exe'
def verify_launcher_exe(binaries,project=None,publish=False):
 """The launcher shortcut exe must be the CI artifact's (copied to build/); only a dry run may use an older verification without it."""
 path=(Path(project) if project is not None else ROOT)/LAUNCHER_EXE
 expected=binaries.get('windows/SST-Update-and-Play.exe')
 if expected is None:
  if publish:raise UpdateError('The verification folder has no CI-built launcher exe (windows/SST-Update-and-Play.exe); write it again from a CI windows-runtime artifact that ships SST-Update-and-Play.exe.')
  return path
 if path.is_symlink() or not path.is_file():return path  # build_bundle.py names every missing input together
 if not isinstance(expected,str) or digest(path)!=expected:raise UpdateError(f'{LAUNCHER_EXE} differs from the CI artifact\'s SST-Update-and-Play.exe; copy it from the artifact.')
 return path
GH='.deps/sst-launcher/gh_2.103.3_linux_amd64/bin/gh'
def verify_pinned_gh(gh,project=None):
 """The default --gh must be the pinned GitHub CLI download (scripts/publish-deps.json); an explicit --gh is the caller's."""
 project=Path(project) if project is not None else ROOT
 if Path(gh)!=project/GH:return
 script=project/'scripts/fetch-publish-deps.py'
 if script.is_symlink() or not script.is_file():raise UpdateError(f'{script} is missing; it checks the pinned GitHub CLI. Nothing was built.')
 spec=importlib.util.spec_from_file_location('sst_fetch_publish_deps',script);deps=importlib.util.module_from_spec(spec);spec.loader.exec_module(deps)
 try:problem=deps.check_installed(project,'gh',deps.load_pins(project/'scripts/publish-deps.json'))
 except (OSError,deps.PublishDepsError) as error:problem=str(error)
 if problem:raise UpdateError(f'The pinned GitHub CLI is not ready: {problem}. Nothing was built.')
def read_record(folder,name):
 """One JSON record of the verification folder, or a sentence saying how to get it."""
 try:return json.loads((Path(folder)/name).read_text(encoding='utf-8'))
 except (OSError,ValueError):raise UpdateError(f'{Path(folder)/name} is missing or unreadable. Write the verification folder with scripts/make-verification.py first (docs/windows-testing.md, Release sequence).') from None
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--verification-dir',type=Path,required=True);p.add_argument('--id',required=True);p.add_argument('--sequence',type=int,required=True);p.add_argument('--out',type=Path,required=True);p.add_argument('--repo',default='EpicCargo/skyward-sword-together-updates');p.add_argument('--gh',type=Path,default=ROOT/GH);p.add_argument('--previous',type=Path);p.add_argument('--publish',action='store_true');a=p.parse_args()
 e=a.verification_dir;done,package,bins=(read_record(e,name) for name in ('finalized.json','package.json','tested-binaries.json'))
 try:
  if not done['complete'] or not package['privacy_checked']:raise UpdateError('A complete, privacy-checked native verification is required.')
  windows=Path(package['path']);linux=ROOT/'engine/build/skyrecomp';expected=(package['sha256'],bins['engine/build/skyrecomp']);protocol=int(done['protocol'])
 except (KeyError,TypeError,ValueError):raise UpdateError(f'The verification folder {e} is incomplete; write it again with scripts/make-verification.py.') from None
 if windows.is_symlink() or not windows.is_file() or linux.is_symlink() or not linux.is_file():
  raise UpdateError(f'The verified inputs are missing: {windows} and {linux} must both exist. Nothing was built.')
 if digest(windows)!=expected[0] or digest(linux)!=expected[1]:raise UpdateError('Release inputs differ from the verified build; do not publish.')
 verify_online_inputs(windows,bins)
 verify_launcher_exe(bins,publish=a.publish)
 if a.publish:verify_pinned_gh(a.gh)
 previous=a.previous
 if previous is None:
  feed_url=f'https://github.com/{a.repo}/releases/latest/download/sst-updates.json'
  try:
   feed=fetch_json(feed_url);entry=feed['release']['platforms']['windows-x86_64'];old=fetch_json(location(entry['manifest'],feed_url),expected=entry['manifest_sha256'])
   (ROOT/'build').mkdir(exist_ok=True);previous=ROOT/'build'/('previous-update-'+feed['release']['id']+'.json');previous.write_text(json.dumps(old,indent=2)+'\n')
  except urllib.error.HTTPError as exc:
   if exc.code!=404:raise
 try:subprocess.run([sys.executable,str(ROOT/'launcher/build_bundle.py'),'--windows',str(windows),'--linux',str(linux),'--out',str(a.out),'--id',a.id,'--sequence',str(a.sequence),'--protocol',str(protocol),*(['--previous',str(previous)] if previous else [])],check=True)
 except subprocess.CalledProcessError as error:sys.exit(error.returncode)  # build_bundle.py already said why
 if a.publish:github_publish(a.gh,a.repo,a.out,'sst-'+a.id,'Skyward Sword Together '+a.id)
 print(a.out/'sst-updates.json')
if __name__=='__main__':
 try:main()
 except UpdateError as error:sys.exit('release.py: '+str(error))
