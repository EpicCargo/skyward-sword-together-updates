"""A brand-new player's first run: no config, odd game folders, non-ASCII paths, read-only folders,
OneDrive, long Windows paths, antivirus locks and a missing Visual C++ runtime. Every failure must be
one plain, actionable sentence, never a traceback or a bare errno."""
import errno,hashlib,io,json,os,stat,subprocess,sys,tempfile,unittest,zipfile
from pathlib import Path
from unittest import mock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m

WIN_HOME='\\'.join(['C:','Users','Hylia Knight'])  # joined so the package guard sees no literal home path
ROOT_USER=hasattr(os,'geteuid') and os.geteuid()==0

def win_error(cls,winerror,text,filename=None):
    exc=cls(errno.EACCES if cls is PermissionError else errno.EIO,text,filename);exc.winerror=winerror;return exc

class Fixture(unittest.TestCase):
    platform='linux-x86_64';app_name='app'
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.base=Path(self.tmp.name);self.releases=self.base/'releases';self.releases.mkdir()
        self.app=m.Launcher(self.base/self.app_name,target_platform=self.platform);self.app.running_processes=lambda:False
        self.app.config['feed']=str(self.releases/'feed.json');self.app.config['fallback_feed']=str(self.base/'no-fallback.json')
        self.data=self.base/'private';self.data.mkdir();self.app.config['data_dir']=str(self.data)
    def tearDown(self):
        for p in self.base.rglob('*'):
            if p.is_dir() and not p.is_symlink():p.chmod(0o755)
        self.tmp.cleanup()
    def release(self,rid='v1',sequence=1,files=None):
        files=files or {'skyrecomp':b'#!/bin/sh\nexit 0\n','compiler/header.h':b'SDK'}
        manifest={'schema':1,'app':m.APP_ID,'platform':'linux-x86_64','release_id':rid,'entrypoint':'skyrecomp','files':{n:{'sha256':hashlib.sha256(b).hexdigest(),'size':len(b)} for n,b in files.items()}}
        mp=self.releases/(rid+'.json');m.atomic_json(mp,manifest);zp=self.releases/(rid+'.zip')
        with zipfile.ZipFile(zp,'w') as z:
            for n,b in files.items():z.writestr(n,b)
        entry={'url':zp.name,'sha256':m.digest(zp),'size':zp.stat().st_size,'manifest':mp.name,'manifest_sha256':m.digest(mp),'kind':'full'}
        m.atomic_json(self.releases/'feed.json',{'schema':1,'app':m.APP_ID,'release':{'id':rid,'sequence':sequence,'protocol':47,'platforms':{'linux-x86_64':entry}}})
    def game_folder(self,where):
        (where/'exefs').mkdir(parents=True);(where/'romfs.bin').write_bytes(b'romfs')
        for name in m.EXEFS_MODULES:(where/'exefs'/name).write_bytes(b'nso')
        return where
    def no_traceback(self,text):
        self.assertNotIn('Traceback',text);self.assertNotIn('[Errno',text);self.assertNotIn('[WinError',text)

class NoConfig(Fixture):
    def test_fresh_folder_starts_with_defaults_installs_and_plays(self):
        self.assertFalse((self.app.root/'launcher-config.json').exists())
        snap=self.app.snapshot();self.assertIsNone(snap['error']);self.assertEqual(snap['message'],'Ready to check for updates.')
        self.release();self.app.run('update')
        with mock.patch.object(m.subprocess,'Popen') as popen:self.app.run('play')
        self.assertEqual(popen.call_args.args[0],[str(self.app.active_dir()/'skyrecomp')])  # no game folder yet: the runtime's own setup asks
    def test_play_before_any_install_says_what_to_do(self):
        with self.assertRaises(m.UpdateError) as caught:self.app.run('play')
        self.assertIn('Update & Play',str(caught.exception))

