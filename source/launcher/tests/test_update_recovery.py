"""Half-applied, interrupted, offline and wrong-base updates. Loopback-only fixtures."""
import contextlib,errno,hashlib,http.server,json,os,shutil,socket,sys,tempfile,threading,unittest,zipfile
from pathlib import Path
from unittest import mock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m
import publish

class Fixture(unittest.TestCase):
    platform='linux-x86_64'
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.base=Path(self.tmp.name);self.releases=self.base/'releases';self.releases.mkdir()
        self.app=m.Launcher(self.base/'app',target_platform=self.platform);self.app.running_processes=lambda:False
        self.app.config['feed']=str(self.releases/'feed.json');self.app.config['fallback_feed']=str(self.base/'no-fallback.json')
        self.data=self.base/'private';self.data.mkdir();(self.data/'save.sav').write_bytes(b'personal save');self.app.config['data_dir']=str(self.data)
    def tearDown(self):self.tmp.cleanup()
    def release(self,rid='v1',sequence=1,files=None,protocol=47):
        files=files or {'skyrecomp':b'#!/bin/sh\nexit 0\n','compiler/header.h':b'SDK'}
        manifest={'schema':1,'app':m.APP_ID,'platform':'linux-x86_64','release_id':rid,'entrypoint':'skyrecomp','files':{n:{'sha256':hashlib.sha256(b).hexdigest(),'size':len(b)} for n,b in files.items()}}
        mp=self.releases/(rid+'.json');m.atomic_json(mp,manifest);zp=self.releases/(rid+'.zip')
        with zipfile.ZipFile(zp,'w') as z:
            for n,b in files.items():z.writestr(n,b)
        entry={'url':zp.name,'sha256':m.digest(zp),'size':zp.stat().st_size,'manifest':mp.name,'manifest_sha256':m.digest(mp),'kind':'full'}
        feed={'schema':1,'app':m.APP_ID,'release':{'id':rid,'sequence':sequence,'protocol':protocol,'platforms':{'linux-x86_64':entry}}}
        m.atomic_json(self.releases/'feed.json',feed);return feed
    def leftovers(self):
        versions=self.app.root/'versions';cache=self.app.root/'cache'
        return sorted([p.name for p in versions.glob('.staging-*')]+[p.name for p in cache.glob('*.part')])

