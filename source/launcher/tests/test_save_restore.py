"""Restore a save backup: synthetic temp folders only, never a real save."""
import hashlib,json,os,sys,tempfile,threading,unittest,urllib.request,urllib.error
from pathlib import Path
from unittest import mock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m

def tree(base):
    """{relative path: (kind, sha256 or link target)} for everything under base, links not followed."""
    out={}
    for current,dirs,files in os.walk(base):
        for n in dirs+files:
            p=Path(current)/n;rel=str(p.relative_to(base))
            if p.is_symlink():out[rel]=('link',os.readlink(p))
            elif p.is_dir():out[rel]=('dir',None)
            else:out[rel]=('file',hashlib.sha256(p.read_bytes()).hexdigest())
    return out

class RestoreTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.base=Path(self.tmp.name)
        home=mock.patch.object(Path,'home',return_value=self.base/'home');home.start();self.addCleanup(home.stop)
        self.data=self.base/'data';self.save=self.data/'save'/'save_0';self.backups=self.data/'sst-backups'/'save_0'
        self.app=m.Launcher(self.base/'app',target_platform='linux-x86_64')
        self.app.config['data_dir']=str(self.data);self.app.running_processes=lambda:False
        self.save.mkdir(parents=True)
        (self.save/'wiiking2.sav').write_bytes(b'current progress')
        (self.save/'slot1.sav').write_bytes(b'current slot1')
        (self.save/'extra.dat').write_bytes(b'only in the live save')
        self.backup('20261101-100000',{'wiiking2.sav':b'baseline save','slot1.sav':b'baseline slot1'})
        self.backup('20261105-120000',{'wiiking2.sav':b'middle save','slot1.sav':b'middle slot1','unsaved-world.bin':b'world capture'})
        self.backup('20261105-120000-01',{'wiiking2.sav':b'newest save','slot1.sav':b'current slot1'})
        # Something outside the save folders that must never change.
        (self.data/'skyrecomp.ini').write_text('setting=1');self.outside=self.base/'outside';self.outside.mkdir()
        (self.outside/'sentinel.sav').write_bytes(b'not yours')
    def tearDown(self):self.tmp.cleanup()
    def backup(self,name,files):
        folder=self.backups/name;folder.mkdir(parents=True)
        for n,b in files.items():(folder/n).write_bytes(b)
        return folder
    def outside_state(self):
        return {k:v for k,v in tree(self.base).items() if not k.startswith(('data/save/save_0','data/sst-backups/save_0/2')) and 'launcher.log' not in k}

    def test_listing_follows_the_games_baseline_record(self):
        # The game records which backup it never prunes; a backup named by a wrong clock may sort first.
        (self.backups/'.baseline').write_text('20261105-120000\n')
        self.assertEqual([b['baseline'] for b in self.app.list_backups()['backups']],[False,True,False])
        for bad in ('../../x\n','20990101-000000\n','','x'*5000):  # damaged or stale: the oldest, as before
            (self.backups/'.baseline').write_text(bad)
            self.assertEqual([b['baseline'] for b in self.app.list_backups()['backups']],[True,False,False],bad[:20])

    def test_listing_time_size_and_baseline(self):
        (self.backups/'notes.txt').write_text('ignored');(self.backups/'.partial-20261106-000000-99').mkdir()
        d=self.app.list_backups()
        self.assertEqual([b['name'] for b in d['backups']],['20261101-100000','20261105-120000','20261105-120000-01'])
        first,middle,last=d['backups']
        self.assertTrue(first['baseline']);self.assertFalse(middle['baseline']);self.assertFalse(last['baseline'])
        self.assertEqual(first['time'],'2026-11-01 10:00:00')
        self.assertEqual(middle['files'],['slot1.sav','wiiking2.sav']);self.assertEqual(middle['size'],len(b'middle save')+len(b'middle slot1'))
        self.assertTrue(middle['world_capture']);self.assertTrue(all(b['usable'] for b in d['backups']))
        self.assertEqual(d['save_folder'],str(self.save))

    def test_listing_with_no_backups(self):
        self.app.config['data_dir']=str(self.base/'empty')
        self.assertEqual(self.app.list_backups()['backups'],[])

    def test_refuses_while_game_running(self):
        before=tree(self.base);self.app.running_processes=lambda:True
        with self.assertRaisesRegex(m.UpdateError,'Close Skyward Sword Together'):self.app.restore_backup('20261105-120000',confirm=True)
        self.assertEqual({k:v for k,v in tree(self.base).items() if 'launcher.log' not in k},{k:v for k,v in before.items()})

    def test_refuses_when_running_check_fails(self):
        def broken():raise m.UpdateError('Could not check whether SST is running.')
        self.app.running_processes=broken;before=tree(self.save)
        with self.assertRaisesRegex(m.UpdateError,'Could not check'):self.app.restore_backup('20261105-120000',confirm=True)
        self.assertEqual(tree(self.save),before)

    def test_refuses_without_confirmation(self):
        before=tree(self.base)
        for confirm in (False,None,'true',1):
            with self.assertRaisesRegex(m.UpdateError,'Confirm'):self.app.restore_backup('20261105-120000',confirm=confirm)
        self.assertEqual(tree(self.base),before)

    def test_restore_makes_safety_backup_and_reports_changes(self):
        outside=self.outside_state()
        r=self.app.restore_backup('20261105-120000',confirm=True)
        self.assertEqual((self.save/'wiiking2.sav').read_bytes(),b'middle save')
        self.assertEqual((self.save/'slot1.sav').read_bytes(),b'middle slot1')
        self.assertEqual((self.save/'extra.dat').read_bytes(),b'only in the live save')  # never deleted
        self.assertFalse((self.save/'unsaved-world.bin').exists())  # never copied
        self.assertEqual({f['name']:f['action'] for f in r['files']},{'slot1.sav':'replace','wiiking2.sav':'replace'})
        w=next(f for f in r['files'] if f['name']=='wiiking2.sav')
        self.assertEqual((w['old_size'],w['old_sha256']),(16,hashlib.sha256(b'current progress').hexdigest()))
        self.assertEqual((w['new_size'],w['new_sha256']),(11,hashlib.sha256(b'middle save').hexdigest()))
        self.assertEqual(r['kept'],['extra.dat']);self.assertEqual(r['skipped'],['unsaved-world.bin'])
        # The safety backup: a new folder after every existing one, holding the replaced save.
        safety=Path(r['safety_backup']);self.assertEqual(safety.parent,self.backups)
        self.assertTrue(m.BACKUP_NAME.fullmatch(safety.name));self.assertGreater(safety.name,'20261105-120000-01')
        self.assertEqual({p.name:p.read_bytes() for p in safety.iterdir()},
                         {'wiiking2.sav':b'current progress','slot1.sav':b'current slot1','extra.dat':b'only in the live save'})
        # Every older backup, the baseline included, is still there and unchanged.
        self.assertEqual((self.backups/'20261101-100000'/'wiiking2.sav').read_bytes(),b'baseline save')
        self.assertEqual(len([p for p in self.backups.iterdir() if m.BACKUP_NAME.fullmatch(p.name)]),4)
        self.assertTrue(self.app.list_backups()['backups'][0]['baseline'])
        self.assertEqual(self.app.list_backups()['backups'][0]['name'],'20261101-100000')
        self.assertEqual(self.outside_state(),outside)
        self.assertFalse([p for p in self.save.iterdir() if p.name.startswith('.')])
        self.assertFalse([p for p in self.backups.iterdir() if p.name.startswith('.')])

    def test_outage_carry_is_never_restored(self):
        # A backup (the game's, or the launcher's safety copy) taken while an outage carry existed
        # holds a stale carry: restoring it would queue old offline switches again. The scene
        # history is restored with its save (recovery only learns bits the restored save has set).
        self.backup('20261106-090000',{'wiiking2.sav':b'with carry','sst-outage-v1.bin':b'stale carry',
                                       'SST-Outage-V1.BIN':b'stale carry, other case','sst-scenes-v1.bin':b'history'})
        p=self.app.restore_preview('20261106-090000')
        self.assertEqual([f['name'] for f in p['files']],['sst-scenes-v1.bin','wiiking2.sav'])
        self.assertEqual(p['skipped'],['SST-Outage-V1.BIN','sst-outage-v1.bin'])
        listed=next(b for b in self.app.list_backups()['backups'] if b['name']=='20261106-090000')
        self.assertEqual(listed['files'],['sst-scenes-v1.bin','wiiking2.sav'])
        (self.save/'sst-outage-v1.bin').write_bytes(b'live carry')
        r=self.app.restore_backup('20261106-090000',confirm=True)
        self.assertEqual((self.save/'wiiking2.sav').read_bytes(),b'with carry')
        self.assertEqual((self.save/'sst-scenes-v1.bin').read_bytes(),b'history')
        self.assertEqual((self.save/'sst-outage-v1.bin').read_bytes(),b'live carry')  # kept, never replaced
        self.assertFalse((self.save/'SST-Outage-V1.BIN').exists())
        self.assertIn('sst-outage-v1.bin',r['kept'])
        # Without a live carry, none appears either.
        (self.save/'sst-outage-v1.bin').unlink()
        self.app.restore_backup('20261106-090000',confirm=True)
        self.assertFalse([n for n in os.listdir(self.save) if n.lower()=='sst-outage-v1.bin'])

    def test_safety_backup_stays_after_newest_when_clock_is_behind(self):
        self.backup('20991231-235959',{'wiiking2.sav':b'future'})
        r=self.app.restore_backup('20261101-100000',confirm=True)
        self.assertEqual(Path(r['safety_backup']).name,'20991231-235959-01')
        self.assertEqual(self.app.list_backups()['backups'][0]['name'],'20261101-100000')

    def test_unchanged_files_are_not_rewritten(self):
        r=self.app.restore_backup('20261105-120000-01',confirm=True)
        actions={f['name']:f['action'] for f in r['files']}
        self.assertEqual(actions,{'slot1.sav':'unchanged','wiiking2.sav':'replace'})
        restored=self.app.restore_backup('20261105-120000-01',confirm=True)
        self.assertFalse(restored['changed']);self.assertIsNone(restored['safety_backup'])

    def test_preview_writes_nothing(self):
        before=tree(self.base);p=self.app.restore_preview('20261105-120000')
        self.assertEqual(tree(self.base),before)
        self.assertEqual({f['name']:f['action'] for f in p['files']},{'slot1.sav':'replace','wiiking2.sav':'replace'})

    def test_failure_mid_copy_replaces_nothing(self):
        before_save=tree(self.save);calls=[]
        real=m.Launcher._write_chunk
        def flaky(f,chunk):
            calls.append(bytes(chunk))
            # The safety backup copies 3 files; the restore's second staged file fails part-way.
            if len(calls)==5:f.write(chunk[:3]);raise OSError(28,'No space left on device')
            real(f,chunk)
        with mock.patch.object(m.Launcher,'_write_chunk',staticmethod(flaky)):
            with self.assertRaisesRegex(m.UpdateError,'not replaced'):self.app.restore_backup('20261105-120000',confirm=True)
        self.assertEqual(len(calls),5)
        self.assertEqual(tree(self.save),before_save)  # the first staged file did not land either
        self.assertFalse([p for p in self.save.iterdir() if p.name.startswith('.')])
        self.assertFalse(self.app.status['busy']);self.assertTrue(self.app.operation.acquire(False));self.app.operation.release()

    def test_failure_in_safety_backup_leaves_save_and_backups(self):
        before=tree(self.base)
        def broken(f,chunk):raise OSError(28,'No space left on device')
        with mock.patch.object(m.Launcher,'_write_chunk',staticmethod(broken)):
            with self.assertRaises(m.UpdateError):self.app.restore_backup('20261105-120000',confirm=True)
        self.assertEqual({k:v for k,v in tree(self.base).items() if 'launcher.log' not in k},before)

    def test_failure_when_verification_mismatches(self):
        before=tree(self.save);real=m._hash_file;seen=[]
        def lying(path):
            size,sha=real(path)
            if Path(path).name.startswith('.sst-restore-'):seen.append(path);return size,'0'*64
            return size,sha
        with mock.patch.object(m,'_hash_file',lying):
            with self.assertRaisesRegex(m.UpdateError,'did not verify'):self.app.restore_backup('20261105-120000',confirm=True)
        self.assertTrue(seen);self.assertEqual(tree(self.save),before)

    def test_refuses_traversal_names(self):
        before=tree(self.base)
        for name in ['../save','..','/etc','20261105-120000/..','20261105-120000/../../save','20261105-120000\\..','',None,'2026110-120000','20261105-120000-1','\u0662'*8+'-'+'\u0662'*6]:
            with self.assertRaises(m.UpdateError,msg=repr(name)):self.app.restore_backup(name,confirm=True)
            with self.assertRaises(m.UpdateError,msg=repr(name)):self.app.restore_preview(name)
        self.assertEqual({k:v for k,v in tree(self.base).items() if 'launcher.log' not in k},before)

    def test_refuses_symlinked_backup_folder(self):
        evil=self.base/'evil';evil.mkdir();(evil/'wiiking2.sav').write_bytes(b'planted')
        (self.backups/'20261106-000000').symlink_to(evil,target_is_directory=True)
        listed={b['name']:b for b in self.app.list_backups()['backups']}
        self.assertFalse(listed['20261106-000000']['usable'])
        before=tree(self.save)
        with self.assertRaisesRegex(m.UpdateError,'link'):self.app.restore_backup('20261106-000000',confirm=True)
        self.assertEqual(tree(self.save),before)

    def test_refuses_symlinked_file_in_backup(self):
        folder=self.backup('20261106-000000',{'wiiking2.sav':b'ok'})
        (folder/'slot1.sav').symlink_to(self.outside/'sentinel.sav')
        self.assertFalse({b['name']:b for b in self.app.list_backups()['backups']}['20261106-000000']['usable'])
        before=tree(self.save)
        with self.assertRaisesRegex(m.UpdateError,'link'):self.app.restore_backup('20261106-000000',confirm=True)
        self.assertEqual(tree(self.save),before);self.assertEqual((self.outside/'sentinel.sav').read_bytes(),b'not yours')

    def test_refuses_symlinked_destination_file(self):
        (self.save/'slot1.sav').unlink();(self.save/'slot1.sav').symlink_to(self.outside/'sentinel.sav')
        with self.assertRaisesRegex(m.UpdateError,'link'):self.app.restore_backup('20261105-120000',confirm=True)
        self.assertEqual((self.outside/'sentinel.sav').read_bytes(),b'not yours')
        self.assertEqual((self.save/'wiiking2.sav').read_bytes(),b'current progress')
        self.assertTrue((self.save/'slot1.sav').is_symlink())

    def test_refuses_symlinked_save_or_backup_root(self):
        real=self.data/'sst-backups';moved=self.base/'moved-backups';real.rename(moved);real.symlink_to(moved,target_is_directory=True)
        with self.assertRaisesRegex(m.UpdateError,'link'):self.app.list_backups()
        with self.assertRaisesRegex(m.UpdateError,'link'):self.app.restore_backup('20261105-120000',confirm=True)
        real.unlink();moved.rename(real)
        save=self.data/'save';other=self.base/'other-save';save.rename(other);save.symlink_to(other,target_is_directory=True)
        with self.assertRaisesRegex(m.UpdateError,'link'):self.app.restore_backup('20261105-120000',confirm=True)
        self.assertEqual((other/'save_0'/'wiiking2.sav').read_bytes(),b'current progress')

    def test_restore_into_missing_save_folder(self):
        for p in self.save.iterdir():p.unlink()
        self.save.rmdir()
        r=self.app.restore_backup('20261101-100000',confirm=True)
        self.assertIsNone(r['safety_backup'])
        self.assertEqual((self.save/'wiiking2.sav').read_bytes(),b'baseline save')
        self.assertEqual({f['action'] for f in r['files']},{'add'})

    def test_busy_launcher_refuses(self):
        self.app.operation.acquire()
        try:
            with self.assertRaisesRegex(m.UpdateError,'Another launcher action'):self.app.restore_backup('20261105-120000',confirm=True)
        finally:self.app.operation.release()

    def test_http_api_requires_confirm(self):
        server=m.Server(('127.0.0.1',0),self.app);t=threading.Thread(target=server.serve_forever,daemon=True);t.start()
        self.addCleanup(server.server_close);self.addCleanup(server.shutdown)
        def call(path,body=None):
            req=urllib.request.Request(f'http://127.0.0.1:{server.server_port}/api/{path}',data=json.dumps(body).encode() if body is not None else None,
                                       headers={'Authorization':'Bearer '+server.token,'Content-Type':'application/json'})
            try:
                with urllib.request.urlopen(req,timeout=5) as r:return r.status,json.load(r)
            except urllib.error.HTTPError as e:return e.code,json.load(e)
        status,d=call('backups');self.assertEqual(status,200);self.assertEqual(len(d['backups']),3)
        status,d=call('restore',{'backup':'20261105-120000'});self.assertEqual(status,400);self.assertIn('Confirm',d['error'])
        self.assertEqual((self.save/'wiiking2.sav').read_bytes(),b'current progress')
        status,d=call('restore-preview',{'backup':'../x'});self.assertEqual(status,400)
        status,d=call('restore',{'backup':'20261105-120000','confirm':True});self.assertEqual(status,200)
        self.assertEqual((self.save/'wiiking2.sav').read_bytes(),b'middle save')

if __name__=='__main__':unittest.main()
