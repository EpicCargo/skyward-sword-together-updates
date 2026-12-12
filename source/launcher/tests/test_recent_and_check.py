import hashlib,http.client,json,os,sys,tempfile,threading,time,unittest,zipfile
from pathlib import Path
from unittest import mock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m
import sst_online

# Fake sst-network-check programs. Each echoes its argv so the exact invocation can be checked.
PASS=b'''#!/usr/bin/env python3
import json,sys
print('ARGV '+json.dumps(sys.argv[1:]))
print('Checking %s using co-op protocol 47...'%sys.argv[1])
print('PASS: host accepted this mod protocol, room and team. Round trip: 12 ms.')
print('UDP PASS: movement datagrams travel both ways.')
print('Host needs: TCP 7623 (required) and UDP 7623 (optional) forwarded to the hosting PC.')
'''
FAIL=b'''#!/usr/bin/env python3
import sys
print('Checking...',flush=True)
sys.stderr.write('FAIL: connect 203.0.113.5:7623: timed out\\nHint: Check the public IP and the TCP forward.\\n')
sys.exit(1)
'''
SLOW=b'''#!/usr/bin/env python3
import time
print('Checking...',flush=True)
time.sleep(60)
'''

@unittest.skipIf(os.name=='nt','POSIX fake checker scripts')
class NetworkCheck(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.base=Path(self.tmp.name);self.releases=self.base/'releases';self.releases.mkdir()
        self.app=m.Launcher(self.base/'app',target_platform='linux-x86_64');self.app.running_processes=lambda:False
        self.app.config['feed']=str(self.releases/'feed.json');data=self.base/'data';data.mkdir();self.app.config['data_dir']=str(data)
    def tearDown(self):self.tmp.cleanup()
    def install(self,checker=PASS,rid='v1',sequence=1):
        files={'skyrecomp':b'game'}
        if checker is not None:files['sst-network-check']=checker
        manifest={'schema':1,'app':m.APP_ID,'platform':'linux-x86_64','release_id':rid,'entrypoint':'skyrecomp','files':{n:{'sha256':hashlib.sha256(b).hexdigest(),'size':len(b)} for n,b in files.items()}}
        mp=self.releases/(rid+'.json');m.atomic_json(mp,manifest);zp=self.releases/(rid+'.zip')
        with zipfile.ZipFile(zp,'w') as z:
            for n,b in files.items():z.writestr(n,b)
        entry={'url':zp.name,'sha256':m.digest(zp),'size':zp.stat().st_size,'manifest':mp.name,'manifest_sha256':m.digest(mp),'kind':'full'}
        m.atomic_json(self.releases/'feed.json',{'schema':1,'app':m.APP_ID,'release':{'id':rid,'sequence':sequence,'protocol':47,'platforms':{'linux-x86_64':entry}}})
        self.app.run('update')
    def argv(self,result):
        line=next(x for x in result['lines'] if x.startswith('ARGV '));return json.loads(line[5:])

    def test_pass_shows_lines_runs_exact_argv_and_remembers_address(self):
        self.install()
        self.assertEqual((self.app.active_dir()/'sst-network-check').stat().st_mode&0o777,0o755)
        r=self.app.network_check(' 203.0.113.5:7623 ','My Room','Blue')
        self.assertTrue(r['ok']);self.assertFalse(r['timed_out']);self.assertEqual(r['address'],'203.0.113.5:7623')
        self.assertEqual(self.argv(r),['203.0.113.5:7623','My Room','Blue','--udp'])
        self.assertTrue(any(x.startswith('PASS:') for x in r['lines']));self.assertTrue(r['udp'].startswith('UDP PASS'))
        self.assertEqual(self.argv(self.app.network_check('host.example','','')),['host.example:7623','--udp'])
        # A Team without a Room keeps its position: blank Room means public.
        v6=self.app.network_check('[::1]:9000','','Blue');self.assertEqual(self.argv(v6),['[::1]:9000','','Blue','--udp'])
        self.assertTrue(v6['ok']);self.assertIn('reaches only a Node relay listening on IPv6',v6['note'])
        recent=self.app.recent_sessions();self.assertEqual([e['address'] for e in recent],['[::1]:9000','host.example:7623','203.0.113.5:7623'])
        stored=json.loads((self.app.root/'launcher-config.json').read_text())['recent']
        self.assertNotIn('Blue',json.dumps(stored));self.assertNotIn('My Room',json.dumps(stored))

    def test_address_note_flags_lan_vpn_cgnat_loopback_and_ipv6(self):
        note=m.direct_address_note
        for public in ('203.0.113.5:7623','8.8.8.8:7623','172.32.0.1:7623','100.128.0.1:7623','host.example:7623','sst.example:9000'):
            self.assertEqual(note(public),'',public)
        for lan in ('192.168.1.50:7623','10.0.0.2:7623','172.16.4.4:7623','[::ffff:192.168.0.9]:7623'):
            self.assertIn('home network (LAN) address',note(lan),lan)
        self.assertIn('carrier-grade NAT',note('100.64.0.1:7623'));self.assertIn('Tailscale',note('100.127.1.1:7623'))
        self.assertIn('this PC itself',note('127.0.0.1:7623'));self.assertIn('IPv4 only',note('[2001:db8::1]:7623'))
        self.assertIn('IPv4 only',note('[fe80::1%eth0]:7623'));self.assertIn('169.254',note('169.254.2.2:7623'))
        # The note reaches the page result whether or not the check passed.
        self.install(FAIL)
        self.assertIn('home network',self.app.network_check('192.168.1.50')['note'])
        self.assertEqual(self.app.network_check('203.0.113.5')['note'],'')

    def test_fail_reports_reason_and_hint_without_remembering(self):
        self.install(FAIL)
        r=self.app.network_check('203.0.113.5:7623')
        self.assertFalse(r['ok']);self.assertIn('FAIL: connect 203.0.113.5:7623: timed out',r['lines'])
        self.assertEqual(r['hint'],'Check the public IP and the TCP forward.');self.assertEqual(self.app.recent_sessions(),[])

    def test_timeout_kills_checker_and_does_not_hang(self):
        self.install(SLOW);start=time.monotonic()
        r=self.app.network_check('203.0.113.5:7623',timeout=1)
        self.assertLess(time.monotonic()-start,10);self.assertTrue(r['timed_out']);self.assertFalse(r['ok'])
        self.assertTrue(r['lines'][-1].startswith('FAIL: the connection checker did not finish'))
        # The lock is free again for the next test.
        self.assertTrue(self.app._check_lock.acquire(False));self.app._check_lock.release()

    def test_tampered_or_missing_checker_is_refused(self):
        self.install();checker=self.app.active_dir()/'sst-network-check'
        checker.write_bytes(PASS.replace(b'12 ms',b'99 ms'))
        with self.assertRaisesRegex(m.UpdateError,'no verified connection checker'):self.app.network_check('203.0.113.5:7623')
        checker.unlink();checker.symlink_to(self.base/'elsewhere')
        with self.assertRaisesRegex(m.UpdateError,'no verified connection checker'):self.app.network_check('203.0.113.5:7623')
        self.install(None,'v2',2)
        with self.assertRaisesRegex(m.UpdateError,'no verified connection checker'):self.app.network_check('203.0.113.5:7623')

    def test_runs_while_game_runs_but_not_during_an_update(self):
        self.install();self.app.running_processes=lambda:True
        self.assertTrue(self.app.network_check('203.0.113.5:7623')['ok'])
        self.app.status['busy']=True
        with self.assertRaisesRegex(m.UpdateError,'Wait for the current launcher action'):self.app.network_check('203.0.113.5:7623')
        self.app.status['busy']=False
        self.app._check_lock.acquire()
        try:
            with self.assertRaisesRegex(m.UpdateError,'already running'):self.app.network_check('203.0.113.5:7623')
        finally:self.app._check_lock.release()

    def test_invalid_input_never_starts_the_checker(self):
        self.install()
        with mock.patch.object(m.subprocess,'Popen') as popen:
            for address in ['','-x:7623','--udp','host:0','host:70000','host:port','a b:7623','1::2','[::1','[::1]x']:
                with self.subTest(address=address),self.assertRaises(m.UpdateError):self.app.network_check(address)
            for room,team in [('x'*64,''),('','a\nb'),('a\x00','')]:
                with self.subTest(room=room),self.assertRaises(m.UpdateError):self.app.network_check('host:7623',room,team)
            popen.assert_not_called()

class Recent(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.root=Path(self.tmp.name)/'app';self.app=m.Launcher(self.root,target_platform='linux-x86_64')
    def tearDown(self):self.tmp.cleanup()

    def test_keeps_eight_newest_without_duplicates_in_launcher_settings(self):
        for i in range(10):
            with mock.patch.object(m.time,'time',return_value=1000+i):self.app.remember_session('direct',f'10.0.0.{i}:7623')
        with mock.patch.object(m.time,'time',return_value=2000):self.app.remember_session('direct','10.0.0.3:7623')
        recent=self.app.recent_sessions();self.assertEqual(len(recent),8)
        self.assertEqual([e['address'] for e in recent][:3],['10.0.0.3:7623','10.0.0.9:7623','10.0.0.8:7623'])
        self.assertEqual(sum(e['address']=='10.0.0.3:7623' for e in recent),1)
        config=json.loads((self.root/'launcher-config.json').read_text());self.assertEqual(len(config['recent']),8)
        self.assertEqual(m.Launcher(self.root,target_platform='linux-x86_64').recent_sessions()[0]['address'],'10.0.0.3:7623')

    def test_room_age_and_expiry(self):
        now=time.time()
        with mock.patch.object(m.time,'time',return_value=now-7*3600):self.app.remember_session('room','K7QM3X')
        with mock.patch.object(m.time,'time',return_value=now-3600):self.app.remember_session('room','ABC234')
        fresh,old=self.app.recent_sessions()
        self.assertEqual((fresh['code'],fresh['label'],fresh['expired']),('ABC234','Room ABC234',False));self.assertGreaterEqual(fresh['age'],3600)
        self.assertEqual((old['code'],old['expired']),('K7QM3X',True))

    def test_tampered_settings_are_cleaned_and_never_carry_extra_fields(self):
        bad=[{'kind':'room','code':'K7QM3X','time':time.time()+9999,'token':'secret','label':'<b>Bob</b>'},
             {'kind':'room','code':'bad!','time':1},{'kind':'direct','address':'-x','time':1},{'kind':'x','time':1},'junk',
             {'kind':'direct','address':'h:7623','time':'1'},{'kind':'direct','address':'h','time':5,'password':'pw'}]
        m.atomic_json(self.root/'launcher-config.json',{'recent':bad})
        app=m.Launcher(self.root,target_platform='linux-x86_64');recent=app.recent_sessions()
        self.assertEqual([(e['kind'],e.get('code') or e.get('address')) for e in recent],[('room','K7QM3X'),('direct','h:7623')])
        self.assertEqual(recent[0]['label'],'Room K7QM3X');self.assertLessEqual(recent[0]['time'],time.time())
        self.assertNotIn('secret',json.dumps(recent));self.assertNotIn('pw',json.dumps(recent))
        self.assertNotIn('recent',app.snapshot()['config']);self.assertEqual(len(app.snapshot()['recent']),2)

    def test_forget_and_clear(self):
        self.app.remember_session('room','K7QM3X');self.app.remember_session('direct','h:7623')
        left=self.app.forget_session('room:K7QM3X');self.assertEqual([e['id'] for e in left],['direct:h:7623'])
        with self.assertRaises(m.UpdateError):self.app.forget_session('room:K7QM3X')
        self.app.remember_session('room','K7QM3X');self.assertEqual(self.app.forget_session(None),[])
        self.assertEqual(json.loads((self.root/'launcher-config.json').read_text())['recent'],[])

    def test_settings_save_keeps_recent_and_forget_works_while_game_runs(self):
        self.app.remember_session('room','K7QM3X');self.app.running_processes=lambda:False
        self.app.save_config({'setup_jobs':'2'});self.assertEqual(self.app.recent_sessions()[0]['code'],'K7QM3X')
        self.app.running_processes=lambda:True;self.assertEqual(self.app.forget_session('room:K7QM3X'),[])

    def test_successful_join_is_remembered_and_failed_join_is_not(self):
        session=mock.Mock()
        with mock.patch.object(self.app,'running_processes',return_value=False), \
             mock.patch.object(self.app,'verify_entrypoint'), \
             mock.patch.object(self.app,'verify_online_helper'), \
             mock.patch.object(self.app,'active_dir',return_value=self.root), \
             mock.patch.object(self.app,'online_runtime',return_value=mock.Mock(OnlineSession=mock.Mock(return_value=session),sst_online=sst_online)), \
             mock.patch.object(self.app,'play'):
            self.app.online_action('join','abc-234');self.app.close_online()
            # Full-width IME input with a pasted zero-width space is the same room.
            self.app.online_action('join','\uff28\uff2a\uff2b\u200b\uff12\uff13\uff14');self.app.close_online()
            session.join.side_effect=RuntimeError('room not found')
            with self.assertRaises(RuntimeError):self.app.online_action('join','K7QM3X')
            self.app.online_action('host');self.app.close_online()
        self.assertEqual(sorted(e['id'] for e in self.app.recent_sessions()),['room:ABC234','room:HJK234'])

    def test_diagnostics_never_include_recent_sessions(self):
        self.app.remember_session('direct','friend-home.example:7623');self.app.remember_session('room','K7QM3X')
        raw,_=self.app.build_diagnostics()
        with zipfile.ZipFile(__import__('io').BytesIO(raw)) as z:
            for name in z.namelist():
                with self.subTest(member=name):
                    data=z.read(name);self.assertNotIn(b'friend-home',data);self.assertNotIn(b'K7QM3X',data)

    def test_refused_test_does_not_overwrite_launcher_status(self):
        server=m.Server(('127.0.0.1',0),self.app);threading.Thread(target=server.serve_forever,daemon=True).start()
        self.addCleanup(server.server_close);self.addCleanup(server.shutdown)
        self.app.status.update(message='Updating…',error=None)
        port=server.server_port;c=http.client.HTTPConnection('127.0.0.1',port,timeout=10)
        c.request('POST','/api/network-check',json.dumps({'address':'bad address'}),{'Authorization':'Bearer '+server.token,'Content-Type':'application/json'})
        r=c.getresponse();self.assertEqual(r.status,400);r.read();c.close()
        self.assertEqual((self.app.status['message'],self.app.status['error']),('Updating…',None))

class Http(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.app=m.Launcher(Path(self.tmp.name)/'app',target_platform='linux-x86_64')
        self.server=m.Server(('127.0.0.1',0),self.app);threading.Thread(target=self.server.serve_forever,daemon=True).start()
    def tearDown(self):self.server.shutdown();self.server.server_close();self.tmp.cleanup()
    def call(self,path,body,headers=None):
        port=self.server.server_port;h={'Host':f'127.0.0.1:{port}','Authorization':'Bearer '+self.server.token,'Content-Type':'application/json'}
        h.update(headers or {});h={k:v for k,v in h.items() if v is not None}
        c=http.client.HTTPConnection('127.0.0.1',port,timeout=10)
        try:
            c.putrequest('POST','/api/'+path,skip_host=True)
            raw=json.dumps(body).encode()
            for k,v in {**h,'Content-Length':str(len(raw))}.items():c.putheader(k,v)
            c.endheaders(raw);r=c.getresponse();return r.status,json.loads(r.read())
        finally:c.close()

    def test_new_endpoints_require_token_host_and_origin(self):
        self.app.remember_session('room','K7QM3X')
        bad=[{'Authorization':None},{'Authorization':'Bearer wrong'},{'Host':'evil.example'},{'Host':'localhost:%d'%self.server.server_port},{'Origin':'http://evil.example'}]
        for path,body in [('network-check',{'address':'h:7623'}),('recent',{'action':'clear'}),('recent',{'action':'forget','id':'room:K7QM3X'})]:
            for headers in bad:
                with self.subTest(path=path,headers=headers):self.assertEqual(self.call(path,body,headers)[0],403)
        self.assertEqual(len(self.app.recent_sessions()),1)

    def test_recent_endpoint_and_check_errors(self):
        self.app.remember_session('room','K7QM3X');self.app.remember_session('direct','h:7623')
        self.assertEqual(self.call('recent',{'action':'forget'})[0],400)  # no id never clears everything
        self.assertEqual(len(self.app.recent_sessions()),2)
        status,d=self.call('recent',{'action':'forget','id':'room:K7QM3X'});self.assertEqual(status,200);self.assertEqual(len(d['recent']),1)
        status,d=self.call('recent',{'action':'clear'});self.assertEqual((status,d['recent']),(200,[]))
        status,d=self.call('network-check',{'address':5});self.assertEqual(status,400)
        status,d=self.call('network-check',{'address':'h:7623'});self.assertEqual(status,400);self.assertIn('Install an SST release',d['error'])

if __name__=='__main__':unittest.main()
