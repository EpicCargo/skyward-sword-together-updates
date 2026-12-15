"""A brand-new player's whole path through the real launcher HTTP API: the bundled build seeded as the
release ZIP ships it, Update & Play from a fake online feed, choosing the game folder, the first game
start, Host & Play / Join & Play against a fake online runtime, Test connection with a fake checker,
and Close launcher. Then the three most likely first-session failures: no internet, a wrong game
folder and an unreachable room server. Finally the player docs and the launcher page must name the
same buttons, and the in-game names must exist in the game. No game, network or room server is used."""
import hashlib,html,http.client,http.server,json,os,queue,re,subprocess,sys,tempfile,threading,time,unittest,zipfile
from pathlib import Path
from unittest import mock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m
import build_bundle

ROOT=Path(__file__).resolve().parents[2]

CHECKER=b'''#!/usr/bin/env python3
import sys
print('Checking %s using co-op protocol 47...'%sys.argv[1])
print('PASS: host accepted this mod protocol, room and team. Round trip: 12 ms.')
print('UDP PASS: movement datagrams travel both ways.')
'''
# The online runtime the launcher loads from the verified build (online/__init__.py). SST_FAKE_ROOM
# picks how the room server behaves: ok, unreachable (no internet, firewall) or oserror.
ONLINE_INIT=b'from .sst_online import OnlineSession\n'
ONLINE=b'''import os
from .sst_online_transport import TransportError
SST_PROTO = 47
def normalize_code(text):
    return "".join(text.split()).replace("-", "").upper()
class OnlineSession:
    def __init__(self, service, *, helper=None, ca=None, lease=None):
        self.service, self.code, self.role = service, "", ""
    def _fail(self, text):
        mode = os.environ.get("SST_FAKE_ROOM", "ok")
        if mode == "unreachable": raise TransportError(text)
        if mode == "oserror": raise PermissionError(13, "Permission denied", "online-sessions")
    def host(self):
        self._fail("Could not create a secure relay room"); self.code, self.role = "K7QM3X", "host"
    def join(self, code):
        self._fail("Could not connect to the relay")
        code = normalize_code(code)
        if code != "K7QM3X": raise TransportError("No open room has this code. Check it with the host; rooms also end 6 hours after they are created.")
        self.code, self.role = code, "guest"
    def environment(self):
        return {"SST_AUTOCONNECT": "1", "SST_SESSION_SERVER": "127.0.0.1:40000", "SST_SESSION_ROOM": self.code, "SST_SESSION_ROLE": self.role} if self.code else {}
    def snapshot(self):
        return {"state": "online" if self.code else "offline", "message": "Room open", "code": self.code, "role": self.role}
    def close(self):
        self.code = self.role = ""
'''
TRANSPORT=b'class TransportError(Exception):\n    pass\n'

def runtime_files(exe='',real_online=False):
    online={'online/__init__.py':ONLINE_INIT,'online/sst_online.py':ONLINE,'online/sst_online_transport.py':TRANSPORT}
    if real_online:  # the online module a release really ships (publish.py copies these three files)
        here=Path(__file__).resolve().parents[1]
        online={'online/__init__.py':(here/'sst_online_init.py').read_bytes(),'online/sst_online.py':(here/'sst_online.py').read_bytes(),
                'online/sst_online_transport.py':(here/'sst_online_transport.py').read_bytes()}
    return {'skyrecomp'+exe:b'#!/bin/sh\nexit 0\n','sst-session-host'+exe:b'helper','sst-network-check'+exe:CHECKER,**online,'README-SST.txt':b'runtime notes'}

class Game:
    """Stands in for the skyrecomp process the launcher starts."""
    def __init__(self):self.code=None
    def poll(self):return self.code
    def wait(self,timeout=None):return self.code

