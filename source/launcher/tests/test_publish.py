"""Pure temporary-file release/provenance tests; no binaries execute or publish."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

LAUNCHER=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(LAUNCHER))
import publish
import sst_launcher
spec=importlib.util.spec_from_file_location('sst_release_provenance_tests',LAUNCHER/'release.py')
release=importlib.util.module_from_spec(spec);spec.loader.exec_module(release)
SOURCE=LAUNCHER.parent
REAL_GENERATOR=dict(publish.LINUX_GENERATOR)


def seed_generator(root,files=None):
 """Write generator blobs into root/engine's git objects (fake ones unless given) and return the pins for them."""
 engine=root/'engine';engine.mkdir(parents=True,exist_ok=True)
 subprocess.run(['git','init','-q',str(engine)],check=True)
 files=files or {name:('# fake generator file '+name+'\n').encode() for name in publish.LINUX_GENERATOR}
 pins={}
 for name,data in files.items():
  if name=='skygen/skygen':continue
  blob=subprocess.run(['git','-C',str(engine),'hash-object','-w','--stdin'],input=data,check=True,capture_output=True,text=False).stdout.decode().strip()
  pins[name]=(blob,hashlib.sha256(data).hexdigest())
 return pins


def write_linux_bundle(binary):
 """The CI linux-runtime artifact layout beside binary: lib/ (fake ELF bytes), licenses/, BUILD-RECEIPT.json."""
 folder=Path(binary).parent;(folder/'lib').mkdir(parents=True,exist_ok=True)
 libraries={}
 for name in publish.LINUX_LIBRARIES:
  (folder/'lib'/name).write_bytes(b'\x7fELF fake '+name.encode());libraries[name]=sst_launcher.digest(folder/'lib'/name)
 for name in ('linux-third-party.txt','linux-libraries/FFmpeg/COPYING.LGPLv2.1','linux-libraries/SDL3/LICENSE.txt',
              'linux-libraries/shaderc/LICENSE','SkyRecomp-LICENSE.txt'):
  path=folder/'licenses'/name;path.parent.mkdir(parents=True,exist_ok=True);path.write_text('notice '+name+'\n')
 (folder/'BUILD-RECEIPT.json').write_text(json.dumps({'runtime_search_path':'$ORIGIN/lib','binary_sha256':sst_launcher.digest(binary),'bundled_libraries':libraries}))


