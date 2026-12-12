"""Feed numbers that JSON cannot carry, and a damaged launcher-state.json, must never wedge the launcher."""
import http.client,json,os,sys,tempfile,threading,unittest
from pathlib import Path
from unittest import mock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m

def strict(raw):
    def bad(c):raise ValueError(f'non-standard JSON constant {c}')
    return json.loads(raw,parse_constant=bad)


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.base=Path(self.tmp.name);self.root=self.base/'app';self.root.mkdir()
        self.env=mock.patch.dict(os.environ,{'HOME':str(self.base)});self.env.start()
        self.servers=[]
    def tearDown(self):
        for s in self.servers:s.shutdown();s.server_close()
        self.env.stop();self.tmp.cleanup()
    def status_reply(self,app):
        server=m.Server(('127.0.0.1',0),app);self.servers.append(server)
        threading.Thread(target=server.serve_forever,kwargs={'poll_interval':.02},daemon=True).start()
        c=http.client.HTTPConnection('127.0.0.1',server.server_port,timeout=10)
        c.request('GET','/api/status',headers={'Host':f'127.0.0.1:{server.server_port}','Authorization':'Bearer '+server.token})
        r=c.getresponse();body=r.read();c.close();return r.status,body


class NonFiniteFeed(Base):
    def app(self):
        app=m.Launcher(self.root,target_platform='linux-x86_64');app.running_processes=lambda:False
        app.config['feed']=str(self.base/'feed.json');return app

    def test_feed_with_non_finite_number_is_rejected_and_status_stays_valid(self):
        for spelling in (b'NaN',b'Infinity',b'-Infinity',b'1e99999',b'-1e99999'):
            with self.subTest(spelling=spelling):
                (self.base/'feed.json').write_bytes(b'{"schema":1,"app":"'+m.APP_ID.encode()+b'","release":{"id":"v2","sequence":2,"protocol":47,"size":'+spelling+b'}}')
                app=self.app()
                with self.assertRaises(m.UpdateError):app.run('check')
                self.assertIsNone(app.feed)
                self.assertIn('valid SST update list',app.status['error'])
                status,body=self.status_reply(app);self.assertEqual(status,200);strict(body)

    def test_deeply_nested_feed_value_keeps_status_working(self):
        deep=b'['*3000+b']'*3000
        (self.base/'feed.json').write_bytes(b'{"schema":1,"app":"'+m.APP_ID.encode()+b'","release":{"id":"v2","sequence":2,"protocol":47,"x":'+deep+b'}}')
        app=self.app()
        with mock.patch.object(app,'check_summary',return_value='ok'):app.run('check')
        status,body=self.status_reply(app);self.assertEqual(status,200);strict(body)

    def test_status_never_emits_non_finite_numbers(self):
        app=self.app();app.feed={'release':{'id':'v2','x':float('nan'),'y':[float('inf'),{'z':-float('inf')}]}}
        status,body=self.status_reply(app);self.assertEqual(status,200)
        latest=strict(body)['latest'];self.assertEqual((latest['x'],latest['y']),(None,[None,{'z':None}]))


class DamagedState(Base):
    BAD=b'{"active":{"id":"v1","sequence":"x"}}'

    def kept(self):
        return [p for p in self.root.iterdir() if p.name.startswith('launcher-state.json.damaged')]

    def test_damaged_state_at_startup_is_moved_aside_and_actions_work(self):
        (self.root/'launcher-state.json').write_bytes(self.BAD)
        app=m.Launcher(self.root,target_platform='linux-x86_64')
        self.assertEqual(app.state,{'active':None,'previous':None})
        self.assertFalse((self.root/'launcher-state.json').exists())
        kept=self.kept();self.assertEqual(len(kept),1);self.assertEqual(kept[0].read_bytes(),self.BAD)
        self.assertIn(kept[0].name,app.status['message']);self.assertEqual(app.status['message'].count('installed-version record'),1)
        with mock.patch.object(app,'running_processes',return_value=False),mock.patch.object(app,'check',return_value={'release':{'id':'v1'}}) as check,\
             mock.patch.object(app,'check_summary',return_value='ok'):
            app.run('check')
        check.assert_called_once();self.assertIsNone(app.status['error'])

    def test_state_damaged_while_running_recovers_on_next_action(self):
        app=m.Launcher(self.root,target_platform='linux-x86_64')
        (self.root/'launcher-state.json').write_bytes(b'[')
        with mock.patch.object(app,'running_processes',return_value=False),mock.patch.object(app,'update') as update:
            app.run('update')
        update.assert_called_once();self.assertEqual(app.state,{'active':None,'previous':None})
        kept=self.kept();self.assertEqual(len(kept),1);self.assertEqual(kept[0].read_bytes(),b'[')
        self.assertIn(kept[0].name,app.status['error'])

    def test_failed_action_after_recovery_still_says_why(self):
        app=m.Launcher(self.root,target_platform='linux-x86_64')
        (self.root/'launcher-state.json').write_bytes(b'[')
        with mock.patch.object(app,'running_processes',return_value=False),self.assertRaises(m.UpdateError):app.run('play')
        self.assertIn('installed-version record',app.status['error']);self.assertIn('Install an SST release first',app.status['error'])

    def test_record_that_cannot_be_renamed_is_copied_once(self):
        (self.root/'launcher-state.json').write_bytes(b'[')
        with mock.patch.object(m.os,'rename',side_effect=PermissionError(1,'locked')):
            app=m.Launcher(self.root,target_platform='linux-x86_64')
            with mock.patch.object(app,'running_processes',return_value=False),mock.patch.object(app,'update'):
                app.run('update');app.run('update')
        self.assertEqual([p.read_bytes() for p in self.kept()],[b'['])
        self.assertIsNone(app.status['error'])

    def test_two_damaged_files_are_both_kept(self):
        for blob in (b'[',b'7'):
            (self.root/'launcher-state.json').write_bytes(blob);m.Launcher(self.root,target_platform='linux-x86_64')
        self.assertEqual(sorted(p.read_bytes() for p in self.kept()),[b'7',b'['])

    def test_unreadable_state_is_not_moved_aside(self):
        good={'active':{'id':'v1','sequence':1,'protocol':47},'previous':None}
        (self.root/'launcher-state.json').write_text(json.dumps(good))
        real=Path.read_text
        def locked(path,*a,**k):
            if path.name=='launcher-state.json':raise PermissionError(13,'locked')
            return real(path,*a,**k)
        with mock.patch.object(Path,'read_text',locked):
            app=m.Launcher(self.root,target_platform='linux-x86_64')
            with mock.patch.object(app,'running_processes',return_value=False),mock.patch.object(app,'update') as update:
                with self.assertRaises(m.UpdateError):app.run('update')
            update.assert_not_called()
        self.assertEqual(json.loads((self.root/'launcher-state.json').read_text()),good);self.assertEqual(self.kept(),[])


if __name__=='__main__':unittest.main()