class Player(unittest.TestCase):
    platform='linux-x86_64';exe='';real_online=False
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.addCleanup(self.tmp.cleanup);self.base=Path(self.tmp.name)
        self.online=self.base/'online-feed';self.online.mkdir()
        self.root=self.base/'Games'/'SST';self.root.mkdir(parents=True)
        # The release ZIP: updates/sst-updates.json plus the seeded v1 build, exactly as build_bundle.py stages it.
        bundle=self.base/'bundle-src';bundle.mkdir();feed,manifest,archive=self.release(bundle,'v1',1)
        (self.root/'updates').mkdir();m.atomic_json(self.root/'updates/sst-updates.json',feed)
        build_bundle.seed_version(self.root,feed,manifest,archive)
        # Only the update address differs from a fresh download: no real network in tests.
        m.atomic_json(self.root/'launcher-config.json',{'feed':str(self.online/'sst-updates.json')})
        self.data=self.base/'SST saves';self.games=[];self.popen=subprocess.Popen
        self.env=mock.patch.dict(os.environ,{'SST_FAKE_ROOM':'ok'});self.env.start();self.addCleanup(self.env.stop)
        self.start()
    def start(self):
        self.app=m.Launcher(self.root,target_platform=self.platform)
        if self.platform.startswith('linux'):self.app.config['data_dir']=str(self.data)  # default: the real ~/.local/share folder
        else:self.data=Path(self.app.config['data_dir'])
        self.app.running_processes=lambda:any(g.poll() is None for g in self.games)
        # Background actions answer 202 at once; each finished one is queued so the test waits for exactly it.
        self.done=queue.Queue()
        for name in ('run','online_action'):
            def finished(*a,_real=getattr(self.app,name),**kw):
                try:return _real(*a,**kw)
                finally:self.done.put(name)
            setattr(self.app,name,finished)
        patch=mock.patch.object(m.subprocess,'Popen',side_effect=self.fake_popen);patch.start();self.addCleanup(patch.stop)
        self.server=m.Server(('127.0.0.1',0),self.app);self.thread=threading.Thread(target=self.server.serve_forever,daemon=True);self.thread.start()
        self.addCleanup(self.server.server_close);self.addCleanup(self.stop_server)
    def stop_server(self):
        if self.thread.is_alive():self.server.shutdown()
    def fake_popen(self,args,**kw):
        if Path(args[0]).name=='skyrecomp'+self.exe:
            game=Game();game.args=args;game.env=kw.get('env');self.games.append(game);return game
        return self.popen(args,**kw)  # the connection checker really runs
    def release(self,folder,rid,sequence,files=None):
        files=files or runtime_files(self.exe,self.real_online)
        manifest={'schema':1,'app':m.APP_ID,'platform':self.platform,'release_id':rid,'entrypoint':'skyrecomp'+self.exe,
                  'files':{n:{'sha256':hashlib.sha256(b).hexdigest(),'size':len(b)} for n,b in files.items()}}
        mp=folder/(rid+'.json');m.atomic_json(mp,manifest);zp=folder/(rid+'.zip')
        with zipfile.ZipFile(zp,'w') as z:
            for n,b in files.items():z.writestr(n,b)
        entry={'url':zp.name,'sha256':m.digest(zp),'size':zp.stat().st_size,'manifest':mp.name,'manifest_sha256':m.digest(mp),'kind':'full'}
        feed={'schema':1,'app':m.APP_ID,'release':{'id':rid,'sequence':sequence,'protocol':47,'platforms':{self.platform:entry}}}
        m.atomic_json(folder/'sst-updates.json',feed);return feed,manifest,zp
    def call(self,path,body=None):
        port=self.server.server_port;c=http.client.HTTPConnection('127.0.0.1',port,timeout=30)
        try:
            raw=json.dumps(body).encode() if body is not None else b''
            c.putrequest('POST' if body is not None else 'GET',path,skip_host=True);c.putheader('Host',f'127.0.0.1:{port}')
            c.putheader('Authorization','Bearer '+self.server.token)
            if body is not None:c.putheader('Content-Type','application/json');c.putheader('Content-Length',str(len(raw)))
            c.endheaders(raw or None);r=c.getresponse();data=r.read()
            return r.status,(json.loads(data) if r.getheader('Content-Type','').startswith('application/json') else data.decode())
        finally:c.close()
    def status(self):return self.call('/api/status')[1]
    def settle(self):
        try:self.done.get(timeout=30)
        except queue.Empty:self.fail('launcher action did not finish')
        st=self.status();self.assertFalse(st['busy']);return st
    def act(self,action):
        self.assertEqual(self.call('/api/action',{'action':action})[0],202);return self.settle()
    def room(self,action,code=''):
        self.assertEqual(self.call('/api/online',{'action':action,'code':code})[0],202);return self.settle()
    def game_folder(self,where):
        (where/'exefs').mkdir(parents=True);(where/'romfs.bin').write_bytes(b'romfs')
        for name in m.EXEFS_MODULES:(where/'exefs'/name).write_bytes(b'nso')
        return where
    def plain(self,text):
        for bad in ('Traceback','[Errno','[WinError','urlopen','URLError','relay','runtime'):self.assertNotIn(bad,text)
        self.assertRegex(text,r'[.!?)]$')