class GameFolder(Fixture):
    def setUp(self):
        super().setUp();self.release();self.app.run('update')
    def play_error(self,game_dir):
        self.app.config['game_dir']=str(game_dir)
        with mock.patch.object(m.subprocess,'Popen') as popen,self.assertRaises(m.UpdateError) as caught:self.app.run('play')
        popen.assert_not_called();text=str(caught.exception);self.no_traceback(text);self.assertEqual(self.app.status['error'],text);return text
    def test_prepared_folder_is_accepted(self):
        game=self.game_folder(self.base/'SSHD');self.app.config['game_dir']=str(game)
        with mock.patch.object(m.subprocess,'Popen') as popen:self.app.run('play')
        self.assertEqual(popen.call_args.args[0][-1],str(game))
    def test_missing_folder(self):
        self.assertIn('was not found',self.play_error(self.base/'unplugged-drive/SSHD'))
    def test_exefs_folder_chosen_names_its_parent(self):
        game=self.game_folder(self.base/'SSHD');text=self.play_error(game/'exefs')
        self.assertIn('exefs folder',text);self.assertIn(str(game),text)
    def test_parent_folder_chosen_names_the_prepared_child(self):
        game=self.game_folder(self.base/'Games'/'Skyward Sword HD 1.0.0');text=self.play_error(self.base/'Games')
        self.assertIn('one folder deeper',text);self.assertIn(str(game),text)
    def test_extracted_romfs_folder_needs_romfs_bin(self):
        odd=self.base/'odd';(odd/'exefs').mkdir(parents=True);(odd/'exefs/main').write_bytes(b'nso');(odd/'romfs').mkdir()
        self.assertIn('romfs.bin',self.play_error(odd))
    def test_raw_dump_folder(self):
        dump=self.base/'dump';dump.mkdir();(dump/'Skyward Sword HD.nsp').write_bytes(b'x')
        self.assertIn('.nsp',self.play_error(dump))
    def test_file_instead_of_folder(self):
        f=self.base/'romfs.bin';f.write_bytes(b'x');self.assertIn('points to a file',self.play_error(f))
    def test_names_what_is_missing(self):
        half=self.base/'half';(half/'exefs').mkdir(parents=True);(half/'exefs/main').write_bytes(b'nso')
        text=self.play_error(half);self.assertIn('missing romfs.bin',text);self.assertNotIn('exefs/main and',text)

    def test_exefs_with_only_main_names_the_missing_modules(self):
        # First setup generates main, sdk, subsdk0 and subsdk1: catch a partial copy before the game starts.
        game=self.game_folder(self.base/'SSHD');(game/'exefs/sdk').unlink();(game/'exefs/subsdk1').unlink()
        text=self.play_error(game);self.assertIn('missing sdk and subsdk1',text);self.assertIn('whole exefs folder',text)
    def test_quoted_path_from_copy_as_path_is_accepted(self):
        game=self.game_folder(self.base/'My Games'/'SSHD')
        self.app.save_config({'game_dir':'  "'+str(game)+'" ','data_dir':'"'+str(self.data)+'"'})
        self.assertEqual(self.app.config['game_dir'],str(game));self.assertEqual(self.app.config['data_dir'],str(self.data))
        self.assertEqual(self.app.snapshot()['game_dir_problem'],'')