class InterruptedUpdates(Fixture):
    def test_power_loss_leftovers_are_removed_by_the_next_update(self):
        self.release();self.app.run('update')
        # A hard kill skips every finally block: staging folders and partial downloads stay behind.
        stale=self.app.root/'versions/.staging-dead';(stale/'compiler').mkdir(parents=True);(stale/'skyrecomp').write_bytes(b'half')
        (self.app.root/'cache'/('0'*64+'.part')).write_bytes(b'partial')
        self.release('v2',2,{'skyrecomp':b'new','compiler/header.h':b'SDK'});self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v2');self.assertEqual(self.leftovers(),[])
    def test_power_loss_after_rename_leaves_damaged_folder_that_is_replaced(self):
        self.release();self.app.run('update')
        # Folder renamed into place but its data never reached the disk; state still names v1.
        damaged=self.app.root/'versions/v2';damaged.mkdir();(damaged/'skyrecomp').write_bytes(b'')
        self.release('v2',2,{'skyrecomp':b'new','compiler/header.h':b'SDK'});self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v2');self.assertEqual((self.app.active_dir()/'skyrecomp').read_bytes(),b'new')
        self.assertEqual(self.app.state['previous']['id'],'v1');self.assertEqual((self.data/'save.sav').read_bytes(),b'personal save')
    def test_complete_folder_from_interrupted_activation_is_reused(self):
        self.release();self.app.run('update');saved=json.loads((self.app.root/'launcher-state.json').read_text())
        self.release('v2',2,{'skyrecomp':b'new','compiler/header.h':b'SDK'});self.app.run('update')
        m.atomic_json(self.app.root/'launcher-state.json',saved)  # crash before the state file was replaced
        inode=(self.app.root/'versions/v2/skyrecomp').stat().st_ino
        self.app.run('update');self.assertEqual(self.app.state['active']['id'],'v2')
        self.assertEqual((self.app.root/'versions/v2/skyrecomp').stat().st_ino,inode)
    def test_damaged_installed_build_is_repaired_by_update(self):
        self.release();self.app.run('update');(self.app.active_dir()/'skyrecomp').write_bytes(b'corrupt')
        with self.assertRaises(m.UpdateError):self.app.verify_entrypoint()
        self.app.run('update')
        self.app.verify_entrypoint();self.assertIsNone(self.app.state['previous']);self.assertEqual(self.app.state['active']['id'],'v1')
    def test_zero_length_manifest_from_power_loss_is_treated_as_damaged(self):
        self.release();self.app.run('update')
        leftover=self.app.root/'versions/v2';leftover.mkdir();(leftover/'installed-manifest.json').write_bytes(b'')
        self.release('v2',2,{'skyrecomp':b'new','compiler/header.h':b'SDK'});self.app.run('update')
        self.assertEqual((self.app.active_dir()/'skyrecomp').read_bytes(),b'new')
        (self.app.active_dir()/'installed-manifest.json').write_bytes(b'');self.app.run('update');self.app.verify_entrypoint()
    def test_prune_keeps_files_the_launcher_did_not_install(self):
        self.release('v1',1);self.app.run('update');(self.app.active_dir()/'game-wrote-this.log').write_bytes(b'keep')
        for i in (2,3):self.release(f'v{i}',i,{'skyrecomp':f'build {i}'.encode()});self.app.run('update')
        self.assertEqual(sorted(p.name for p in (self.app.root/'versions/v1').iterdir()),['game-wrote-this.log'])
    def test_disk_full_preflight_keeps_installed_build(self):
        self.release();self.app.run('update');self.release('v2',2,{'skyrecomp':b'new','compiler/header.h':b'SDK'})
        with mock.patch.object(m.shutil,'disk_usage',return_value=shutil._ntuple_diskusage(1,1,0)):
            with self.assertRaisesRegex(m.UpdateError,'disk space'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1');self.app.verify_entrypoint();self.assertEqual(self.leftovers(),[])
    def test_disk_full_during_extract_is_reported_and_cleaned(self):
        self.release();self.app.run('update');self.release('v2',2,{'skyrecomp':b'new','compiler/header.h':b'SDK'})
        def full(*a,**k):raise OSError(errno.ENOSPC,'No space left on device')
        with mock.patch.object(m.shutil,'copyfileobj',full):
            with self.assertRaisesRegex(m.UpdateError,'Not enough free disk space.*unchanged'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1');self.assertEqual(self.leftovers(),[]);self.assertFalse((self.app.root/'versions/v2').exists())
    def test_old_archives_and_runtimes_are_pruned(self):
        for i in range(1,5):self.release(f'v{i}',i,{'skyrecomp':f'build {i}'.encode()});self.app.run('update')
        self.assertEqual(sorted(p.name for p in (self.app.root/'versions').iterdir()),['v3','v4'])
        self.assertEqual(len(list((self.app.root/'cache').glob('*.zip'))),1)
        self.app.run('rollback');self.assertEqual(self.app.state['active']['id'],'v3')

class TightDisk(Fixture):
    platform='windows-x86_64'
    def test_small_patch_fits_where_full_expansion_would_not(self):
        big=os.urandom(4*1024*1024)
        src=lambda name,files:WindowsPatches.source(self,name,files)
        out1=self.releases/'w1';e1,_=publish.windows_release(src('a.zip',{'skyrecomp.exe':b'one','big.bin':big}),out1,'w1')
        m.atomic_json(out1/'f.json',{'schema':1,'app':m.APP_ID,'release':{'id':'w1','sequence':1,'protocol':47,'platforms':{'windows-x86_64':e1}}})
        self.app.config['feed']=str(out1/'f.json');self.app.run('update')
        out2=self.releases/'w2';e2,_=publish.windows_release(src('b.zip',{'skyrecomp.exe':b'two','big.bin':big}),out2,'w2',previous=out1/'sst-manifest-windows-x86_64-w1.json')
        m.atomic_json(out2/'f.json',{'schema':1,'app':m.APP_ID,'release':{'id':'w2','sequence':2,'protocol':47,'platforms':{'windows-x86_64':e2}}})
        self.app.config['feed']=str(out2/'f.json')
        # Room for the patch and its one changed file, not for another copy of big.bin.
        with mock.patch.object(m.shutil,'disk_usage',return_value=shutil._ntuple_diskusage(1,1,17*1024*1024)):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'w2')

class Downgrades(Fixture):
    def test_same_sequence_different_build_is_refused(self):
        self.release('v2',2);self.app.run('update');self.release('v2b',2,{'skyrecomp':b'other'})
        with self.assertRaisesRegex(m.UpdateError,'same version number'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v2')
    def test_rollback_keeps_newer_build_as_channel_floor(self):
        self.release('v1',1);self.app.run('update');self.release('v3',3,{'skyrecomp':b'v3'});self.app.run('update');self.app.run('rollback')
        self.release('v2',2,{'skyrecomp':b'v2'})
        with self.assertRaisesRegex(m.UpdateError,'older than one you already installed'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1')
        self.release('v3',3,{'skyrecomp':b'v3'});self.app.run('update');self.assertEqual(self.app.state['active']['id'],'v3')

class ProtocolNotices(Fixture):
    def test_check_and_update_name_protocol_change(self):
        self.release('v1',1);self.app.run('update');self.release('v2',2,{'skyrecomp':b'new'},protocol=48)
        self.app.run('check');self.assertIn('co-op protocol (47 to 48)',self.app.status['message']);self.assertIn('everyone playing together needs to update',self.app.status['message'])
        self.app.run('update');self.assertIn('friends must update too',self.app.status['message'])

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self,*a):pass
    def do_GET(self):
        routes=self.server.routes;name=self.path.lstrip('/')
        if name not in routes:self.send_response(404);self.end_headers();return
        body,mode=routes[name]
        self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers()
        if mode=='truncate':self.wfile.write(body[:len(body)//2]);self.wfile.flush();self.connection.shutdown(socket.SHUT_RDWR)
        else:self.wfile.write(body)

class Offline(Fixture):
    def serve(self,routes):
        server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Handler);server.routes=routes
        threading.Thread(target=server.serve_forever,daemon=True).start();self.addCleanup(server.server_close);self.addCleanup(server.shutdown)
        return f'http://127.0.0.1:{server.server_port}/'
    def closed_port(self):
        with socket.socket() as s:s.bind(('127.0.0.1',0));return s.getsockname()[1]
    def install_then(self,feed):
        self.release();self.app.run('update');self.app.config['feed']=feed;played=[]
        self.app.play=lambda setup=False:played.append(setup);self.app.run('update-play')
        self.assertEqual(played,[False]);self.assertEqual(self.app.state['active']['id'],'v1');self.assertIn('could not be checked',self.app.status['message'])
    def test_unreachable_channel_still_plays_installed_build(self):
        self.install_then(f'http://127.0.0.1:{self.closed_port()}/sst-updates.json')
    def test_captive_portal_html_still_plays_installed_build(self):
        self.install_then(self.serve({'sst-updates.json':(b'<html>Sign in to Wi-Fi</html>','full')})+'sst-updates.json')
    def test_non_object_channel_still_plays_installed_build(self):
        self.install_then(self.serve({'sst-updates.json':(b'[1,2]','full')})+'sst-updates.json')
    def test_offline_without_install_explains(self):
        self.app.config['feed']=f'http://127.0.0.1:{self.closed_port()}/sst-updates.json'
        with self.assertRaisesRegex(m.UpdateError,'no SST build is installed'):self.app.run('update-play')
    def test_truncated_download_is_retryable(self):
        self.release();self.app.run('update');feed=self.release('v2',2,{'skyrecomp':b'x'*200000})
        url=self.serve({'feed.json':(json.dumps(feed).encode(),'full'),'v2.json':((self.releases/'v2.json').read_bytes(),'full'),'v2.zip':((self.releases/'v2.zip').read_bytes(),'truncate')})
        self.app.config['feed']=url+'feed.json'
        with self.assertRaisesRegex(m.UpdateError,'unchanged'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1');self.assertEqual(self.leftovers(),[])

class LauncherSelfUpdate(Fixture):
    def feed(self,raw,version=None):
        version=version or m.LAUNCHER_VERSION+1;(self.releases/'launcher.py').write_bytes(raw)
        return {'launcher':{'version':version,'url':'launcher.py','size':len(raw),'sha256':hashlib.sha256(raw).hexdigest()}}
    def test_malformed_channel_never_raises_outside_update_error(self):
        target=self.app.root/'sst_launcher.py';target.write_bytes(b'previous')
        for feed in [[],'x',{'launcher':[]},{'launcher':{'version':m.LAUNCHER_VERSION+1,'url':5,'size':1,'sha256':'0'*64}}]:
            with self.subTest(feed=feed),self.assertRaises(m.UpdateError):m.upgrade_launcher(self.app.root,feed,str(self.releases/'feed.json'))
        with self.assertRaisesRegex(m.UpdateError,'not valid Python'):m.upgrade_launcher(self.app.root,self.feed(b'def (:\n'),str(self.releases/'feed.json'))
        self.assertEqual(target.read_bytes(),b'previous')
    def test_launcher_that_cannot_start_is_not_installed(self):
        target=self.app.root/'sst_launcher.py';target.write_bytes(b'previous')
        raw=f"APP_ID = 'skyward-sword-together'\nLAUNCHER_VERSION = {m.LAUNCHER_VERSION+1}\nimport module_that_does_not_exist\n".encode()
        with self.assertRaisesRegex(m.UpdateError,'start-up check'):m.upgrade_launcher(self.app.root,self.feed(raw),str(self.releases/'feed.json'))
        self.assertEqual(target.read_bytes(),b'previous');self.assertEqual(list(self.app.root.glob('.launcher-update-*')),[])
    def test_real_launcher_source_passes_start_check(self):
        source=Path(m.__file__).read_bytes()
        raw=source.replace(f'LAUNCHER_VERSION = {m.LAUNCHER_VERSION}\n'.encode(),f'LAUNCHER_VERSION = {m.LAUNCHER_VERSION+1}\n'.encode(),1)
        self.assertNotEqual(raw,source)
        self.assertTrue(m.upgrade_launcher(self.app.root,self.feed(raw),str(self.releases/'feed.json')))
        self.assertEqual((self.app.root/'sst_launcher.py').read_bytes(),raw)
    def test_working_launcher_passes_start_check(self):
        raw=f"APP_ID = 'skyward-sword-together'\nLAUNCHER_VERSION = {m.LAUNCHER_VERSION+1}\n".encode()
        self.assertTrue(m.upgrade_launcher(self.app.root,self.feed(raw),str(self.releases/'feed.json')))
        self.assertEqual((self.app.root/'sst_launcher.py').read_bytes(),raw)

def raw_reply(test,reply):
    """Loopback socket that answers every request with these exact bytes, then closes."""
    s=socket.socket();s.bind(('127.0.0.1',0));s.listen(8);test.addCleanup(s.close)
    def loop():
        while True:
            try:c,_=s.accept()
            except OSError:return
            with c:c.recv(65536);c.sendall(reply)
    threading.Thread(target=loop,daemon=True).start();return f'http://127.0.0.1:{s.getsockname()[1]}/'

class HostileChannel(Fixture):
    """Review 2026-12-11: replies that are not OSError/ValueError must not skip the offline fallback."""
    serve=Offline.serve;install_then=Offline.install_then
    def test_non_http_reply_still_plays_installed_build(self):
        self.install_then(raw_reply(self,b'NOT-HTTP\r\n\r\n')+'sst-updates.json')
    def test_deeply_nested_json_still_plays_installed_build(self):
        self.install_then(raw_reply(self,b'HTTP/1.0 200 OK\r\n\r\n'+b'['*200000)+'sst-updates.json')
    def test_truncated_chunked_download_is_an_update_error(self):
        self.release();self.app.run('update');feed=self.release('v2',2,{'skyrecomp':b'x'*200000});url=raw_reply(self,b'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1000\r\nshort')
        files={'feed.json':(json.dumps({**feed,'release':{**feed['release'],'platforms':{'linux-x86_64':{**feed['release']['platforms']['linux-x86_64'],'url':url+'v2.zip'}}}}).encode(),'full'),
               'v2.json':((self.releases/'v2.json').read_bytes(),'full')}
        self.app.config['feed']=self.serve(files)+'feed.json'
        with self.assertRaisesRegex(m.UpdateError,'interrupted.*unchanged'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1');self.assertEqual(self.leftovers(),[])
    def test_https_redirect_through_plain_http_is_refused(self):
        if not shutil.which('openssl'):self.skipTest('OpenSSL required for local TLS certificate')
        import ssl,subprocess
        key,cert=self.base/'key.pem',self.base/'cert.pem'
        subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','1','-subj','/CN=localhost','-addext','subjectAltName=DNS:localhost,IP:127.0.0.1',
                        '-keyout',str(key),'-out',str(cert)],check=True,timeout=30,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        def tls(routes):
            server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Redirecting);server.routes=routes
            ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);ctx.load_cert_chain(cert,key);server.socket=ctx.wrap_socket(server.socket,server_side=True)
            threading.Thread(target=server.serve_forever,daemon=True).start();self.addCleanup(server.server_close);self.addCleanup(server.shutdown)
            return f'https://127.0.0.1:{server.server_port}/'
        attacker=tls({'feed.json':b'{"attacker":"feed"}'})
        hop=http.server.ThreadingHTTPServer(('127.0.0.1',0),Redirecting);hop.routes={'hop':attacker+'feed.json'}
        threading.Thread(target=hop.serve_forever,daemon=True).start();self.addCleanup(hop.server_close);self.addCleanup(hop.shutdown)
        legit=tls({'feed.json':f'http://127.0.0.1:{hop.server_port}/hop'})
        with self.assertRaisesRegex(m.UpdateError,'away from HTTPS'):m.fetch_json(legit+'feed.json',cert)

class Redirecting(http.server.BaseHTTPRequestHandler):
    """str route: 302 to it. bytes route: 200 with that body."""
    def log_message(self,*a):pass
    def do_GET(self):
        target=self.server.routes.get(self.path.lstrip('/'))
        if isinstance(target,str):self.send_response(302);self.send_header('Location',target);self.send_header('Content-Length','0');self.end_headers()
        elif target is None:self.send_response(404);self.send_header('Content-Length','0');self.end_headers()
        else:self.send_response(200);self.send_header('Content-Length',str(len(target)));self.end_headers();self.wfile.write(target)

class DefaultChannelPinning(Fixture):
    """Review 2026-12-11: the built-in GitHub channel may only download from GitHub hosts; custom channels keep the old rules."""
    GITHUB=['https://github.com/EpicCargo/skyward-sword-together-updates/releases/latest/download/sst.zip',
            'https://objects.githubusercontent.com/github-production-release-asset/1/2?sig=x',
            'https://release-assets.githubusercontent.com/github-production-release-asset/1/2?sig=x',
            'https://codeload.github.com/EpicCargo/skyward-sword-together-updates/zip/refs/tags/v1']
    def tls_fixture(self):
        if not shutil.which('openssl'):self.skipTest('OpenSSL required for local TLS certificate')
        import ssl,subprocess
        key,cert=self.base/'key.pem',self.base/'cert.pem'
        if not cert.exists():
            subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','1','-subj','/CN=localhost','-addext','subjectAltName=DNS:localhost,IP:127.0.0.1',
                            '-keyout',str(key),'-out',str(cert)],check=True,timeout=30,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        def tls(routes):
            server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Redirecting);server.routes=routes
            ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);ctx.load_cert_chain(cert,key);server.socket=ctx.wrap_socket(server.socket,server_side=True)
            threading.Thread(target=server.serve_forever,daemon=True).start();self.addCleanup(server.server_close);self.addCleanup(server.shutdown)
            return server.server_port
        return cert,tls
    def pin_loopback(self,feed):
        # Stand-in for GitHub: the default feed is a loopback HTTPS URL and only 127.0.0.1 is "on-host"; localhost is "off-host".
        for patch in [mock.patch.object(m,'DEFAULT_FEED',feed),mock.patch.object(m,'DEFAULT_FEED_HOSTS',frozenset({'127.0.0.1'}))]:
            patch.start();self.addCleanup(patch.stop)
    def test_github_release_hosts_pass_and_others_are_refused(self):
        for url in self.GITHUB:
            with self.subTest(url=url):self.assertTrue(m.pinned_url_ok(url))
        for url in ['https://example.com/sst.zip','http://github.com/x','https://github.com.evil.example/x','https://evil.example/github.com',
                    'https://raw.githubusercontent.com/x','https://user'+chr(64)+'github.com/x','https://gist.github.com/x']:
            # URL userinfo is assembled at run time: SST-Launcher-Source.zip ships this file and the package guard refuses addresses.
            with self.subTest(url=url):self.assertFalse(m.pinned_url_ok(url))
    def test_default_feed_with_off_host_download_is_refused(self):
        for name,url in [('manifest','https://example.com/v1.json'),('url','https://example.com/v1.zip')]:
            with self.subTest(name=name),self.assertRaisesRegex(m.UpdateError,'only download from GitHub'):
                m.open_source(m.location(url,m.DEFAULT_FEED),channel=m.DEFAULT_FEED)
        feed={'launcher':{'version':m.LAUNCHER_VERSION+1,'url':'https://example.com/sst_launcher.py','size':5,'sha256':'0'*64}}
        with self.assertRaisesRegex(m.UpdateError,'only download from GitHub'):m.upgrade_launcher(self.app.root,feed,m.DEFAULT_FEED)
    def test_default_feed_install_with_off_host_package_is_refused(self):
        feed=self.release();e=feed['release']['platforms']['linux-x86_64'];e.update(manifest='https://example.com/v1.json',url='https://example.com/v1.zip')
        data={**feed,'_source':m.DEFAULT_FEED,'_fallback':False}
        with self.assertRaisesRegex(m.UpdateError,'only download from GitHub'):self.app.install(data,e)
        self.assertIsNone(self.app.state.get('active'))
    def test_default_feed_redirect_off_host_is_refused(self):
        cert,tls=self.tls_fixture()
        offhost=tls({'v1.zip':b'attacker'})
        port=tls({'feed.json':b'{}','v1.zip':f'https://localhost:{offhost}/v1.zip'})
        feed=f'https://127.0.0.1:{port}/feed.json';self.pin_loopback(feed)
        with self.assertRaisesRegex(m.UpdateError,'redirected away from GitHub'):m.open_source(m.location('v1.zip',feed),cert,channel=feed)
        # The feed fetch itself is pinned too, without a channel argument.
        moved=tls({'feed.json':f'https://localhost:{offhost}/v1.zip'});self.pin_loopback(f'https://127.0.0.1:{moved}/feed.json')
        with self.assertRaisesRegex(m.UpdateError,'redirected away from GitHub'):m.fetch_json(f'https://127.0.0.1:{moved}/feed.json',cert)
    def test_default_feed_redirect_between_allowed_hosts_passes(self):
        cert,tls=self.tls_fixture()
        asset=tls({'asset':b'release bytes'})
        port=tls({'feed.json':b'{"ok":1}','v1.zip':f'https://127.0.0.1:{asset}/asset'})
        feed=f'https://127.0.0.1:{port}/feed.json';self.pin_loopback(feed)
        self.assertEqual(m.fetch_json(feed,cert),{'ok':1})
        with m.open_source(m.location('v1.zip',feed),cert,channel=feed) as f:self.assertEqual(f.read(),b'release bytes')
    def test_custom_feed_keeps_any_https_host_and_loopback_http(self):
        cert,tls=self.tls_fixture()
        offhost=tls({'v1.zip':b'mirror bytes'})
        port=tls({'feed.json':b'{"ok":1}','v1.zip':f'https://localhost:{offhost}/v1.zip'})
        feed=f'https://127.0.0.1:{port}/feed.json'  # DEFAULT_FEED unchanged: this is a custom channel
        self.assertEqual(m.fetch_json(feed,cert),{'ok':1})
        with m.open_source(m.location('v1.zip',feed),cert,channel=feed) as f:self.assertEqual(f.read(),b'mirror bytes')
        self.assertEqual(m.location('https://example.com/v1.zip',feed),'https://example.com/v1.zip')
        # Loopback-http custom channel: relative and loopback http file URLs still work end to end.
        self.release();url=Offline.serve(self,{'feed.json':((self.releases/'feed.json').read_bytes(),'full'),'v1.json':((self.releases/'v1.json').read_bytes(),'full'),'v1.zip':((self.releases/'v1.zip').read_bytes(),'full')})
        self.assertEqual(m.location(url+'v1.zip',url+'feed.json'),url+'v1.zip')
        self.app.config['feed']=url+'feed.json';self.app.run('update');self.assertEqual(self.app.state['active']['id'],'v1')
    def test_https_feed_naming_http_file_is_refused(self):
        for feed in [m.DEFAULT_FEED,'https://example.com/feed.json','https://127.0.0.1:8443/feed.json']:
            for url in ['http://127.0.0.1:8000/v1.zip','http://localhost/v1.zip','http://example.com/v1.zip']:
                with self.subTest(feed=feed,url=url),self.assertRaisesRegex(m.UpdateError,'cannot name plain HTTP'):m.location(url,feed)
        feed=self.release();e=feed['release']['platforms']['linux-x86_64'];e['url']='http://127.0.0.1:1/v1.zip';e['manifest']='http://127.0.0.1:1/v1.json'
        with self.assertRaisesRegex(m.UpdateError,'cannot name plain HTTP'):self.app.install({**feed,'_source':'https://example.com/feed.json','_fallback':False},e)