class HappyPath(Player):
    def test_download_to_first_co_op_session_and_quit(self):
        # 1. First start: the page loads, the included build is already installed, settings are fresh.
        code,page=self.call('/');self.assertEqual(code,200);self.assertIn('Update &amp; Play',page)
        st=self.status();self.assertEqual(st['active']['id'],'v1');self.assertEqual(st['config']['game_dir'],'')
        self.assertIsNone(st['error']);self.assertEqual(st['message'],'Ready to check for updates.');self.assertEqual(st['game_dir_problem'],'')
        # 2. Choose the prepared game folder (Browse saves it through /api/config).
        game=self.game_folder(self.base/'Skyward Sword HD')
        self.assertEqual(self.call('/api/config',{'game_dir':str(game)}),(200,{'ok':True}))
        self.assertEqual(self.status()['game_dir_problem'],'')
        # 3. Update & Play: v2 is downloaded, verified and installed; the game starts with the folder.
        self.release(self.online,'v2',2)
        st=self.act('update-play');self.assertIsNone(st['error'],st['message']);self.assertEqual(st['active']['id'],'v2')
        self.assertEqual(st['previous']['id'],'v1');self.assertTrue(st['running'])
        first=self.games[-1];self.assertEqual(first.args,[str(self.root/'versions/v2/skyrecomp'),str(game)])
        self.assertEqual(first.env['LARECOMP_DATA_ROOT'],str(self.data));self.assertTrue(self.data.is_dir())
        self.assertIn('First-time setup',st['message']);self.assertIn('SST window',st['message'])
        # 4. While the game runs, updates and new rooms are refused with what to do.
        self.assertEqual(self.call('/api/action',{'action':'update-play'})[0],202);st=self.settle()
        self.assertIn('Close',st['error']);first.code=0
        # Later starts: the game library exists, so no setup note.
        (game/'skygame.so').write_bytes(b'lib');st=self.act('play')
        self.assertIn('--play',self.games[-1].args);self.assertEqual(st['message'],'SST started.');self.games[-1].code=0
        # 5. Host & Play: the room opens, then the game starts connected to it.
        st=self.room('host');self.assertIsNone(st['error'],st['message']);self.assertEqual(st['online']['code'],'K7QM3X')
        env=self.games[-1].env;self.assertEqual((env['SST_SESSION_ROOM'],env['SST_SESSION_ROLE'],env['SST_AUTOCONNECT']),('K7QM3X','host','1'))
        self.assertIn('Share the code',st['message'])
        st=self.room('leave');self.assertEqual(st['online']['state'],'offline');self.assertIn('keep running',st['message']);self.games[-1].code=0
        # 6. Join & Play with a code typed the way people paste it; it is remembered under Recent sessions.
        st=self.room('join',' k7q-m3x ');self.assertIsNone(st['error'],st['message']);self.assertEqual(st['online']['role'],'guest')
        self.assertEqual([e['label'] for e in st['recent']],['Room K7QM3X']);self.assertEqual(self.games[-1].env['SST_SESSION_ROLE'],'guest')
        # 7. Test connection works while the game runs and remembers the address.
        code,r=self.call('/api/network-check',{'address':'203.0.113.5','room':'','team':''})
        self.assertEqual(code,200);self.assertTrue(r['ok'],r);self.assertEqual(r['address'],'203.0.113.5:7623')
        self.assertIn('Direct 203.0.113.5:7623',[e['label'] for e in self.status()['recent']])
        # 8. Close launcher: the page gets its answer, the server stops and no further start is possible.
        self.assertEqual(self.call('/api/quit',{}),(200,{'ok':True}));self.thread.join(5);self.assertFalse(self.thread.is_alive())
        with self.assertRaisesRegex(m.UpdateError,'closing'):self.app.play()
        self.assertFalse((self.data/'save').exists())  # the launcher never writes saves