class PublishTests(unittest.TestCase):
 def setUp(self):
  self.temporary=tempfile.TemporaryDirectory(prefix='sst-publish-test-');self.addCleanup(self.temporary.cleanup)
  self.root=Path(self.temporary.name);self.out=self.root/'out'
  for name in ['engine/build/skyrecomp','engine/runtime/cpu.h','engine/runtime/simd.h','engine/runtime/simd_fp.h',
               'engine/runtime/gamelib.h','engine/tools/gamelib_entry.c','engine/runtime/hle/hle_symbols.txt',
               'docs/windows-package-readme.txt',*release.ONLINE_VERIFIED]:
   path=self.root/name;path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(('fixture '+name).encode())
  self.binaries={name:sst_launcher.digest(self.root/name) for name in ['engine/build/skyrecomp',*release.ONLINE_VERIFIED]}
  write_linux_bundle(self.root/'engine/build/skyrecomp')
  self.windows=self.root/'windows.zip'
  self.write_windows()
  patcher=mock.patch.dict(publish.LINUX_GENERATOR,seed_generator(self.root),clear=True);patcher.start();self.addCleanup(patcher.stop)

 def write_windows(self,online=True,missing=None,alter=None):
  mapping={'skyrecomp.exe':b'test PE fixture'}
  if online:
   mapping['sst-session-host.exe']=b'asset-free Windows helper fixture'
   mapping.update({name:(self.root/source).read_bytes() for name,source in release.ONLINE_COMPANIONS.items()})
  if missing:mapping.pop(missing,None)
  if alter:mapping[alter]=b'different packaged source'
  with zipfile.ZipFile(self.windows,'w') as archive:
   for name,data in mapping.items():archive.writestr('Skyward Sword Together/'+name,data)

 def test_linux_online_files_are_required_and_manifested(self):
  entry,manifest=publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'test',self.root)
  self.assertEqual(entry['kind'],'full')
  required={'sst-session-host',*release.ONLINE_COMPANIONS}
  self.assertTrue(required<=manifest['files'].keys())
  with zipfile.ZipFile(self.out/entry['url']) as archive:
   self.assertTrue(required<=set(archive.namelist()))
   self.assertEqual(archive.read('sst-session-host'),(self.root/'client/build/sst-session-host').read_bytes())

 def test_linux_missing_or_symlinked_online_input_never_creates_archive(self):
  for index,name in enumerate(release.ONLINE_VERIFIED[:-1]):
   path=self.root/name;data=path.read_bytes();path.unlink()
   with self.assertRaises(sst_launcher.UpdateError):
    publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'missing'+str(index),self.root)
   target=self.root/('private-input-'+str(index));target.write_bytes(data);path.symlink_to(target)
   with self.assertRaises(sst_launcher.UpdateError):
    publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'linked'+str(index),self.root)
   path.unlink();path.write_bytes(data)
  self.assertFalse(self.out.exists())

 def test_linux_zip_is_self_contained(self):
  entry,manifest=publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'libs',self.root)
  libraries={'lib/'+name for name in publish.LINUX_LIBRARIES}
  self.assertTrue(libraries<=manifest['files'].keys())
  self.assertEqual({n for n in manifest['files'] if n.startswith('lib/')},libraries)
  self.assertTrue({'licenses/linux-third-party.txt','licenses/linux-libraries/FFmpeg/COPYING.LGPLv2.1','licenses/SkyRecomp-LICENSE.txt'}<=manifest['files'].keys())
  self.assertNotIn('BUILD-RECEIPT.json',manifest['files'])
  with zipfile.ZipFile(self.out/entry['url']) as archive:
   modes={i.filename:(i.external_attr>>16)&0o777 for i in archive.infolist()}
   self.assertEqual(archive.read('lib/libSDL3.so.0'),b'\x7fELF fake libSDL3.so.0')
  self.assertTrue(all(modes[n]==0o644 for n in libraries));self.assertEqual(modes['skyrecomp'],0o755)
  for name in libraries:self.assertEqual(sst_launcher.runtime_file_mode(name,'skyrecomp'),0o644)

 def test_linux_bundle_must_match_its_receipt(self):
  build=self.root/'engine/build';receipt=build/'BUILD-RECEIPT.json';original=receipt.read_bytes()
  def refused(index,pattern):
   with self.assertRaisesRegex(sst_launcher.UpdateError,pattern):
    publish.linux_release(build/'skyrecomp',self.out,'bad'+str(index),self.root)
   self.assertFalse((self.out/f'SST-runtime-linux-x86_64-bad{index}.zip').exists())
  receipt.unlink();refused(0,'BUILD-RECEIPT');receipt.write_bytes(original)
  data=json.loads(original);data['runtime_search_path']='';receipt.write_text(json.dumps(data));refused(1,'receipt describes');receipt.write_bytes(original)
  library=build/'lib/libavcodec.so.63';kept=library.read_bytes();library.write_bytes(b'\x7fELF other build');refused(2,'libavcodec');library.write_bytes(kept)
  library.unlink();refused(3,'libavcodec');library.write_bytes(kept)
  library.rename(build/'kept');library.symlink_to(build/'kept');refused(4,'libavcodec');library.unlink();(build/'kept').rename(library)
  (build/'lib/libpostproc.so.59').write_bytes(b'\x7fELF gpl');refused(5,'Unexpected');(build/'lib/libpostproc.so.59').unlink()
  notice=build/'licenses/linux-libraries/FFmpeg/COPYING.LGPLv2.1';notice.unlink();refused(6,'COPYING.LGPLv2.1');notice.write_text('notice\n')
  publish.linux_release(build/'skyrecomp',self.out,'good',self.root)

 def test_linux_libraries_are_the_linked_sonames(self):
  sys.path.insert(0,str(SOURCE/'scripts'))
  try:import linux_link_interfaces
  finally:sys.path.remove(str(SOURCE/'scripts'))
  self.assertEqual(publish.LINUX_LIBRARIES,linux_link_interfaces.SONAMES)
  self.assertEqual(publish.LINUX_RUNPATH,linux_link_interfaces.RUNTIME_RUNPATH)

 def test_linux_ships_network_checker_when_built(self):
  _,manifest=publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'nochecker',self.root)
  self.assertNotIn('sst-network-check',manifest['files'])
  built=self.root/'client/build/network_check';built.write_bytes(b'checker fixture')
  entry,manifest=publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'checker',self.root)
  self.assertIn('sst-network-check',manifest['files'])
  with zipfile.ZipFile(self.out/entry['url']) as archive:self.assertEqual(archive.read('sst-network-check'),b'checker fixture')
  self.assertEqual(sst_launcher.runtime_file_mode('sst-network-check','skyrecomp'),0o755)

 def test_linux_ships_the_base_tree_generator_and_its_wrapper(self):
  entry,manifest=publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'gen',self.root)
  self.assertTrue({*publish.LINUX_GENERATOR,'skygen/skygen'}<=manifest['files'].keys())
  with zipfile.ZipFile(self.out/entry['url']) as archive:
   modes={i.filename:(i.external_attr>>16)&0o777 for i in archive.infolist()}
   self.assertEqual(modes['skygen/skygen'],0o755);self.assertEqual(modes['skygen/gen.py'],0o644)
   self.assertEqual(archive.read('skygen/skygen'),publish.LINUX_GENERATOR_WRAPPER)
   self.assertEqual(archive.read('skygen/nso.py'),b'# fake generator file skygen/nso.py\n')
  self.assertEqual(sst_launcher.runtime_file_mode('skygen/skygen','skyrecomp'),0o755)
  self.assertEqual(sst_launcher.runtime_file_mode('skygen/gen.py','skyrecomp'),0o644)

 def test_linux_wrapper_runs_gen_py_with_the_chosen_python(self):
  folder=self.root/'skygen';folder.mkdir()
  (folder/'skygen').write_bytes(publish.LINUX_GENERATOR_WRAPPER);(folder/'skygen').chmod(0o755)
  (folder/'gen.py').write_text('import os,sys\nprint(os.environ["PYTHONHASHSEED"],*sys.argv[1:])\nsys.exit(3)\n')
  env={k:v for k,v in os.environ.items() if k!='PYTHONHASHSEED'};env['SST_GEN_PYTHON']=sys.executable
  done=subprocess.run([str(folder/'skygen'),'main','a b',' 0x7100000000','out'],env=env,capture_output=True,text=True,timeout=60)
  self.assertEqual(done.returncode,3);self.assertEqual(done.stdout,'0 main a b  0x7100000000 out\n')
  self.assertFalse((folder/'__pycache__').exists())

 def test_linux_release_needs_the_pinned_generator_sources(self):
  subprocess.run(['rm','-rf',str(self.root/'engine/.git')],check=True)
  with self.assertRaisesRegex(sst_launcher.UpdateError,'generator'):
   publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'nogen',self.root)
  self.assertFalse((self.out/'SST-runtime-linux-x86_64-nogen.zip').exists())

 def test_pinned_generator_is_the_engine_base_tree(self):
  # The real pins against this checkout's restored engine (CI restores it before these tests).
  with mock.patch.dict(publish.LINUX_GENERATOR,REAL_GENERATOR,clear=True):
   try:files=publish.linux_generator(SOURCE)
   except sst_launcher.UpdateError:self.skipTest('needs the restored engine (scripts/restore-engine.py)')
  self.assertEqual(set(files),{*REAL_GENERATOR,'skygen/skygen'})
  # The patched tree's test-only site patches call the Windows CRT; the base tree has none.
  self.assertNotIn(b'SKY_PATCHES',files['skygen/gen.py']);self.assertNotIn(b'__acrt_iob_func',files['skygen/patches.py'])
  self.assertIn(b"'rando', 'patch_variants.json'",files['skygen/gen.py'])
  # A changed byte is refused, not shipped.
  bad=dict(REAL_GENERATOR);bad['skygen/nso.py']=(bad['skygen/nso.py'][0],'0'*64)
  with mock.patch.dict(publish.LINUX_GENERATOR,bad,clear=True),self.assertRaisesRegex(sst_launcher.UpdateError,'nso.py'):
   publish.linux_generator(SOURCE)

 def test_existing_published_zip_and_manifest_are_untouched(self):
  self.out.mkdir();archive=self.out/'SST-runtime-linux-x86_64-test.zip';archive.write_bytes(b'published archive')
  with self.assertRaises(sst_launcher.UpdateError):
   publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'test',self.root)
  self.assertEqual(archive.read_bytes(),b'published archive')
  archive.unlink();manifest=self.out/'sst-manifest-linux-x86_64-test.json';manifest.write_bytes(b'published manifest')
  with self.assertRaises(sst_launcher.UpdateError):
   publish.linux_release(self.root/'engine/build/skyrecomp',self.out,'test',self.root)
  self.assertEqual(manifest.read_bytes(),b'published manifest');self.assertFalse(archive.exists())

 def test_complete_verified_online_inputs_pass(self):
  self.assertTrue(release.verify_online_inputs(self.windows,self.binaries,self.root))

 def test_windows_existing_manifest_and_dangling_outputs_are_preserved(self):
  self.out.mkdir()
  manifest=self.out/'sst-manifest-windows-x86_64-test.json'
  manifest.write_bytes(b'previous published manifest')
  with self.assertRaises(sst_launcher.UpdateError):
   publish.windows_release(self.windows,self.out,'test')
  self.assertEqual(manifest.read_bytes(),b'previous published manifest')
  archive=self.out/'SST-runtime-windows-x86_64-test.zip'
  self.assertFalse(archive.exists())
  manifest.unlink()
  for target in [archive,manifest]:
   target.symlink_to(self.root/'missing-output')
   with self.assertRaises(sst_launcher.UpdateError):
    publish.windows_release(self.windows,self.out,'test')
   self.assertTrue(target.is_symlink())
   self.assertFalse((self.root/'missing-output').exists())
   target.unlink()

 def test_windows_duplicate_members_never_produce_a_release(self):
  import warnings
  with warnings.catch_warnings():
   warnings.simplefilter('ignore',UserWarning)
   with zipfile.ZipFile(self.windows,'w') as archive:
    archive.writestr('Skyward Sword Together/skyrecomp.exe',b'first')
    archive.writestr('Skyward Sword Together/skyrecomp.exe',b'second')
  with self.assertRaises(sst_launcher.UpdateError):
   publish.windows_release(self.windows,self.out,'test')
  self.assertFalse((self.out/'SST-runtime-windows-x86_64-test.zip').exists())
  self.assertFalse((self.out/'sst-manifest-windows-x86_64-test.json').exists())

 def test_each_changed_unrecorded_or_symlinked_input_blocks_online_release(self):
  for name in release.ONLINE_VERIFIED:
   with self.subTest(name=name):
    missing=dict(self.binaries);missing.pop(name)
    with self.assertRaises(sst_launcher.UpdateError):release.verify_online_inputs(self.windows,missing,self.root)
    path=self.root/name;data=path.read_bytes();path.write_bytes(data+b' changed')
    with self.assertRaises(sst_launcher.UpdateError):release.verify_online_inputs(self.windows,self.binaries,self.root)
    path.unlink();target=self.root/'private-input';target.write_bytes(data);path.symlink_to(target)
    with self.assertRaises(sst_launcher.UpdateError):release.verify_online_inputs(self.windows,self.binaries,self.root)
    path.unlink();path.write_bytes(data)

 def test_incomplete_or_mismatched_windows_companions_fail(self):
  for missing in ['sst-session-host.exe',*release.ONLINE_COMPANIONS]:
   self.write_windows(missing=missing)
   with self.assertRaises(sst_launcher.UpdateError):release.verify_online_inputs(self.windows,self.binaries,self.root)
  self.write_windows(alter='online/sst_online_transport.py')
  with self.assertRaises(sst_launcher.UpdateError):release.verify_online_inputs(self.windows,self.binaries,self.root)

 def test_legacy_package_does_not_require_new_online_evidence(self):
  self.write_windows(online=False)
  self.assertFalse(release.verify_online_inputs(self.windows,{},self.root))

 def test_provenance_failure_precedes_feed_build_or_publish_calls(self):
  evidence=self.root/'verification';evidence.mkdir()
  (evidence/'finalized.json').write_text(json.dumps({'complete':True,'protocol':46}))
  (evidence/'package.json').write_text(json.dumps({'privacy_checked':True,'path':str(self.windows),'sha256':sst_launcher.digest(self.windows)}))
  bad=dict(self.binaries);bad.pop('launcher/sst_launcher.py')
  (evidence/'tested-binaries.json').write_text(json.dumps(bad))
  argv=['release.py','--verification-dir',str(evidence),'--id','test','--sequence','1','--out',str(self.out),'--publish']
  with mock.patch.object(release,'ROOT',self.root),mock.patch.object(sys,'argv',argv), \
       mock.patch.object(release,'fetch_json') as fetch,mock.patch.object(release.subprocess,'run') as run, \
       mock.patch.object(release,'github_publish') as push:
   with self.assertRaises(sst_launcher.UpdateError):release.main()
   fetch.assert_not_called();run.assert_not_called();push.assert_not_called()

 def test_legacy_main_still_prepares_with_only_legacy_evidence(self):
  self.write_windows(online=False);evidence=self.root/'verification';evidence.mkdir()
  (evidence/'finalized.json').write_text(json.dumps({'complete':True,'protocol':46}))
  (evidence/'package.json').write_text(json.dumps({'privacy_checked':True,'path':str(self.windows),'sha256':sst_launcher.digest(self.windows)}))
  (evidence/'tested-binaries.json').write_text(json.dumps({'engine/build/skyrecomp':self.binaries['engine/build/skyrecomp']}))
  previous=self.root/'previous.json';previous.write_text('{}')
  argv=['release.py','--verification-dir',str(evidence),'--id','test','--sequence','1','--out',str(self.out),'--previous',str(previous)]
  with mock.patch.object(release,'ROOT',self.root),mock.patch.object(sys,'argv',argv), \
       mock.patch.object(release,'fetch_json') as fetch,mock.patch.object(release.subprocess,'run') as run, \
       mock.patch.object(release,'github_publish') as push:
   release.main();run.assert_called_once();fetch.assert_not_called();push.assert_not_called()


if __name__=='__main__':unittest.main()