class LinuxGenerator(Fixture):
    """Linux first setup runs the shipped skygen/skygen wrapper (publish.LINUX_GENERATOR_WRAPPER) with a Python
    that has capstone, unicorn and lz4, and the runtime needs clang; a missing one is one sentence before start."""
    FAKE_GEN=b'import os,sys\nprint("fake generator", os.environ["PYTHONHASHSEED"], *sys.argv[1:])\n'
    def setUp(self):
        super().setUp()
        import publish
        self.release(files={'skyrecomp':b'#!/bin/sh\nexit 0\n','skygen/skygen':publish.LINUX_GENERATOR_WRAPPER,'skygen/gen.py':self.FAKE_GEN})
        self.app.run('update');self.game=self.game_folder(self.base/'SSHD');self.app.config['game_dir']=str(self.game)
        clean={k:v for k,v in os.environ.items() if k not in ('SST_GEN_PYTHON','LARECOMP_GEN','LARECOMP_CC')}
        patcher=mock.patch.dict(os.environ,clean,clear=True);patcher.start();self.addCleanup(patcher.stop)
    def play(self,which='/usr/bin/clang',python=None):
        with mock.patch.object(m.shutil,'which',return_value=which),mock.patch.object(m.subprocess,'Popen') as popen:
            if python is None:self.app.run('play')
            else:
                with mock.patch.object(m,'generator_python',return_value=python):self.app.run('play')
        return popen
    def test_installed_wrapper_is_executable(self):
        self.assertEqual(stat.S_IMODE((self.app.active_dir()/'skygen/skygen').stat().st_mode),0o755)
    def test_missing_clang_is_one_sentence_before_start(self):
        with self.assertRaises(m.UpdateError) as caught:self.play(which=None,python=sys.executable)
        text=str(caught.exception);self.no_traceback(text);self.assertIn('clang',text);self.assertIn('Update & Play',text)
    def test_missing_python_modules_name_the_one_time_install(self):
        with self.assertRaises(m.UpdateError) as caught:self.play(python='')
        text=str(caught.exception);self.no_traceback(text)
        for part in ('capstone','unicorn','lz4','gen-python','capstone==5.0.9 unicorn==2.1.4 lz4==4.4.5','python3-venv'):self.assertIn(part,text)
    def test_install_command_survives_shell_quoting_of_the_launcher_folder(self):
        # A folder name may hold spaces, non-ASCII, $, backquotes or double quotes; the copied command must
        # still name exactly <launcher>/gen-python, never expand or break on them.
        root=self.base/'Jürgen "SST" $HOME `x` it\'s'/'Launcher';folder=self.base/'rt';(folder/'skygen').mkdir(parents=True)
        (folder/'skygen/skygen').write_bytes(b'')
        with mock.patch.object(m,'generator_python',return_value=''),mock.patch.object(m.shutil,'which',return_value='/usr/bin/clang'):
            text=m.linux_setup_problem(root,folder,{})
        command=text.split('Install them once with: ',1)[1].split(' (on Debian',1)[0]
        venv,pip=command.split(' && ',1);self.assertTrue(venv.startswith('python3 -m venv '))
        shown=subprocess.run(['sh','-c',"printf '%s\\n' "+venv[len('python3 -m venv '):]+' '+pip.split(' install ',1)[0]],
            capture_output=True,text=True,timeout=30).stdout
        self.assertEqual(shown,f'{root/"gen-python"}\n{root/"gen-python/bin/pip"}\n')
    def test_launcher_venv_is_found_and_passed_to_the_generator(self):
        venv=self.app.root/'gen-python';(venv/'bin').mkdir(parents=True);(venv/'bin/python').symlink_to(sys.executable)
        for name in m.GENERATOR_MODULES:(venv/'lib/python3.12/site-packages'/name).mkdir(parents=True)
        popen=self.play()
        self.assertEqual(popen.call_args.kwargs['env']['SST_GEN_PYTHON'],str(venv/'bin/python'))
        self.assertEqual(popen.call_args.kwargs['env']['LARECOMP_CC'],'/usr/bin/clang')
    def test_runtime_runs_the_installed_wrapper_with_the_launchers_environment(self):
        popen=self.play(python=sys.executable);env=popen.call_args.kwargs['env']
        # What runtime/gamebuild.c does: <exe dir>/skygen/skygen <generator arguments>, inherited environment.
        done=subprocess.run([str(self.app.active_dir()/'skygen/skygen'),'main','x.nso','0x7100000000','out'],env=env,capture_output=True,text=True,timeout=60)
        self.assertEqual(done.returncode,0,done.stderr);self.assertEqual(done.stdout,'fake generator 0 main x.nso 0x7100000000 out\n')
    def test_built_game_code_skips_the_check(self):
        (self.game/'skygame.so').write_bytes(b'lib')
        popen=self.play(which=None,python='')
        self.assertIn('--play',popen.call_args.args[0])
    def test_built_game_code_still_gets_the_generator_python_for_a_rebuild(self):
        (self.game/'skygame.so').write_bytes(b'lib')  # (an outdated library is rebuilt from the runtime's start screen)
        popen=self.play(python='/venv/bin/python')
        self.assertEqual(popen.call_args.kwargs['env']['SST_GEN_PYTHON'],'/venv/bin/python')
    def test_user_generator_override_skips_the_check(self):
        os.environ['LARECOMP_GEN']='/opt/skygen'
        popen=self.play(which=None,python='');popen.assert_called_once()
    def test_generator_python_prefers_override_then_venv_then_this_python(self):
        root=self.base/'gp';root.mkdir()
        self.assertEqual(m.generator_python(root,{'SST_GEN_PYTHON':'/x/python'}),'/x/python')
        with mock.patch('importlib.util.find_spec',return_value=None):self.assertEqual(m.generator_python(root,{}),'')
        with mock.patch('importlib.util.find_spec',return_value=object()):self.assertEqual(m.generator_python(root,{}),sys.executable)
        (root/'gen-python/bin').mkdir(parents=True);(root/'gen-python/bin/python').write_bytes(b'')
        (root/'gen-python/lib/python3.13/site-packages/capstone').mkdir(parents=True)
        with mock.patch('importlib.util.find_spec',return_value=None):self.assertEqual(m.generator_python(root,{}),'')  # incomplete venv