class ReviewHardening(Fixture):
    def test_release_ids_windows_would_rename_are_refused(self):
        for rid in ['v1.','CON','nul.v1','Com1','LPT9.x']:
            m.atomic_json(self.releases/'f.json',{'schema':1,'app':m.APP_ID,'release':{'id':rid,'sequence':1,'protocol':1}})
            with self.subTest(rid=rid),self.assertRaisesRegex(m.UpdateError,'Invalid release identifier'):self.app._channel(str(self.releases/'f.json'))
        for rid in ['v1','2026.12.11-x','console','v1.2']:
            m.atomic_json(self.releases/'f.json',{'schema':1,'app':m.APP_ID,'release':{'id':rid,'sequence':1,'protocol':1}})
            with self.subTest(rid=rid):self.app._channel(str(self.releases/'f.json'))
    def test_non_object_manifest_is_an_update_error(self):
        for value in [[1],'x',None,5]:
            with self.subTest(value=value),self.assertRaises(m.UpdateError):m.validate_manifest(value)
    def test_other_build_with_the_floor_sequence_is_refused_after_rollback(self):
        self.release('v1',1);self.app.run('update');self.release('v3',3,{'skyrecomp':b'v3'});self.app.run('update');self.app.run('rollback')
        self.release('v3b',3,{'skyrecomp':b'v3b'})
        with self.assertRaisesRegex(m.UpdateError,'older than one you already installed'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'v1')
    def test_prune_never_deletes_through_a_planted_link(self):
        outside=self.base/'outside';outside.mkdir();(outside/'header.h').write_bytes(b'SDK');(outside/'skyrecomp').write_bytes(b'#!/bin/sh\nexit 0\n')
        self.release('v1',1);self.app.run('update');old=self.app.root/'versions/v1'
        shutil.rmtree(old/'compiler');os.symlink(outside,old/'compiler')
        for i in (2,3):self.release(f'v{i}',i,{'skyrecomp':f'build {i}'.encode(),'compiler/header.h':b'SDK'});self.app.run('update')
        self.assertEqual((outside/'header.h').read_bytes(),b'SDK')
        # The whole runtime folder replaced by a link (a Windows junction is not is_symlink() there).
        linked=self.app.root/'versions/v9';shutil.copytree(self.app.root/'versions/v2',outside/'runtime');os.symlink(outside/'runtime',linked)
        self.app.remove_runtime(linked);self.assertTrue((outside/'runtime/skyrecomp').is_file())
    def test_damaged_crash_leftover_without_manifest_is_still_cleaned(self):
        self.release();self.app.run('update')
        for broken,rid,seq in ((None,'v2',2),(b'',('v4'),4)):
            damaged=self.app.root/'versions'/rid;damaged.mkdir();(damaged/'skyrecomp').write_bytes(b'')
            if broken is not None:(damaged/'installed-manifest.json').write_bytes(broken)
            self.release(rid,seq,{'skyrecomp':b'new','compiler/header.h':b'SDK'});self.app.run('update')
            self.release(f'v{seq+1}',seq+1,{'skyrecomp':b'next','compiler/header.h':b'SDK'});self.app.run('update')
            self.assertEqual([p.name for p in (self.app.root/'versions').iterdir() if p.name.startswith('.')],[])
    def test_damaged_folder_keeps_files_the_launcher_did_not_install(self):
        # The engine's Windows default data root is its exe folder: a save written there must survive repair.
        self.release('v1',1);self.app.run('update');folder=self.app.active_dir()
        (folder/'save/save_0').mkdir(parents=True);(folder/'save/save_0/wiiking2.sav').write_bytes(b'save')
        (folder/'skyrecomp').write_bytes(b'quarantined');self.app.run('update');self.app.verify_entrypoint()
        self.release('v2',2,{'skyrecomp':b'new','compiler/header.h':b'SDK'});self.app.run('update')
        damaged=[p for p in (self.app.root/'versions').iterdir() if p.name.startswith('.damaged-')]
        self.assertEqual(len(damaged),1);self.assertEqual((damaged[0]/'save/save_0/wiiking2.sav').read_bytes(),b'save')
        self.assertFalse((damaged[0]/'skyrecomp').exists())

