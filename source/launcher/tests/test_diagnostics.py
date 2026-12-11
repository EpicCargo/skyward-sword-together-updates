"""Save diagnostics: redaction, exclusions, the package guard and missing logs, on synthetic installs."""
import json,os,sys,tempfile,unittest,urllib.request,threading,zipfile
from pathlib import Path
from unittest import mock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m

# Personal strings are assembled at runtime so this source file itself passes the package guard.
USER='zelda'+'fan'
POSIX_HOME='/'.join(['','home',USER,'games'])
WIN_HOME='\\'.join(['C:','Users','Hylia Knight','AppData','Local'])
EMAIL='hylia.knight'+'@'+'skyloft-mail.net'
ROOM='K7QM2P'          # seen only in context ("Room ...", /r/.../)
LIVE_ROOM='W9XRT4'     # the launcher's current online room
TOKEN='tok'+'X9f2kLmQ0aZ7'
HOST_TOKEN='ht'+'Q8wE1rT5yU3i'
BEARER='br'+'N4mB6vC8xZ2a'
LEASE='sst-'+'0123456789abcdef'*2+'.lease'

class DiagnosticsTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.addCleanup(self.tmp.cleanup);base=Path(self.tmp.name)
        self.home=base/'home-folder';self.home.mkdir()
        patch=mock.patch.dict(os.environ,{'HOME':str(self.home),'USERPROFILE':str(self.home)});patch.start();self.addCleanup(patch.stop)
        self.out=base/'out';self.out.mkdir()
        self.app=m.Launcher(base/'app',target_platform='linux-x86_64');self.app.running_processes=lambda:False
        self.data=self.home/'sst-data';self.data.mkdir();self.app.config['data_dir']=str(self.data)

    def install(self):
        """A synthetic installed runtime plus a data folder full of things that must never ship."""
        runtime=self.app.root/'versions/v1';(runtime/'online').mkdir(parents=True)
        (runtime/'skyrecomp').write_bytes(b'#!/bin/sh\n');(runtime/'online/sst_online.py').write_text('SST_PROTO = 47\n')
        manifest={'schema':1,'app':m.APP_ID,'release_id':'v1','platform':'linux-x86_64','entrypoint':'skyrecomp',
                  'files':{'skyrecomp':{'sha256':m.digest(runtime/'skyrecomp'),'size':10}}}
        m.atomic_json(runtime/'installed-manifest.json',manifest)
        state={'active':{'id':'v1','sequence':1,'protocol':47,'entrypoint':'skyrecomp'},'previous':None}
        m.atomic_json(self.app.root/'launcher-state.json',state);self.app.state=state
        (runtime/'skyrecomp.log').write_text('runtime log line\nconnect 198.51.100.23:7623 ok\n')
        (runtime/'skygame-build.log').write_text('SKYGAME BUILD LOG MUST NOT SHIP\n')
        (self.data/'skyrecomp.log').write_text(f'data folder log\nsave folder {self.data}/save\n')
        (self.data/'skyrecomp.ini').write_text('sst_name = private\n')
        (self.data/'save').mkdir();(self.data/'save/wiiking2.sav').write_bytes(b'PERSONAL SAVE BYTES')
        (self.data/'save/save.log').write_text('SAVE FOLDER LOG MUST NOT SHIP\n')
        (self.data/'sst-backups').mkdir();(self.data/'sst-backups/backup.log').write_text('BACKUP LOG MUST NOT SHIP\n')
        (self.data/'romfs.bin').write_bytes(b'IVFC game data');(self.data/'exefs').mkdir();(self.data/'exefs/main').write_bytes(b'NSO0')
        (self.data/'skygame.so').write_bytes(b'game library')
        return runtime

    def personal_log(self):
        lines=[f'game dir {POSIX_HOME}/SSHD',f'json path "{WIN_HOME}\\\\sst".replace',f'win path {WIN_HOME}\\skyrecomp.log',
               f'contact {EMAIL}',f'Room {ROOM} joined',f'GET /r/{ROOM}/join',f'SST_SESSION_ROOM={LIVE_ROOM}',f'room code is {LIVE_ROOM}.',
               f'url http://127.0.0.1:5000/#token={TOKEN}',f'{{"host_token": "{HOST_TOKEN}"}}',f'Authorization: Bearer {BEARER}',
               f'lease {self.home}/app/online-sessions/{LEASE}','host 203.0.113.77:7623 ipv6 [2001:db8::1234]:7623 loopback 127.0.0.1:7623',
               'kept: 12:34:56.789 UPDATE VULKAN STATUS kernel 6.1.2.3-generic']
        (self.app.root/'game-launch.log').write_text('\n'.join(lines)+'\n')

    def members(self,path):
        with zipfile.ZipFile(path) as z:return {n.split('/',1)[1]:z.read(n).decode('utf-8') for n in z.namelist()}

    def save(self,**kwargs):
        online=mock.Mock(code=LIVE_ROOM);online.snapshot.return_value={'state':'online','code':LIVE_ROOM,'role':'guest','message':'Connected'}
        self.app.online=online
        return self.app.save_diagnostics(str(self.out),**kwargs)

    def test_contents_and_redaction(self):
        self.install();self.personal_log()
        result=self.save(known_secrets=[TOKEN])
        path=Path(result['path']);self.assertEqual(path.parent,self.out);self.assertEqual(path.stat().st_size,result['size'])
        files=self.members(path);everything='\n'.join(files.values())
        for name in ['summary.txt','version.json','system.json','launcher/status.json','launcher/launcher.log.txt',
                     'runtime/installed-manifest.json','logs/launcher-root/game-launch.log.txt','logs/runtime/skyrecomp.log.txt','logs/data/skyrecomp.log.txt']:
            self.assertIn(name,files)
        version=json.loads(files['version.json'])
        self.assertEqual((version['protocol'],version['runtime_online_protocol'],version['runtime']['id'],version['launcher_version']),(47,47,'v1',m.LAUNCHER_VERSION))
        self.assertIn('ram_gb',json.loads(files['system.json']))
        for secret in [USER,'Hylia Knight',EMAIL,ROOM,LIVE_ROOM,TOKEN,HOST_TOKEN,BEARER,LEASE,str(self.home),'203.0.113','2001:db8','198.51.100']:
            self.assertNotIn(secret,everything,secret)
        log=files['logs/launcher-root/game-launch.log.txt']
        for expected in ['game dir ~/games/SSHD','win path ~\\AppData\\Local\\skyrecomp.log','contact <email>','Room <room> joined','/r/<room>/join',
                         'SST_SESSION_ROOM=<room>','#token=<token>','"host_token": "<token>"','Bearer <token>','sst-<lease>.lease',
                         'host x.x.x.77:7623','[x:…:1234]:7623','loopback 127.0.0.1:7623','12:34:56.789 UPDATE VULKAN STATUS kernel 6.1.2.3-generic']:
            self.assertIn(expected,log)
        self.assertIn('x.x.x.23:7623',files['logs/runtime/skyrecomp.log.txt'])
        self.assertIn('save folder ~/sst-data/save',files['logs/data/skyrecomp.log.txt'])
        status=json.loads(files['launcher/status.json']);self.assertEqual(status['config']['data_dir'],'~/sst-data');self.assertEqual(status['online']['code'],'<room>')

    def assertRedacted(self,text,leaks,kept=(),redactor=None):
        out=(redactor or m.Redactor())(text)
        for leak in leaks:self.assertNotIn(leak,out,(text,out))
        for keep in kept:self.assertIn(keep,out,(text,out))
        return out

    def test_unc_admin_share_hides_pc_and_user_names(self):
        pc='DESKTOP-'+'HYLIA7';bs='\\'
        for text,kept in [(bs*2+pc+bs+'c$'+bs+'Users'+bs+USER+bs+'AppData','~'+bs+'AppData'),
                          (json.dumps(bs*2+pc+bs+'c$'+bs+'Users'+bs+USER+bs+'x'),'<host>'),   # JSON doubles every backslash
                          (bs*2+pc+bs+'Users'+bs+USER+bs+'x','~'+bs+'x'),
                          (bs*2+'?'+bs+'UNC'+bs+pc+bs+'share'+bs+'x','UNC'+bs+'<host>'),
                          ('//'+pc+'/c$/Users/'+USER+'/x','//<host>/~/x'),('//'+pc+'/Users/'+USER+'/x','//<host>~/x'),
                          ('file://'+pc+'/c$/x','file://<host>/c$/x'),('%5C%5C'+pc+'%5Cc%24%5CUsers%5C'+USER+'%5Cx','%5C%5C<host>%5C~%5Cx')]:
            with self.subTest(text=text):self.assertRedacted(text,[pc,USER],[kept])
        for kept in ['regex \\d+ and a\\b','file:///C:/x file://localhost/x']:self.assertEqual(m.Redactor()(kept),kept)

    def test_url_encoded_paths_are_redacted(self):
        user='Hylia%20'+'Knight'
        for text in ['C%3A%5CUsers%5C'+USER+'%5Cx','c%3a%5cusers%5c'+user+'%5Cx','%2Fhome%2F'+USER+'%2Fx','C%3A%2FUsers%2F'+USER+'%2Fx']:
            with self.subTest(text=text):self.assertRedacted('open?path='+text,[USER,'Knight','Hylia'],['open?path=~'])
        profile='\\'.join(['D:','Profiles',USER])   # a home outside Users, known only from USERPROFILE
        self.assertRedacted('D%3A%5CProfiles%5C'+USER+'%5Cx',[USER],['~%5Cx'],m.Redactor(homes=[profile]))

    def test_ip_addresses_after_underscore_are_redacted(self):
        out=self.assertRedacted('peer_192.168.1.77 host_203.0.113.9:7623 peer_2001:db8::1234 192.0.2.5_x',['192.168.1','203.0.113','2001:db8','192.0.2'],
                                ['peer_x.x.x.77','host_x.x.x.9:7623','peer_x:…:1234','x.x.x.5_x'])
        kept='12:34:56.789 UPDATE VULKAN STATUS kernel 6.1.2.3-generic v1.2.3.4 loopback 127.0.0.1:7623 [::1]:7623 peer_127.0.0.1'
        self.assertEqual(m.Redactor()(kept),kept)

    def test_sig_sid_cookie_and_basic_auth_are_redacted(self):
        sig='sv'+'Q2x9Lm';sid='S7d'+'k2Pz';cookie='sess'+'ion=Zx81kq';b64='dXNl'+'cjpwYXNzd29yZA=='
        for text,kept in [('GET /x?sig='+sig+'&se=2026 ok','sig=<token>&se=2026 ok'),('sid='+sid+'; path=/','sid=<token>'),
                          ('Cookie: '+cookie+'; theme=dark','Cookie: <token>'),('Set-Cookie: '+cookie+'; Path=/','Set-Cookie: <token>'),
                          ('Authorization: Basic '+b64,'Authorization: Basic <token>'),('HTTP_AUTHORIZATION=Basic '+b64,'HTTP_AUTHORIZATION=Basic <token>'),
                          ('Cookie: a="'+cookie+'"; theme=dark','Cookie: <token>'),('HTTP_COOKIE='+cookie+'; theme=dark','HTTP_COOKIE=<token>'),('{"Authorization": "Basic '+b64+'", "x": 1}','"Basic <token>", "x": 1')]:
            with self.subTest(text=text):self.assertRedacted(text,[sig,sid,cookie,b64,'Zx81kq','theme=dark'] if 'Cookie' in text else [sig,sid,b64],[kept])
        self.assertEqual(m.Redactor()('caught signal sig=11, sid=3'),'caught signal sig=11, sid=3')

    def test_secret_values_redacted_whole(self):
        for text,kept in [('token=abc%2F'+'secretpart next','token=<token> next'),('password=a!'+'secretpart&x=1','password=<token>&x=1'),
                          ('{"password": "p@ss '+'secretpart", "ok": null}','"password": "<token>", "ok": null'),('{"token": null}','{"token": null}'),
                          (json.dumps({'password':'a"b secretpart','x':1}),'{"password": "<token>", "x": 1}'),
                          (json.dumps('password="a secretpart"'),'password=\\"<token>')]:
            with self.subTest(text=text):self.assertRedacted(text,['secretpart','abc','a!'],[kept])

    def test_url_userinfo_is_redacted(self):
        url='https://'+USER+':'+'pw'+'X81q@sst.example.net:8443/r'
        self.assertRedacted('room_service '+url,[USER,'pwX81q'],['room_service https://<user>@sst.example.net:8443/r'])
        self.assertRedacted('https://'+USER+':p@'+'ssX81q@host/x',[USER,'ssX81q'],['https://<user>@host/x'])
        self.install();self.app.config['room_service']=url;self.app.online=mock.Mock(code='');self.app.online.snapshot.return_value={}
        files=self.members(self.app.save_diagnostics(str(self.out))['path'])
        self.assertEqual(json.loads(files['launcher/status.json'])['config']['room_service'],'https://<user>@sst.example.net:8443/r')

    def test_utf16_and_undecodable_logs(self):
        runtime=self.install();(runtime/'skyrecomp.log').unlink();line=f'game dir {POSIX_HOME}/SSHD peer_203.0.113.77 contact {EMAIL}\n'
        (runtime/'bom-le.log').write_bytes(line.encode('utf-16'))                        # BOM
        (runtime/'bom-be.log').write_bytes(b'\xfe\xff'+line.encode('utf-16-be'))
        (runtime/'nobom.log').write_bytes(line.encode('utf-16-le'))                      # NUL-heavy, no BOM
        (runtime/'utf8bom.log').write_bytes(b'\xef\xbb\xbf'+line.encode())
        (runtime/'padded.log').write_bytes(line.encode()+b'\0'*4096+line.encode())    # power-loss padding stays UTF-8
        (runtime/'mystery.log').write_bytes(bytes(range(256))*64)                        # neither UTF-8 nor UTF-16
        files=self.members(self.save()['path']);everything='\n'.join(files.values())
        for name in ['bom-le','bom-be','nobom','utf8bom','padded']:
            log=files[f'logs/runtime/{name}.log.txt']
            self.assertIn('game dir ~/games/SSHD peer_x.x.x.77 contact <email>',log,name);self.assertNotIn('\0',log)
        for secret in [USER,EMAIL,'203.0.113']:self.assertNotIn(secret,everything)
        self.assertNotIn('logs/runtime/mystery.log.txt',files)
        self.assertRegex(files['summary.txt'],r'mystery\.log: excluded, text (encoding not recognized|does not decode)')
        self.assertRaisesRegex(m.LogEncodingError,'not recognized',m.read_tail,self.write('odd.log',b'a\0\0b'*500))

    def test_mixed_encoding_logs_are_excluded(self):
        runtime=self.install();(runtime/'skyrecomp.log').unlink();line=f'game dir {POSIX_HOME}/SSHD contact {EMAIL}\n'
        (runtime/'bom-then-utf8.log').write_bytes('started\n'.encode('utf-16')+line.encode()*20)   # BOM trusted for a UTF-8 tail
        (runtime/'utf16-then-utf8.log').write_bytes(line.encode('utf-16-le')*3+line.encode()*2)     # NUL-heavy guess, UTF-8 appended
        (runtime/'cjk.log').write_bytes('日本語のログ\n'.encode('utf-16')+line.encode('utf-16-le'))  # real UTF-16 text still ships
        files=self.members(self.save()['path']);everything='\n'.join(files.values())
        for name in ['bom-then-utf8','utf16-then-utf8']:
            self.assertNotIn(f'logs/runtime/{name}.log.txt',files);self.assertIn(f'{name}.log: excluded, mixed text encodings',files['summary.txt'])
        self.assertIn('日本語のログ\ngame dir ~/games/SSHD contact <email>',files['logs/runtime/cjk.log.txt'])
        for encoded in [everything.encode('utf-8'),everything.encode('utf-16-le'),everything.encode('utf-16-be')]:
            for secret in [USER,EMAIL]:self.assertNotIn(secret.encode(),encoded)

    def write(self,name,data):
        path=Path(self.tmp.name)/name;path.write_bytes(data);return path

    def test_utf16_tail_stays_aligned(self):
        path=Path(self.tmp.name)/'big.log';path.write_bytes(('x'*101+'\n'+f'peer_203.0.113.77 {POSIX_HOME}\n').encode('utf-16'))
        for limit in (91,92,93):  # odd limits must not split a UTF-16 code unit
            with self.subTest(limit=limit):
                text=m.read_tail(path,limit);self.assertIn('older bytes omitted',text);self.assertNotIn('\ufffd',text)
                self.assertNotIn('xxxxx',text);self.assertTrue(text.endswith('/games\n'),text)
        self.assertIn('peer_x.x.x.77 ~/games',m.Redactor()(m.read_tail(path,200)))

    def test_repo_guard_fallback_only_in_source_checkout(self):
        fake=Path(self.tmp.name)/'install';(fake/'launcher').mkdir(parents=True);(fake/'scripts').mkdir()
        (fake/'scripts/package_guard.py').write_text('Scanner=name_reason=lambda *a,**k:None\n')
        with mock.patch.object(m,'__file__',str(fake/'launcher/sst_launcher.py')):
            self.assertNotIn(fake/'scripts/package_guard.py',self.app.guard_candidates())
            with self.assertRaisesRegex(m.UpdateError,'package_guard'):self.app.save_diagnostics(str(self.out))
            (fake/'SOURCE-SHA256.json').write_text('{}')
            self.assertEqual(self.app.guard_candidates()[-1],fake/'scripts/package_guard.py')
        self.assertEqual(list(self.out.iterdir()),[])

    def test_netdiag_log_from_data_folder_top_level_only(self):
        """sst-netdiag.log (client/src/sst_netdiag.c) ships from the data folder, redacted; copies elsewhere never do."""
        self.install()
        lines=['2026-12-11 17:12:47Z join: protocol 47, host set, port 7623, UDP on, reconnect on',
               '2026-12-11 17:12:47Z phase: TCP connect (attempt 1)','2026-12-11 17:12:47Z status: online',
               '2026-12-11 17:12:47Z roster: 2 remote players','2026-12-11 17:13:17Z rtt last 30 s: 6 samples, min 21 avg 25 max 40 ms',
               '2026-12-11 17:13:20Z failure: rejected by host (session full), retrying',
               # The client never writes these; redaction still covers the file if an older build did.
               '2026-12-11 17:13:21Z legacy: connect 203.0.113.45:7623 refused',f'2026-12-11 17:13:22Z legacy: Room {LIVE_ROOM} joined']
        (self.data/'sst-netdiag.log').write_text('\n'.join(lines)+'\n')
        (self.data/'sst-netdiag.log.1').write_text('2026-12-11 16:00:00Z status: connecting\n')
        (self.data/'save/sst-netdiag.log').write_text('SAVE FOLDER NETDIAG MUST NOT SHIP\n')
        (self.data/'logs').mkdir();(self.data/'logs/sst-netdiag.log').write_text('NESTED NETDIAG MUST NOT SHIP\n')
        files=self.members(self.save()['path']);everything='\n'.join(files.values())
        log=files['logs/data/sst-netdiag.log.txt']
        for kept in lines[:6]:self.assertIn(kept,log)
        self.assertIn('connect x.x.x.45:7623 refused',log);self.assertIn('Room <room> joined',log)
        self.assertIn('status: connecting',files['logs/data/sst-netdiag.log.1.txt'])
        for secret in ['203.0.113',LIVE_ROOM,'SAVE FOLDER NETDIAG','NESTED NETDIAG']:self.assertNotIn(secret,everything,secret)
        self.assertNotIn('not stored on disk',files['summary.txt']);self.assertIn('sst-netdiag.log',files['summary.txt'])
        self.assertFalse(m.diagnostics_excluded('sst-netdiag.log'))

    def test_error_path_escaped_twice_is_redacted(self):
        """str(OSError) doubles backslashes and json.dumps doubles them again in status.json."""
        self.install();profile='\\'.join(['D:','Profiles',USER])
        err=str(PermissionError(13,'Access is denied',WIN_HOME+'\\SST\\versions\\v2'))+' / '+str(OSError(2,'missing',profile+'\\x'))
        self.app.status.update(error=err,message=err)
        with mock.patch.dict(os.environ,{'USERPROFILE':profile}):files=self.members(self.save()['path'])
        status=files['launcher/status.json']
        for secret in ['Hylia Knight',USER]:self.assertNotIn(secret,status,secret)
        self.assertIn('~\\\\\\\\AppData',status);self.assertEqual(m.Redactor()('C:\\\\\\\\Users\\\\\\\\x y\\\\\\\\z'),'~\\\\\\\\z')

    def test_netdiag_log_missing_still_saves(self):
        self.install();files=self.members(self.save()['path'])
        self.assertIn('logs/data/skyrecomp.log.txt',files);self.assertFalse([n for n in files if 'netdiag' in n])

    def test_saves_backups_game_files_and_skygame_never_included(self):
        self.install();result=self.save();raw=Path(result['path']).read_bytes()
        with zipfile.ZipFile(result['path']) as z:names=z.namelist();text=b''.join(z.read(n) for n in names)
        for name in names:
            self.assertIsNone(m.load_package_guard(self.app.guard_candidates()).name_reason(name),name)
            self.assertFalse(any(part in name.lower() for part in ['/save/','sst-backups','romfs','exefs','skygame','skyrecomp.ini','.sav']),name)
        for marker in [b'PERSONAL SAVE BYTES',b'SAVE FOLDER LOG',b'BACKUP LOG',b'SKYGAME BUILD LOG',b'IVFC',b'sst_name']:
            self.assertNotIn(marker,text);self.assertNotIn(marker,raw)
        for name in ['save/x.log','sst-backups/a.log','romfs.bin','exefs/main','skygame.dll','skygame-build.log','wiiking2.sav','skyrecomp.ini']:
            self.assertTrue(m.diagnostics_excluded(name),name)
        self.assertFalse(m.diagnostics_excluded('skyrecomp.log'))

    def test_guard_blocks_unredacted_report_and_writes_nothing(self):
        self.install();self.personal_log()
        with mock.patch.object(m,'Redactor',lambda *a,**k:(lambda text:text)):
            with self.assertRaisesRegex(m.UpdateError,'safety check blocked'):self.save()
        self.assertEqual(list(self.out.iterdir()),[])

    def test_guard_blocks_excluded_member_injected_after_build(self):
        import io
        self.install();buffer=io.BytesIO()
        with zipfile.ZipFile(buffer,'w') as z:z.writestr('SST-diagnostics/save/wiiking2.sav',b'save')
        with mock.patch.object(m.Launcher,'build_diagnostics',lambda self,known_secrets=():(buffer.getvalue(),['save/wiiking2.sav'])):
            with self.assertRaisesRegex(m.UpdateError,'safety check blocked'):self.save()
        self.assertEqual(list(self.out.iterdir()),[])

    def test_missing_guard_fails_closed(self):
        self.install()
        with mock.patch.object(m.Launcher,'guard_candidates',lambda self:[Path(self.root)/'missing/package_guard.py']):
            with self.assertRaisesRegex(m.UpdateError,'package_guard'):self.save()
        self.assertEqual(list(self.out.iterdir()),[])

    def test_verified_runtime_guard_preferred_and_changed_copy_ignored(self):
        runtime=self.install();guard=Path(__file__).resolve().parents[2]/'scripts/package_guard.py'
        copy=runtime/'online/package_guard.py';copy.write_bytes(guard.read_bytes())
        manifest=json.loads((runtime/'installed-manifest.json').read_text())
        manifest['files']['online/package_guard.py']={'sha256':m.digest(copy),'size':copy.stat().st_size};m.atomic_json(runtime/'installed-manifest.json',manifest)
        self.assertEqual(self.app.guard_candidates()[0],copy)
        copy.write_text('Scanner=name_reason=lambda *a:None\n')
        self.assertNotEqual(self.app.guard_candidates()[0],copy)

    def test_missing_logs_and_no_runtime_still_saves(self):
        result=self.app.save_diagnostics(str(self.out));files=self.members(result['path'])
        self.assertFalse([n for n in files if n.startswith('logs/')])
        self.assertIn('no runtime installed',files['summary.txt']);self.assertIn('no logs found',files['summary.txt'])
        self.assertIsNone(json.loads(files['version.json'])['protocol'])

    def test_default_folder_and_unique_names(self):
        (self.home/'Downloads').mkdir();self.assertEqual(self.app.diagnostics_folder(),self.home/'Downloads')
        (self.home/'Desktop').mkdir();self.assertEqual(self.app.diagnostics_folder(),self.home/'Desktop')
        with self.assertRaises(m.UpdateError):self.app.diagnostics_folder(str(self.home/'nope'))
        first=self.app.save_diagnostics();second=self.app.save_diagnostics()
        self.assertNotEqual(first['path'],second['path']);self.assertEqual(len(list((self.home/'Desktop').glob('SST-diagnostics-*.zip'))),2)
        self.assertFalse(list((self.home/'Desktop').glob('.SST-diagnostics-*')))

    def test_http_endpoint_returns_path_and_size_and_redacts_server_token(self):
        self.install();server=m.Server(('127.0.0.1',0),self.app);t=threading.Thread(target=server.serve_forever,daemon=True);t.start()
        try:
            (self.app.root/'game-launch.log').write_text(f'opened #token={server.token}\nraw {server.token}\n')
            req=urllib.request.Request(f'http://127.0.0.1:{server.server_port}/api/diagnostics',data=json.dumps({'folder':str(self.out)}).encode(),
                                       headers={'Authorization':'Bearer '+server.token,'Content-Type':'application/json'})
            with urllib.request.urlopen(req) as response:result=json.load(response)
        finally:server.shutdown();server.server_close()
        self.assertEqual(Path(result['path']).stat().st_size,result['size'])
        log=self.members(result['path'])['logs/launcher-root/game-launch.log.txt']
        self.assertNotIn(server.token,log);self.assertIn('raw <token>',log)

if __name__=='__main__':unittest.main()