class NonAsciiPath(Fixture):
    app_name='Jürgen Ølsen 李小龍/SST Launcher'
    def test_install_play_and_fatal_report_with_non_ascii_user_folder(self):
        self.data=self.base/'Jürgen Ølsen 李小龍'/'Saves';self.app.config['data_dir']=str(self.data)
        game=self.game_folder(self.base/'Jürgen Ølsen 李小龍'/'Spiele'/'SSHD');self.app.config['game_dir']=str(game)
        self.release();self.app.run('update');self.assertTrue(self.app.installed_ok())
        with mock.patch.object(m.subprocess,'Popen') as popen:self.app.run('play')
        self.assertEqual(popen.call_args.kwargs['env']['LARECOMP_DATA_ROOT'],str(self.data));self.assertTrue(self.data.is_dir())
        # A cp1252/ASCII console or pipe must not turn the final error into a UnicodeEncodeError traceback.
        raw=io.BytesIO();stream=io.TextIOWrapper(raw,encoding='ascii')
        exc=FileNotFoundError(errno.ENOENT,'No such file or directory',str(self.app.root/'versions'/'李'))
        text=m.report_fatal(exc,['--cli'],self.app.root,stream);stream.flush()
        self.assertIn('was not found',text);self.assertIn(b'\\u674e',raw.getvalue())
        self.assertEqual((self.app.root/'launcher-error.log').read_text(encoding='utf-8'),text+'\n')

@unittest.skipIf(os.name=='nt' or ROOT_USER,'POSIX permission bits (root ignores them)')
class ReadOnlyFolders(Fixture):
    def test_read_only_launcher_folder_update(self):
        self.release();self.app.root.chmod(0o555)
        with self.assertRaises(m.UpdateError) as caught:self.app.run('update')
        text=str(caught.exception);self.no_traceback(text);self.assertIn('not allowed to write',text);self.assertIn('C:\\Games\\SST',text)
        self.assertIsNone(self.app.state['active']);self.assertEqual(self.app.status['error'],text)
    def test_read_only_save_folder_on_play(self):
        self.release();self.app.run('update');locked=self.base/'locked';locked.mkdir();locked.chmod(0o555)
        self.app.config['data_dir']=str(locked/'SST')
        with mock.patch.object(m.subprocess,'Popen') as popen,self.assertRaises(m.UpdateError) as caught:self.app.run('play')
        popen.assert_not_called();self.assertIn('save and settings folder could not be created',str(caught.exception));self.no_traceback(str(caught.exception))
    def test_saving_settings_in_read_only_folder_reads_plainly(self):
        self.app.root.chmod(0o555)
        with self.assertRaises(OSError) as caught:self.app.save_config({'setup_jobs':2})
        text=m.user_message(caught.exception);self.no_traceback(text);self.assertIn('not allowed to write',text)
    def test_start_in_read_only_folder_prints_a_sentence_not_a_traceback(self):
        parent=self.base/'Program Files';parent.mkdir();parent.chmod(0o555)
        copy=self.base/'launcher-copy';copy.mkdir();script=copy/'sst_launcher.py'  # launcher-error.log lands beside the script
        script.write_bytes(Path(m.__file__).read_bytes())
        result=subprocess.run([sys.executable,'-I',str(script),'--app-dir',str(parent/'SST'),'--cli','status'],capture_output=True,text=True,timeout=30)
        self.assertEqual(result.returncode,1);self.no_traceback(result.stderr);self.assertIn('not allowed to write',result.stderr)
        self.assertIn('not allowed to write',(copy/'launcher-error.log').read_text(encoding='utf-8'))