class NoInternet(Player):
    """Failure 1: the update server cannot be reached (offline, firewall, proxy)."""
    def unreachable(self):
        with self.app._config_lock:self.app.config['feed']='https://127.0.0.1:9/sst-updates.json'  # discard port: refused at once
    def test_check_explains_and_update_and_play_still_plays_the_included_build(self):
        self.unreachable();self.game_folder(self.base/'SSHD');self.call('/api/config',{'game_dir':str(self.base/'SSHD')})
        st=self.act('check');self.plain(st['error']);self.assertIn('internet connection',st['error']);self.assertIn('unchanged',st['error'])
        st=self.act('update-play');self.assertIsNone(st['error'],st['message']);self.assertTrue(st['running'])
        self.assertEqual(st['active']['id'],'v1');self.plain(st['message'])
    def test_download_host_blocked_after_the_feed_answered(self):
        # The feed is reachable but its files are on a host a firewall blocks.
        feed,_,_=self.release(self.online,'v2',2)
        feed['release']['platforms']['linux-x86_64']['manifest']='https://127.0.0.1:9/v2.json'
        m.atomic_json(self.online/'sst-updates.json',feed)
        st=self.act('update-play');self.plain(st['error']);self.assertIn('could not be reached',st['error'])
        self.assertIn('Update & Play again',st['error']);self.assertEqual(st['active']['id'],'v1');self.assertFalse(self.games)

class WrongGameFolder(Player):
    """Failure 2: the player picks the folder above the prepared one, or a raw dump."""
    def test_problem_is_shown_as_soon_as_the_folder_is_chosen_and_play_refuses(self):
        prepared=self.game_folder(self.base/'Games'/'Skyward Sword HD 1.0.0')
        self.call('/api/config',{'game_dir':str(self.base/'Games')})
        problem=self.status()['game_dir_problem'];self.assertIn('one folder deeper',problem);self.assertIn(str(prepared),problem)
        st=self.act('update-play');self.assertEqual(st['error'],problem);self.assertFalse(self.games)
        # Host & Play says so before it opens a room the game could not join.
        os.environ['SST_FAKE_ROOM']='unreachable';st=self.room('host')
        self.assertEqual(st['error'],problem);self.assertFalse(self.games);os.environ['SST_FAKE_ROOM']='ok'
        dump=self.base/'dump';dump.mkdir();(dump/'game.nsp').write_bytes(b'x');self.call('/api/config',{'game_dir':str(dump)})
        problem=self.status()['game_dir_problem'];self.assertIn('.nsp',problem);self.assertIn('READ-ME-FIRST.txt',problem)
        # Fixing the folder outside the launcher clears the warning without saving again.
        self.game_folder(dump);self.app._game_dir_checked=None
        self.assertEqual(self.status()['game_dir_problem'],'')