PREFIX='Skyward Sword Together/'
class WindowsPatches(Fixture):
    """Patch ZIPs built by publish.windows_release, applied by the launcher."""
    platform='windows-x86_64'
    def source(self,name,files):
        path=self.base/name
        with zipfile.ZipFile(path,'w') as z:
            for n,b in files.items():z.writestr(PREFIX+n,b)
        return path
    def publish(self,rid,sequence,files,previous=None):
        out=self.releases/rid;entry,manifest=publish.windows_release(self.source(rid+'-src.zip',files),out,rid,previous=previous)
        feed={'schema':1,'app':m.APP_ID,'release':{'id':rid,'sequence':sequence,'protocol':47,'platforms':{'windows-x86_64':entry}}}
        m.atomic_json(out/'sst-updates.json',feed);self.app.config['feed']=str(out/'sst-updates.json')
        return out/f'sst-manifest-windows-x86_64-{rid}.json',entry
    V1={'skyrecomp.exe':b'exe one','data/big.bin':b'unchanged'*1000,'old.txt':b'removed later'}
    V2={'skyrecomp.exe':b'exe two','data/big.bin':b'unchanged'*1000}
    def test_patch_applies_on_its_exact_base(self):
        v1,_=self.publish('w1',1,self.V1);self.app.run('update');_,entry=self.publish('w2',2,self.V2,previous=v1)
        self.assertEqual(list(entry['patches']),['w1'])
        self.app.run('update');self.assertEqual(self.app.state['active']['id'],'w2')
        self.assertEqual([p.name for p in (self.app.root/'cache').glob('*.zip')],[entry['patches']['w1']['sha256']+'.zip'])
        self.assertFalse((self.app.active_dir()/'old.txt').exists());self.assertEqual((self.app.active_dir()/'data/big.bin').read_bytes(),self.V2['data/big.bin'])
    def test_patch_on_changed_base_falls_back_to_full_package(self):
        v1,_=self.publish('w1',1,self.V1);self.app.run('update');(self.app.active_dir()/'data/big.bin').write_bytes(b'locally changed')
        _,entry=self.publish('w2',2,self.V2,previous=v1);self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'w2');self.assertEqual((self.app.active_dir()/'data/big.bin').read_bytes(),self.V2['data/big.bin'])
        self.assertEqual([p.name for p in (self.app.root/'cache').glob('*.zip')],[entry['sha256']+'.zip'])
    def test_patch_for_another_base_is_never_used(self):
        v1,_=self.publish('w1',1,self.V1);v2,_=self.publish('w2',2,self.V2,previous=v1);self.app.config['feed']=str(self.releases/'w1/sst-updates.json');self.app.run('update')
        _,entry=self.publish('w3',3,{**self.V2,'skyrecomp.exe':b'exe three'},previous=v2)
        self.assertNotIn('w1',entry['patches']);self.app.run('update');self.assertEqual(self.app.state['active']['id'],'w3')
        self.assertEqual([p.name for p in (self.app.root/'cache').glob('*.zip')],[entry['sha256']+'.zip'])
    def test_patch_without_base_files_is_refused_cleanly(self):
        # Direct application on the wrong base (no fallback package available) never activates a mix.
        v1,_=self.publish('w1',1,self.V1);self.app.run('update');(self.app.active_dir()/'data/big.bin').unlink()
        _,entry=self.publish('w2',2,self.V2,previous=v1);feed=json.loads((self.releases/'w2/sst-updates.json').read_text())
        pkg=feed['release']['platforms']['windows-x86_64'];pkg.update(pkg.pop('patches')['w1'],kind='patch');m.atomic_json(self.releases/'w2/sst-updates.json',feed)
        with self.assertRaisesRegex(m.UpdateError,'needs a full package'):self.app.run('update')
        self.assertEqual(self.app.state['active']['id'],'w1');self.assertFalse((self.app.root/'versions/w2').exists());self.assertEqual(self.leftovers(),[])
    def test_publisher_refuses_wrong_previous_manifest(self):
        v1,_=self.publish('w1',1,self.V1)
        linux=json.loads(v1.read_text());linux.update(platform='linux-x86_64',release_id='lx');other=self.base/'linux.json';other.write_text(json.dumps(linux))
        for previous,rid in [(other,'w2'),(v1,'w1b')]:
            if rid=='w1b':data=json.loads(v1.read_text());data['release_id']='w1b';previous=self.base/'same.json';previous.write_text(json.dumps(data))
            with self.subTest(rid=rid),self.assertRaises(m.UpdateError):
                publish.windows_release(self.source('x.zip',self.V2),self.releases/('bad-'+rid),rid,previous=previous)
            self.assertFalse(any((self.releases/('bad-'+rid)).iterdir()))

if __name__=='__main__':unittest.main()