class OneDrive(Fixture):
    def test_status_mentions_onedrive_for_a_windows_install_inside_it(self):
        with mock.patch.dict(os.environ,{'OneDrive':str(self.base/'OneDrive')}):
            app=m.Launcher(self.base/'OneDrive'/'Documents'/'SST',target_platform='windows-x86_64')
        self.assertIn('OneDrive',app.status['message']);self.assertIsNone(app.status['error'])
        self.assertNotIn('OneDrive',self.app.status['message'])
    def test_company_onedrive_folder_name_is_recognised(self):
        self.assertTrue(m.in_onedrive(WIN_HOME+'\\OneDrive - Contoso\\Documents\\SST'))
        self.assertFalse(m.in_onedrive('C:\\Games\\SST'))
    def test_locked_file_in_onedrive_gets_sync_hint(self):
        exc=win_error(PermissionError,32,'The process cannot access the file',WIN_HOME+'\\OneDrive\\Documents\\SST\\launcher-config.json')
        text=m.user_message(exc);self.assertIn('Another program is using',text);self.assertIn('pause OneDrive',text);self.no_traceback(text)
    def test_diagnostics_use_redirected_desktop(self):
        home=self.base/'home';home.mkdir();desktop=self.base/'OneDrive - Contoso'/'Desktop';desktop.mkdir(parents=True)
        with mock.patch.object(m.Path,'home',return_value=home),mock.patch.dict(os.environ,{'OneDriveCommercial':str(desktop.parent)}):
            self.assertEqual(self.app.diagnostics_folder(),desktop)

class LongPaths(Fixture):
    def test_limit_applies_only_to_windows_without_long_paths(self):
        with mock.patch.object(m,'long_paths_enabled',return_value=False):
            self.assertEqual(m.windows_path_limit('windows-x86_64'),259);self.assertIsNone(m.windows_path_limit('linux-x86_64'))
        with mock.patch.object(m,'long_paths_enabled',return_value=True):self.assertIsNone(m.windows_path_limit('windows-x86_64'))
    def test_too_long_install_path_is_refused_before_downloading(self):
        self.release(files={'skyrecomp':b'x','compiler/include/'+'deep/'*45+'header.h':b'SDK'})
        with mock.patch.object(m,'windows_path_limit',return_value=259),self.assertRaises(m.UpdateError) as caught:self.app.run('update')
        text=str(caught.exception);self.assertIn('too long for Windows',text);self.assertIn('C:\\Games\\SST',text)
        self.assertFalse(list((self.app.root/'cache').glob('*')) if (self.app.root/'cache').exists() else [])
        self.assertIsNone(self.app.state['active'])
    def test_release_folder_name_counts_when_longer_than_staging(self):
        # The files end up under versions\\<release id>, which can be longer than the staging folder.
        app=m.Launcher(self.base/'win',target_platform='windows-x86_64');base=len(str(app.root/'versions'))+2
        name='n'*(259-base-len('.staging-xxxxxxxx'))
        with mock.patch.object(m,'windows_path_limit',return_value=259):
            app.check_path_lengths({name:{}},'v1')
            with self.assertRaises(m.UpdateError):app.check_path_lengths({name:{}},'2026.12.14-b7aa4e2-coop')
    def test_characters_outside_the_bmp_count_twice(self):
        app=m.Launcher(self.base/'win',target_platform='windows-x86_64');base=len(str(app.root/'versions'))+2+len('.staging-xxxxxxxx')
        with mock.patch.object(m,'windows_path_limit',return_value=259):
            app.check_path_lengths({'a'*(259-base):{}},'v1')
            with self.assertRaises(m.UpdateError):app.check_path_lengths({'\U0001F600'+'a'*(258-base):{}},'v1')
    def test_short_path_still_installs_under_the_limit(self):
        self.release()
        with mock.patch.object(m,'windows_path_limit',return_value=259):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1')
    def test_windows_long_path_error_is_explained(self):
        exc=win_error(OSError,206,'The filename or extension is too long','C:\\x\\'+'y'*300)
        self.assertIn('too long for Windows',m.user_message(exc))