class Refusing(http.server.BaseHTTPRequestHandler):
    """A web filter in front of the room server: every request gets 403."""
    def log_message(self,*a):pass
    def refuse(self):
        body=b'Blocked by policy';self.send_response(403);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
    do_GET=do_POST=refuse

class RoomServerUnreachable(Player):
    """Failure 3: Host & Play or Join & Play cannot reach the room server; the game must not start.
    The real online module of a release talks to a closed port or a refusing filter."""
    real_online=True
    def setUp(self):
        super().setUp();self.release(self.online,'v2',2);self.act('update')
    def service(self,address):
        with self.app._config_lock:self.app.config['room_service']=address
    def check_refused(self,expect):
        for action,button in (('host','Host & Play'),('join','Join & Play')):
            with self.subTest(action=action,expect=expect):
                st=self.room(action,'K7QM3X');self.plain(st['error']);self.assertIn(expect,st['error'])
                self.assertIn(button+' again',st['error']);self.assertIn('Connect by address',st['error'])
                self.assertEqual(st['online']['state'],'offline');self.assertIsNone(self.app.online);self.assertFalse(self.games)
    def test_closed_port_no_internet(self):
        self.service('https://127.0.0.1:9');self.check_refused('internet connection')
    def test_web_filter_refuses_with_403(self):
        server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Refusing);threading.Thread(target=server.serve_forever,daemon=True).start()
        self.addCleanup(server.server_close);self.addCleanup(server.shutdown)
        self.service(f'http://127.0.0.1:{server.server_port}');self.check_refused('web filter')
    def test_bad_code_and_local_errors_read_as_sentences(self):
        self.service('https://127.0.0.1:9')
        st=self.room('join','K7QM0X');self.plain(st['error']);self.assertIn('digits 2-9',st['error']);self.assertFalse(self.games)
        # A local file error (the fake module fails as a read-only lease folder would).
        self.real_online=False;self.release(self.online,'v3',3);self.act('update');os.environ['SST_FAKE_ROOM']='oserror'
        st=self.room('host');self.plain(st['error']);self.assertIn('not allowed to write',st['error']);self.assertFalse(self.games)

class WindowsPlayer(Player):
    """The same first session with the Windows build: .exe names, skygame.dll and the default save folder."""
    platform='windows-x86_64';exe='.exe'
    def test_update_play_host_and_play_again(self):
        game=self.game_folder(self.base/'Skyward Sword HD');self.call('/api/config',{'game_dir':str(game)})
        self.assertEqual(self.data,self.root/'user-data'/'skyrecomp')
        self.release(self.online,'v2',2);st=self.act('update-play');self.assertIsNone(st['error'],st['message'])
        self.assertEqual(self.games[-1].args,[str(self.root/'versions/v2/skyrecomp.exe'),str(game)]);self.games[-1].code=0
        self.assertEqual(self.games[-1].env['LARECOMP_DATA_ROOT'],str(self.data))
        (game/'skygame.dll').write_bytes(b'lib');st=self.room('host');self.assertIsNone(st['error'],st['message'])
        self.assertIn('--play',self.games[-1].args);self.assertEqual(self.games[-1].env['SST_SESSION_ROLE'],'host')
        self.assertEqual(self.app.verify_online_helper().name,'sst-session-host.exe')