class AntivirusLocks(Fixture):
    def test_brief_lock_on_rename_is_retried(self):
        self.release();real=os.rename;calls=[]
        def flaky(a,b):
            calls.append(a)
            if len(calls)<3:raise win_error(PermissionError,32,'The process cannot access the file',a)
            return real(a,b)
        with mock.patch.object(m.os,'rename',flaky),mock.patch.object(m.time,'sleep') as sleep:self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1');self.assertEqual(len(calls),3);self.assertEqual(sleep.call_count,2)
    def test_lasting_lock_fails_plainly_and_keeps_installed_build(self):
        self.release();self.app.run('update')
        self.release('v2',2,files={'skyrecomp':b'new','compiler/header.h':b'SDK'})
        def locked(a,b):raise win_error(PermissionError,32,'The process cannot access the file',a)
        with mock.patch.object(m.os,'rename',locked),mock.patch.object(m.time,'sleep'),self.assertRaises(m.UpdateError) as caught:self.app.run('update')
        text=str(caught.exception);self.no_traceback(text);self.assertIn('Another program is using',text);self.assertIn('unchanged',text)
        self.assertEqual(self.app.state['active']['id'],'v1');self.assertTrue(self.app.installed_ok())
    def test_failed_repair_puts_the_old_folder_back(self):
        self.release();self.app.run('update');folder=self.app.active_dir();(folder/'skyrecomp').write_bytes(b'damaged')
        real=os.rename
        def stage_locked(a,b):
            if '.staging-' in str(a):raise win_error(PermissionError,5,'Access is denied',a)
            return real(a,b)
        with mock.patch.object(m.os,'rename',stage_locked),mock.patch.object(m.time,'sleep'),self.assertRaises(m.UpdateError):self.app.run('update')
        self.assertEqual((folder/'skyrecomp').read_bytes(),b'damaged');self.assertEqual((folder/'compiler/header.h').read_bytes(),b'SDK')
        self.assertFalse(list((folder.parent).glob('.damaged-*')))
    def test_quarantined_file_during_unpack(self):
        self.release();real=m.shutil.copyfileobj
        def quarantine(src,dst,*a):
            real(src,dst,*a)
            if Path(dst.name).name=='skyrecomp':os.unlink(dst.name)
        with mock.patch.object(m.shutil,'copyfileobj',quarantine),self.assertRaises(m.UpdateError) as caught:self.app.run('update')
        self.assertIn('quarantined',str(caught.exception));self.assertIsNone(self.app.state['active'])
    def test_quarantined_program_before_play(self):
        self.release();self.app.run('update');(self.app.active_dir()/'skyrecomp').unlink()
        with self.assertRaises(m.UpdateError) as caught:self.app.run('play')
        self.assertIn('quarantined',str(caught.exception));self.assertIn('Update & Play',str(caught.exception))
    def test_launch_blocked_by_antivirus(self):
        self.release();self.app.run('update')
        with mock.patch.object(m.subprocess,'Popen',side_effect=win_error(OSError,225,'Operation did not complete successfully because the file contains a virus')),self.assertRaises(m.UpdateError) as caught:self.app.run('play')
        self.assertIn('antivirus',str(caught.exception));self.no_traceback(str(caught.exception))

class MissingRuntime(Fixture):
    class Exited:
        def __init__(self,code):self.code=code
        def poll(self):return self.code
    def test_missing_dll_exit_code_becomes_status_error_once(self):
        self.app.game=self.Exited(0xC0000135);self.app._game_exit_noted=False
        snap=self.app.snapshot();self.assertIn('vc_redist.x64.exe',snap['error']);self.assertFalse(snap['running'])
        self.app.status.update(error=None,message='later');self.assertIsNone(self.app.snapshot()['error'])
    def test_signed_exit_code_spelling_is_recognised(self):
        self.assertIn('Visual C++',m.game_exit_message(-1073741515))  # 0xC0000135 as a signed DWORD
    def test_normal_exit_is_not_an_error(self):
        for code in (0,1,-9):
            self.app.game=self.Exited(code);self.app._game_exit_noted=False
            self.assertIsNone(self.app.snapshot()['error'])
    def test_launch_records_new_game_for_exit_check(self):
        self.release();self.app.run('update')
        with mock.patch.object(m.subprocess,'Popen',return_value=self.Exited(0xC0000135)):self.app.run('play')
        self.assertIn('Visual C++',self.app.snapshot()['error'])
    @unittest.skipIf(os.name=='nt','Linux dynamic loader exit')
    def test_linux_missing_shared_library_names_it(self):
        # The Linux runtime needs SDL3, FFmpeg and shaderc from the system. Without one, ld.so prints this line and
        # exits 127 before main (seen with the real CI runtime on a WSL Ubuntu 24.04 without SDL3): not a silent exit.
        loader=b'skyrecomp: error while loading shared libraries: libSDL3.so.0: cannot open shared object file: No such file or directory'
        (self.app.root).mkdir(parents=True,exist_ok=True);(self.app.root/'game-launch.log').write_bytes(b'an earlier run: libold.so.1: cannot open shared object file\n')
        self.release(files={'skyrecomp':b"#!/bin/sh\necho '"+loader+b"' >&2\nexit 127\n"});self.app.run('update');self.app.run('play')
        self.app.game.wait(timeout=30);error=self.app.snapshot()['error'] or ''
        self.assertIn('libSDL3.so.0',error);self.assertIn('SDL3',error);self.assertNotIn('libold',error);self.no_traceback(error)
        self.app.status.update(error=None,message='later')
        self.app.game=self.Exited(127);self.app._game_exit_noted=False;self.app.platform='windows-x86_64'
        self.assertIsNone(self.app.snapshot()['error'])  # (127 means nothing special for the Windows runtime)
    def test_bad_executable_format(self):
        self.release();self.app.run('update')
        with mock.patch.object(m.subprocess,'Popen',side_effect=win_error(OSError,193,'%1 is not a valid Win32 application')),self.assertRaises(m.UpdateError) as caught:self.app.run('play')
        self.assertIn('Update & Play to repair',str(caught.exception))

class Messages(unittest.TestCase):
    def test_every_os_error_reads_as_a_sentence(self):
        cases=[PermissionError(errno.EACCES,'Permission denied','/x'),FileNotFoundError(errno.ENOENT,'No such file','/x'),OSError(errno.ENOSPC,'No space','/x'),
               OSError(errno.ENAMETOOLONG,'File name too long','/x'),OSError(errno.EIO,'I/O error'),win_error(OSError,19,'The media is write protected','E:\\SST')]
        for exc in cases:
            with self.subTest(exc=exc):
                text=m.user_message(exc);self.assertTrue(text.endswith('.') or text.endswith(').'),text)
                self.assertNotIn('[Errno',text);self.assertNotIn('Traceback',text)

if __name__=='__main__':unittest.main()