class DocsMatchTheScreens(unittest.TestCase):
    """Every bold control name in playing.md and hosting.md exists on the launcher page or in the game."""
    NOT_CONTROLS={'ESC -> Multiplayer','ESC -> Developer','Settings -> Video -> Frame rate -> 60 FPS','SST Update and Play.exe',
                  'same port number','UDP on that same port','TCP and UDP','TCP 7623 is required','UDP 7623 is optional','7623',
                  'Windows Security > Firewall & network protection > Allow an app through firewall','WAN','Internet','IPv4',
                  'Allow','Cancel','Private','Public','Note','Here, N m away'}
    @classmethod
    def setUpClass(cls):
        cls.page=' '.join(html.unescape(re.sub(r'<[^>]+>','',m.UI)).split())
        # Strings of the game's menu code (runtime/ui/*.mm) after every engine patch: '-' lines remove, '+' lines add.
        live={};current=''
        for patch in sorted((ROOT/'engine-patches').glob('*.patch')):
            for line in patch.read_text(encoding='utf-8',errors='replace').splitlines():
                if line.startswith('diff --git '):current=line.split(' b/',1)[-1];continue
                if not re.fullmatch(r'runtime/ui/\w+\.mm',current) or line.startswith(('+++','---')) or line[:1] not in '+-':continue
                for text in re.findall(r'"((?:[^"\\]|\\.)*)"',line):
                    text=text.split('##')[0]
                    live[text]=live.get(text,0)+(1 if line[0]=='+' else -1)
        items={t for t,n in live.items() if n>0 and t}
        cls.game_items=items|{re.sub(r'\s*[(:]?\s*%.*$','',t) for t in items}
        # Message texts the docs quote: client C sources, the room module, the launcher and the relay.
        corpus=[ROOT/'launcher/sst_launcher.py',ROOT/'launcher/sst_online_transport.py',ROOT/'server/relay.js',*sorted((ROOT/'client/src').glob('*.[ch]'))]
        cls.messages='\n'.join(p.read_text(encoding='utf-8',errors='replace') for p in corpus)+'\n'.join(items)
    def test_bold_names_exist(self):
        for doc in ('docs/playing.md','docs/hosting.md'):
            text=re.sub(r'<!--.*?-->','',(ROOT/doc).read_text(encoding='utf-8'),flags=re.S)
            for term in sorted({' '.join(t.split()) for t in re.findall(r'\*\*([^*]+)\*\*',text)}):
                if term.endswith(('.',':')) or term in self.NOT_CONTROLS or not term.strip():continue
                with self.subTest(doc=doc,term=term):
                    self.assertTrue(term in self.page or term in self.game_items,f'{term!r} is neither on the launcher page nor in the game')
    def test_quoted_messages_exist(self):
        """First-column `message` cells of the docs' tables are texts the player really sees."""
        # Placeholders, numbers and ':' joints stand where the code prints a %s or %u.
        holes=re.compile(r'\.\.\.|:\s|\b(?:IP:PORT|IP|PORT|NAME|REASON|HINT|N|M|\d+)\b')
        composed={'Co-op join rejected':'sst_notice.c prints "Co-op join %s: %s." with "rejected"',
                  'Connection refused':'the operating system\'s socket error text'}
        for doc in ('docs/playing.md','docs/hosting.md'):
            for row in (ROOT/doc).read_text(encoding='utf-8').splitlines():
                if not row.startswith('| `'):continue
                for quoted in re.findall(r'`([^`]+)`',row.split(' | ')[0]):
                    for part in holes.split(quoted):
                        part=part.strip(' .()')
                        if len(part)<6 or part in composed:continue
                        with self.subTest(doc=doc,text=part):self.assertIn(part,self.messages)
    def test_launcher_names_the_in_game_fields(self):
        for field in ('Name','Host address','Room','Team','Host game','Join game','Disconnect','Resync and reload area','Sync and catch up'):
            self.assertIn(field,self.game_items)
        self.assertNotIn('Catch up',self.game_items)  # renamed by a later patch: the docs must not use it
        self.assertIn('Host address, Room and Team',self.page)
    def test_package_readme_names_real_buttons_and_no_developer_steps(self):
        readme=build_bundle.package_readme(ROOT)
        for name in ('Update & Play','Game folder & settings','Host & Play','Join & Play','Test connection','Save diagnostics'):
            self.assertIn(name,readme);self.assertIn(name,self.page)
        self.assertIn('The game folder\n---',readme)  # the launcher's game folder errors point here
        hosting=(ROOT/'docs/hosting.md').read_text(encoding='utf-8')
        self.assertFalse('Launch `scripts/play.sh`' in hosting,'hosting.md starts with a developer script')

if __name__=='__main__':unittest.main()
