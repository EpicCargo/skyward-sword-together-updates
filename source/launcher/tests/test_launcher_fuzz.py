"""Seeded fuzz of the launcher's local HTTP API and its config/state parsing.

Default run: fixed seed, a few seconds.  Long run:
    python3 tests/test_launcher_fuzz.py --long [--seconds 300] [--seed N]
SST_FUZZ_SEED / SST_FUZZ_SECONDS do the same through the environment. Every failure message names
the iteration seed, so `SST_FUZZ_SEED=<seed>` replays it.

Invariants: every request is answered (or closed) within a timeout; the server keeps serving; a
rejected request (4xx) changes no config, state or runtime file; no traceback text reaches a client;
the Host/Origin/token checks always apply; damaged launcher files give defaults, never a crash.
No game, network, browser or real folder picker is touched: slow actions are fakes.
"""
import http.client,json,math,os,random,socket,subprocess,sys,tempfile,threading,time,unittest
from pathlib import Path
from unittest import mock
HERE=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(HERE))
import sst_launcher as m

SEED=int(os.environ.get('SST_FUZZ_SEED','20261211'))
SECONDS=float(os.environ.get('SST_FUZZ_SECONDS','0'))  # 0: fixed iteration counts
TIMEOUT=10
GET_PATHS=['/','/api/status','/api/backups','/api/nope','/api/status?x=1','//api/status','/api/../api/status']
POST_PATHS=['/api/config','/api/browse','/api/diagnostics','/api/restore-preview','/api/restore','/api/action','/api/online',
            '/api/network-check','/api/recent','/api/ui','/api/unknown']  # /api/quit only in the auth test: it ends the server
BASES={'/api/config':{'feed':'updates/sst-updates.json','game_dir':'','data_dir':'DATA','setup_jobs':'2','room_service':'https://rooms.example'},
       '/api/browse':{},'/api/diagnostics':{'folder':''},'/api/restore-preview':{'backup':'20260101-120000'},
       '/api/restore':{'backup':'20260101-120000','confirm':True},'/api/action':{'action':'check'},
       '/api/online':{'action':'leave','code':''},'/api/network-check':{'address':'203.0.113.5:7623','room':'r','team':'t'},
       '/api/recent':{'action':'forget','id':'room:K7QM3X'},'/api/ui':{'section':'settings','open':True},'/api/unknown':{}}

def fuzz_iterations(default,share):
    """Fixed count by default; in long mode, as many as fit this test's share of SECONDS."""
    if not SECONDS:
        yield from range(default);return
    end=time.monotonic()+SECONDS*share;i=0
    while time.monotonic()<end:yield i;i+=1

def weird_string(rng):
    pick=rng.randrange(9)
    if pick==0:return ''
    if pick==1:return 'x'*rng.choice([1000,16000,70000])
    if pick==2:return '\0'*rng.randrange(1,5)+'a'
    if pick==3:return ''.join(chr(rng.choice([0x1f600,0x202e,0xfeff,0x7f,0x85,0x2028,0xd800,0xdfff,0xe9])) for _ in range(rng.randrange(1,20)))
    if pick==4:return rng.choice(['../../etc','/','C:\\Windows','~','\\\\host\\share','..','NUL','tcp://[::1]:0','[::1','a:b:c'])
    if pick==5:return rng.choice(['check','update','update-play','play','setup','rollback','host','join','leave','forget','clear','quit'])
    if pick==6:return rng.choice(['http://evil.example/f.json','file:///etc/passwd','https://u:p@h/?q#f','javascript:x','ftp://h'])
    if pick==7:return ''.join(chr(rng.randrange(1,0x3000)) for _ in range(rng.randrange(1,40)))
    return rng.choice(['K7QM3X','203.0.113.5:99999','20260101-120000','1','8','16','NaN','true'])

def weird_value(rng,depth=0):
    pick=rng.randrange(11)
    if pick==0:return None
    if pick==1:return rng.choice([True,False])
    if pick==2:return rng.choice([0,-1,1,2,8,2**63,-2**63,10**300])
    if pick==3:return rng.choice([math.nan,math.inf,-math.inf,1e308,-0.0,2.0])
    if pick in (4,5,6):return weird_string(rng)
    if pick==7 and depth<3:return [weird_value(rng,depth+1) for _ in range(rng.randrange(4))]
    if pick==8 and depth<3:return {weird_string(rng)[:20]:weird_value(rng,depth+1) for _ in range(rng.randrange(4))}
    if pick==9:return nest(rng.randrange(1,60))
    return rng.choice([[],{},'',0])

def nest(n):
    value=1
    for _ in range(n):value=[value]
    return value

def mutate_body(rng,path,data_dir):
    """Raw request body bytes: a mutated JSON object, or something that is not one at all."""
    base=json.loads(json.dumps(BASES[path]).replace('DATA',data_dir.replace('\\','\\\\')))
    kind=rng.randrange(12)
    if kind<=5:
        body=dict(base)
        for _ in range(rng.randrange(1,4)):
            op=rng.randrange(3);keys=list(body) or ['x']
            if op==0:body[rng.choice(keys)]=weird_value(rng)
            elif op==1 and body:body.pop(rng.choice(keys))
            else:body[weird_string(rng)[:30] or 'k']=weird_value(rng)
        raw=json.dumps(body,allow_nan=True).encode('utf-8','surrogatepass')
    elif kind==6:raw=json.dumps(weird_value(rng),allow_nan=True).encode('utf-8','surrogatepass')
    elif kind==7:raw=b'['*rng.choice([500,5000,16000])+b']'*rng.choice([0,1])
    elif kind==8:raw=bytes(rng.randrange(256) for _ in range(rng.randrange(0,300)))
    elif kind==9:raw=b'{"action":"check","action":"bogus"}'  # duplicate keys: last wins in Python
    elif kind==10:raw=rng.choice([b'{"setup_jobs":NaN}',b'{"setup_jobs":Infinity}',b'{"x":-Infinity}',b'{"a":"\\ud800"}',b'\xef\xbb\xbf{}',b'{"a":"\xff\xfe"}',b'{"a":1e99999}',b'{"a":'+b'9'*5000+b'}'])
    else:raw=json.dumps(base).encode()  # the valid body itself
    return raw

def raw_request(port,data,*,timeout=TIMEOUT,shutdown_write=True):
    """Send raw bytes and read the full reply until the server closes (HTTP/1.0 server)."""
    s=socket.create_connection(('127.0.0.1',port),timeout=timeout)
    try:
        with __import__('contextlib').suppress(OSError):
            s.sendall(data)
            if shutdown_write:s.shutdown(socket.SHUT_WR)
        out=b'';end=time.monotonic()+timeout
        while time.monotonic()<end:
            try:chunk=s.recv(65536)
            except ConnectionResetError:break
            if not chunk:return out
            out+=chunk
        raise AssertionError('server did not finish the reply in time')
    finally:s.close()

def parse_reply(raw):
    head,_,body=raw.partition(b'\r\n\r\n')
    line=head.split(b'\r\n',1)[0]
    status=int(line.split()[1]) if line.startswith(b'HTTP/') else 0
    return status,head,body


class FuzzBase(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();base=Path(self.tmp.name)
        self.root=base/'app';self.data=base/'data';self.data.mkdir()
        self.env=mock.patch.dict(os.environ,{'HOME':str(base/'home')});self.env.start()
        (base/'home').mkdir()
        self.root.mkdir();(self.root/'launcher-config.json').write_text(json.dumps({'data_dir':str(self.data)}))
        self.app=m.Launcher(self.root,target_platform='linux-x86_64')
        self.release=threading.Event();self.calls=[]
        def slow(name):
            def run(*a,**k):
                self.calls.append(name);self.app.report(f'fake {name}',50);self.release.wait(5)
                return {'release':{'id':'v1'}} if name=='check' else None
            return run
        self.patches=[mock.patch.object(self.app,n,side_effect=slow(n)) for n in ('check','update','play','rollback')]
        self.patches+=[mock.patch.object(self.app,'check_summary',return_value='fake summary'),
                       mock.patch.object(self.app,'running_processes',return_value=False),
                       mock.patch.object(m,'choose_folder',return_value=''),
                       mock.patch.object(self.app,'save_diagnostics',side_effect=lambda f='',known_secrets=():{'path':str(self.app.diagnostics_folder(f)),'size':0,'files':[]})]
        for p in self.patches:p.start()
        self.release.set()  # actions finish at once unless a test holds them
        self.server=m.Server(('127.0.0.1',0),self.app);self.port=self.server.server_port
        self.thread=threading.Thread(target=self.server.serve_forever,kwargs={'poll_interval':.02},daemon=True);self.thread.start()
    def tearDown(self):
        self.release.set();self.server.shutdown();self.server.server_close()
        for p in reversed(self.patches):p.stop()
        self.env.stop();self.tmp.cleanup()

    def headers(self,**over):
        h={'Host':f'127.0.0.1:{self.port}','Authorization':'Bearer '+self.server.token,'Content-Type':'application/json'}
        h.update(over);return {k:v for k,v in h.items() if v is not None}

    def request(self,method,path,body=b'',headers=None,content_length=True):
        h=self.headers() if headers is None else headers
        lines=[f'{method} {path} HTTP/1.1'.encode('latin-1')]
        items=list(h.items()) if isinstance(h,dict) else list(h)
        if content_length and method=='POST':items.append(('Content-Length',str(len(body))))
        for k,v in items:lines.append(k.encode('latin-1')+b': '+(v if isinstance(v,bytes) else v.encode('latin-1')))
        return parse_reply(raw_request(self.port,b'\r\n'.join(lines)+b'\r\n\r\n'+body))

    def persisted(self):
        files={}
        for name in ('launcher-config.json','launcher-state.json'):
            p=self.root/name;files[name]=p.read_bytes() if p.exists() else None
        listing=sorted(str(p.relative_to(self.root)) for p in self.root.rglob('*') if p.name not in {'launcher.log','launcher.log.1','operation.lock'})
        return files,listing,json.dumps(self.app.config,sort_keys=True,default=str),json.dumps(self.app.state,sort_keys=True,default=str)

    def idle(self):
        self.release.set();end=time.monotonic()+TIMEOUT
        while time.monotonic()<end:
            if not self.app.status['busy'] and not self.app.operation.locked():return
            time.sleep(.005)
        self.fail('launcher stayed busy')

    def check_reply(self,status,head,body,where):
        self.assertTrue(status,f'{where}: no HTTP reply')
        self.assertNotEqual(status,500,f'{where}: unexpected internal error')
        for marker in (b'Traceback',b'File "',b'sst_launcher.py'):self.assertNotIn(marker,body,where)
        if b'application/json' in head:
            json.loads(body,parse_constant=lambda c:self.fail(f'{where}: non-standard JSON constant {c}'))

    def alive(self,where):
        status,_,body=self.request('GET','/api/status')
        self.assertEqual(status,200,where);json.loads(body)


class JsonFuzz(FuzzBase):
    def test_mutated_json_every_endpoint(self):
        for i in fuzz_iterations(700,.5):
            rng=random.Random(SEED*1000003+i);where=f'seed={SEED} iter={i}'
            self.idle();before=self.persisted()
            if rng.random()<.15:
                path=rng.choice(GET_PATHS);status,head,body=self.request('GET',path)
            else:
                path=rng.choice(POST_PATHS);raw=mutate_body(rng,path,str(self.data))
                status,head,body=self.request('POST',path,raw)
                where+=f' {path} body={raw[:120]!r}'
            self.check_reply(status,head,body,where)
            if status>=400:
                self.idle();self.assertEqual(self.persisted(),before,f'{where}: rejected request changed state')
            if i%50==0:self.alive(where)
        self.idle();self.alive('end')

    def test_rejected_request_leaves_files_and_config(self):
        self.request('POST','/api/config',json.dumps({'data_dir':str(self.data),'setup_jobs':2}).encode())
        before=self.persisted()
        for raw in [b'{"setup_jobs":NaN}',b'{"feed":"ftp://x"}',b'{"data_dir":"'+str(self.root/'versions').encode()+b'"}',b'{"room_service":"http://evil.example"}',
                    b'{"feed":"ok","setup_jobs":3}',b'{"game_dir":"a\\u0000b"}',b'[]',b'"x"']:
            status,head,body=self.request('POST','/api/config',raw)
            self.check_reply(status,head,body,raw);self.assertEqual(status,400,raw);self.assertEqual(self.persisted(),before,raw)

    def test_deeply_nested_body_is_a_clean_400(self):
        # Regression: json.loads raised RecursionError, which escaped the handler; the client got no reply.
        for path in POST_PATHS:
            status,head,body=self.request('POST',path,b'['*16000)
            self.assertEqual(status,400,path);self.check_reply(status,head,body,path)
        self.alive('after nesting')


class HeaderFuzz(FuzzBase):
    def test_header_and_framing_mutations(self):
        good=self.headers();body=json.dumps({'action':'clear'}).encode()
        for i in fuzz_iterations(250,.3):
            rng=random.Random(SEED*7919+i);where=f'seed={SEED} iter={i}'
            items=list(good.items());cl=str(len(body));extra=[];payload=body;use_cl=True
            kind=rng.randrange(10)
            if kind==0:items.pop(rng.randrange(len(items)))
            elif kind==1:extra=[rng.choice(items)]*rng.randrange(2,4)
            elif kind==2:extra=[('X-Big','a'*rng.choice([8000,70000]))]
            elif kind==3:extra=[(f'X-{n}','v') for n in range(rng.choice([50,120]))]
            elif kind==4:cl=rng.choice(['abc','-1','1e3','',' 5','99999999999999999999','16385','0x10','4_0','\u0661'.encode().decode('latin-1')])
            elif kind==5:cl=str(len(body)+rng.randrange(1,40))  # promises more than it sends: closed by us
            elif kind==6:use_cl=False;extra=[('Transfer-Encoding','chunked')];payload=b'%x\r\n'%len(body)+body+b'\r\n0\r\n\r\n'
            elif kind==7:extra=[('Content-Length','0')]
            elif kind==8:items=[(k,v.encode('latin-1')+bytes([rng.randrange(128,256)])) if k=='Authorization' else (k,v) for k,v in items]
            else:items=[(k.upper() if rng.random()<.5 else k.lower(),v) for k,v in items]
            lines=[b'POST /api/recent HTTP/1.1']+[k.encode('latin-1')+b': '+(v if isinstance(v,bytes) else v.encode('latin-1')) for k,v in items+extra]
            if use_cl:lines.append(b'Content-Length: '+cl.encode('latin-1'))
            self.idle();before=self.persisted()
            status,head,reply=parse_reply(raw_request(self.port,b'\r\n'.join(lines)+b'\r\n\r\n'+payload))
            where+=f' kind={kind}'
            if status:self.check_reply(status,head,reply,where)
            if status!=200:self.idle();self.assertEqual(self.persisted(),before,where)
            if kind==8:self.assertEqual(status,403,where)
            if i%25==0:self.alive(where)
        self.alive('end')

    def test_garbage_request_lines(self):
        rng=random.Random(SEED)
        for raw in [b'',b'\r\n\r\n',b'GET\r\n\r\n',b'GET / HTTP/9.9\r\n\r\n',b'BREW /api/status HTTP/1.1\r\nHost: x\r\n\r\n',
                    b'GET /'+b'a'*70000+b' HTTP/1.1\r\n\r\n',b'\x16\x03\x01\x02\x00\x01\x00\x01\xfc\x03\x03',
                    b'GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n Folded: x\r\n\r\n'%self.port,
                    bytes(rng.randrange(256) for _ in range(500))]:
            status,head,body=parse_reply(raw_request(self.port,raw))
            self.assertNotEqual(status,200,raw[:40]);self.assertNotIn(b'Traceback',body)
        self.alive('garbage')

    def test_non_ascii_authorization_is_403_not_a_dropped_connection(self):
        # Regression: hmac.compare_digest raised TypeError on non-ASCII str, so GETs dropped the connection.
        for value in [b'Bearer \xff',('Bearer '+self.server.token).encode()+b'\xe9',b'\xc3\xa9']:
            for method,path in [('GET','/api/status'),('POST','/api/config')]:
                status,head,body=self.request(method,path,b'{}',headers=[*self.headers(Authorization=None).items(),('Authorization',value)])
                self.assertEqual(status,403,(method,value));self.check_reply(status,head,body,value)

    def test_duplicate_auth_headers_are_refused(self):
        good=self.headers()
        for name,evil in [('Host','evil.example'),('Origin','http://evil.example'),('Authorization','Bearer x')]:
            for order in (0,1):
                pairs=[(name,good.get(name,f'http://127.0.0.1:{self.port}')),(name,evil)]
                if order:pairs.reverse()
                h=[(k,v) for k,v in good.items() if k!=name]+pairs
                status,_,_=self.request('POST','/api/recent',json.dumps({'action':'clear'}).encode(),headers=h)
                self.assertEqual(status,403,(name,order))

    def test_slow_and_stalled_bodies(self):
        # A trickled body still works; a stalled one is dropped after the handler timeout and
        # never blocks other requests.
        body=json.dumps({'action':'clear'}).encode();h=self.headers()
        s=socket.create_connection(('127.0.0.1',self.port),timeout=TIMEOUT)
        s.sendall(b'POST /api/recent HTTP/1.1\r\n'+b''.join(f'{k}: {v}\r\n'.encode() for k,v in h.items())+f'Content-Length: {len(body)}\r\n\r\n'.encode())
        for b in body:s.sendall(bytes([b]));time.sleep(.01)
        reply=b''
        while chunk:=s.recv(65536):reply+=chunk
        s.close();self.assertEqual(parse_reply(reply)[0],200)
        with mock.patch.object(m.Handler,'timeout',1):
            stalled=[]
            for prefix in [b'POST /api/recent HTTP/1.1\r\n'+b''.join(f'{k}: {v}\r\n'.encode() for k,v in h.items())+b'Content-Length: 200\r\n\r\n{"a',
                           b'GET /api/sta',b'']:
                c=socket.create_connection(('127.0.0.1',self.port),timeout=TIMEOUT)
                if prefix:c.sendall(prefix)
                stalled.append(c)
            self.alive('while stalled')
            start=time.monotonic()
            for c in stalled:
                with c:
                    try:
                        while c.recv(65536):pass
                    except ConnectionResetError:pass
            self.assertLess(time.monotonic()-start,6,'stalled connections were not dropped')
        self.alive('after stall')


class AuthFuzz(FuzzBase):
    def test_wrong_token_host_origin_never_reach_endpoints(self):
        port=self.port;token=self.server.token
        tokens=[None,'','Bearer','Bearer ','Bearer '+token[:-1],'Bearer '+token+'x','bearer '+token,'Bearer  '+token,'Basic '+token,token,'Bearer '+token.upper()]
        hosts=[None,'',f'localhost:{port}','127.0.0.1',f'127.0.0.1:{port+1}',f'127.0.0.1.:{port}','evil.example',f'[::1]:{port}',f'127.0.0.1:{port} ',f'127.0.0.1:0{port}']
        origins=['http://evil.example',f'http://localhost:{port}',f'https://127.0.0.1:{port}','null',f'http://127.0.0.1:{port}/',f'http://127.0.0.1:{port+1}']
        rng=random.Random(SEED)
        cases=[]
        for t in tokens:cases.append({'Authorization':t})
        for h in hosts:cases.append({'Host':h})
        for o in origins:cases.append({'Origin':o})
        def random_cases():  # generated one at a time: long mode must not build a huge list
            for _ in fuzz_iterations(40,.2):
                yield {'Authorization':rng.choice(tokens),'Host':rng.choice(hosts+[f'127.0.0.1:{port}']),'Origin':rng.choice(origins+[None])}
        before=self.persisted();calls=len(self.calls)
        for over in __import__('itertools').chain(cases,random_cases()):
            for path in GET_PATHS[1:3]:
                status,head,body=self.request('GET',path,headers=self.headers(**over))
                self.assertEqual(status,403,(path,over));self.check_reply(status,head,body,over)
            for path in POST_PATHS+['/api/quit']:
                raw=json.dumps(BASES.get(path,{})).replace('DATA',str(self.data)).encode()
                status,head,body=self.request('POST',path,raw,headers=self.headers(**over))
                self.assertEqual(status,403,(path,over));self.check_reply(status,head,body,over)
        self.idle();self.assertEqual(self.persisted(),before);self.assertEqual(len(self.calls),calls)
        self.assertEqual(self.app.status['error'],None);self.assertFalse(self.app._closing)
        status,_,_=self.request('GET','/',headers=self.headers(Host='evil.example'));self.assertEqual(status,403)
        self.alive('auth')


class Concurrency(FuzzBase):
    def test_requests_during_a_long_action(self):
        self.release.clear()
        status,_,_=self.request('POST','/api/action',b'{"action":"update"}');self.assertEqual(status,202)
        end=time.monotonic()+TIMEOUT
        while not self.calls and time.monotonic()<end:time.sleep(.005)
        self.assertTrue(self.app.status['busy'])
        before=self.persisted();results=[];errors=[]
        def worker(n):
            rng=random.Random(SEED+n)
            for _ in range(12):
                path=rng.choice([p for p in POST_PATHS if p not in ('/api/browse','/api/ui')]+['GET'])
                try:
                    if path=='GET':results.append(('GET',)+self.request('GET','/api/status')[:1])
                    else:
                        raw=json.dumps(BASES[path]).replace('DATA',str(self.data)).encode()
                        st,head,body=self.request('POST',path,raw);self.check_reply(st,head,body,path);results.append((path,st))
                except Exception as exc:errors.append(repr(exc))
        threads=[threading.Thread(target=worker,args=(n,)) for n in range(8)]
        for t in threads:t.start()
        for t in threads:t.join(TIMEOUT*3)
        self.assertFalse(any(t.is_alive() for t in threads),'a request hung during a long action')
        self.assertEqual(errors,[])
        self.assertTrue(self.app.status['busy']);self.assertEqual(self.calls,['update'],'a second action started')
        self.assertEqual(self.persisted(),before)
        status,_,body=self.request('POST','/api/ui',b'{"section":"settings","open":true}')  # allowed while busy
        self.assertEqual((status,json.loads(body)['ui_open']['settings']),(200,True))
        for path,st in results:
            if path=='/api/config':self.assertEqual(st,400)  # settings stay locked while busy
            if path=='GET':self.assertEqual(st,200)
        self.release.set();self.idle()
        self.assertIn('fake update',self.app.status['message'])
        self.alive('after action')


CONFIG_BLOBS=[b'',b'\x00\xff\xfe',b'{',b'{"feed":',b'null',b'[]',b'"text"',b'123',b'NaN',b'['*100000,b'{"a":'*50000,b'\xef\xbb\xbf{}',
              b'{"feed":5,"fallback_feed":[],"game_dir":null,"data_dir":{"x":1},"room_service":false,"setup_jobs":"many"}',
              b'{"setup_jobs":NaN,"recent":[{"kind":"room","code":"K7QM3X","time":NaN},{"kind":"direct","address":"1.2.3.4","time":Infinity},{"kind":"room","code":"ABC234","time":-Infinity},5,null]}',
              b'{"recent":{"kind":"room"},"data_dir":"a\\u0000b","feed":"'+b'x'*5000+b'"}',
              b'{"extra":NaN,"data_dir":"/tmp/sst-fuzz-ok"}',b'{"ui_open":{"settings":NaN,"recent-box":true,"bogus":true}}',b'{"ui_open":[1,2]}',b'{"recent":[{"kind":"direct","address":"'+b'a'*100000+b'","time":5}]}']
STATE_BLOBS=[b'',b'{',b'null',b'[]',b'7',b'{"active":"v1"}',b'{"active":{"id":5}}',b'{"active":{"id":"../../etc"}}',b'{"active":[],"previous":{}}',
             b'{"active":{"id":"v1"},"previous":"x"}',b'['*100000,b'{"active":{"id":"v1","sequence":"x"}}',b'{"active":{"id":"v1","sequence":NaN,"protocol":Infinity}}']
MANIFEST_BLOBS=[b'',b'{',b'null',b'[]',b'[1]',b'"x"',b'{"files":[]}',b'{"schema":1,"app":"skyward-sword-together","files":{"../x":{"sha256":"0","size":-1}},"entrypoint":5}',
                b'{"files":{"sst-network-check":"x"}}',b'{"files":{"sst-network-check":{"size":"1","sha256":null}}}',b'['*100000]


class StartupCorruption(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.root=Path(self.tmp.name)/'app';self.root.mkdir()
        self.env=mock.patch.dict(os.environ,{'HOME':self.tmp.name});self.env.start()
    def tearDown(self):self.env.stop();self.tmp.cleanup()

    def launcher(self):
        app=m.Launcher(self.root,target_platform='linux-x86_64')
        snap=app.snapshot();json.loads(json.dumps(snap,allow_nan=False))  # the page must be able to parse it
        for key in ('feed','fallback_feed','game_dir','data_dir','room_service'):self.assertIsInstance(app.config[key],str,key)
        self.assertIn(app.config['setup_jobs'],(1,2,4,8))
        self.assertTrue(all(type(v) is bool for v in snap['ui_open'].values()),snap['ui_open'])
        for key in ('active','previous'):
            value=app.state.get(key);self.assertTrue(value is None or isinstance(value,dict) and isinstance(value.get('id'),str),key)
        return app

    def test_damaged_config_gives_defaults(self):
        for blob in CONFIG_BLOBS:
            with self.subTest(blob=blob[:60]):
                (self.root/'launcher-config.json').write_bytes(blob)
                app=self.launcher()
                with mock.patch.object(app,'running_processes',return_value=False):
                    try:app.list_backups()
                    except (m.UpdateError,OSError):pass
                    app.save_config({'setup_jobs':2})  # saving repairs the file
                self.assertEqual(json.loads((self.root/'launcher-config.json').read_text())['setup_jobs'],2)

    def test_damaged_state_is_kept_aside_and_launcher_starts_fresh(self):
        for blob in STATE_BLOBS:
            with self.subTest(blob=blob[:60]):
                (self.root/'launcher-state.json').write_bytes(blob)
                app=self.launcher()
                self.assertEqual(app.state,{'active':None,'previous':None})
                kept=[p for p in self.root.iterdir() if p.name.startswith('launcher-state.json.damaged')]
                self.assertEqual([p.read_bytes() for p in kept],[blob])
                with mock.patch.object(app,'running_processes',return_value=False),mock.patch.object(app,'update') as update:
                    for action in ('rollback','play'):  # nothing installed: a plain refusal, no crash
                        with self.assertRaises(m.UpdateError,msg=action):app.run(action)
                        self.assertFalse(app.status['busy'])
                    app.run('update');update.assert_called_once()  # Update & Play is not blocked
                    app.build_diagnostics()
                for p in kept:p.unlink()

    def test_damaged_installed_manifest(self):
        (self.root/'launcher-state.json').write_text(json.dumps({'active':{'id':'v1','sequence':1,'protocol':1},'previous':None}))
        folder=self.root/'versions'/'v1';folder.mkdir(parents=True);(folder/'sst-network-check').write_bytes(b'#!/bin/sh\n')
        for blob in MANIFEST_BLOBS:
            with self.subTest(blob=blob[:60]):
                (folder/'installed-manifest.json').write_bytes(blob);app=self.launcher()
                with mock.patch.object(app,'running_processes',return_value=False):
                    self.assertFalse(app.installed_ok())
                    for call in (lambda:app.network_check('203.0.113.5'),lambda:app.run('play'),app.verify_entrypoint,lambda:app.online_action('host')):
                        with self.assertRaises(m.UpdateError):call()
                    app.build_diagnostics();app.guard_candidates();app.save_diagnostics(self.tmp.name)
                    m.Launcher.remove_runtime(folder)
                    self.assertTrue((folder/'sst-network-check').exists())

    def test_damaged_session_file_still_starts_the_server(self):
        # Regression: a damaged launcher-session.json raised out of main() before the server started.
        (self.root/'launcher-config.json').write_text(json.dumps({'data_dir':str(Path(self.tmp.name)/'d')}))
        for blob in [b'{',b'[]',b'"x"',b'{"url":5}',b'{"url":"http://127.0.0.1:99999/#token=a"}',b'{"url":"http://127.0.0.1:1/#token=\\u00e9"}',b'['*100000]:
            with self.subTest(blob=blob[:40]):
                (self.root/'launcher-session.json').write_bytes(blob)
                proc=subprocess.Popen([sys.executable,'-I',str(HERE/'sst_launcher.py'),'--app-dir',str(self.root),'--no-browser'],
                                      stdout=subprocess.PIPE,stderr=subprocess.PIPE,env={**os.environ,'HOME':self.tmp.name})
                try:
                    line=proc.stdout.readline().decode().strip()
                    self.assertTrue(line.startswith('http://127.0.0.1:'),(line,proc.stderr.read() if proc.poll() is not None else ''))
                    port=int(line.split(':')[2].split('/')[0]);token=line.split('token=')[1]
                    c=http.client.HTTPConnection('127.0.0.1',port,timeout=TIMEOUT)
                    c.request('GET','/api/status',headers={'Authorization':'Bearer '+token});r=c.getresponse()
                    self.assertEqual(r.status,200);json.loads(r.read());c.close()
                finally:
                    proc.kill();proc.wait(TIMEOUT);proc.stdout.close();proc.stderr.close()


class Unexpected(FuzzBase):
    def test_unexpected_exception_is_a_500_without_traceback(self):
        with mock.patch.object(self.app,'snapshot',side_effect=KeyError('secret detail')):
            status,head,body=self.request('GET','/api/status')
        self.assertEqual(status,500)
        for marker in (b'Traceback',b'KeyError',b'secret detail'):self.assertNotIn(marker,body)
        self.alive('after 500')
        with mock.patch.object(self.app,'save_config',side_effect=TypeError('secret detail')):
            status,head,body=self.request('POST','/api/config',b'{}')
        self.assertEqual(status,500);self.assertNotIn(b'secret detail',body)
        self.assertNotIn('secret detail',str(self.app.status));self.alive('after POST 500')

    def test_quit_with_a_bad_body_is_a_400_and_keeps_serving(self):
        for raw in (b'[]',b'['*16000,b'\xff',b'"x"'):
            status,head,body=self.request('POST','/api/quit',raw)
            self.assertEqual(status,400,raw[:10]);self.check_reply(status,head,body,raw[:10])
        self.assertFalse(self.app._closing);self.alive('after bad quit')

    def test_unhashable_action_is_a_400(self):
        # Regression: `[] in {...}` raised TypeError for /api/action and /api/online; the client got no reply.
        for path in ('/api/action','/api/online'):
            for action in ([],{},[1]):
                status,head,body=self.request('POST',path,json.dumps({'action':action}).encode())
                self.assertEqual(status,400,(path,action));self.check_reply(status,head,body,path)
        self.assertEqual(self.calls,[])

    def test_rejected_request_keeps_a_running_actions_progress(self):
        # Regression: a refused request overwrote the busy action's status line and left a stale error after it.
        self.release.clear()
        self.assertEqual(self.request('POST','/api/action',b'{"action":"update"}')[0],202)
        end=time.monotonic()+TIMEOUT
        while not self.calls and time.monotonic()<end:time.sleep(.005)
        self.assertEqual(self.request('POST','/api/config',b'{"setup_jobs":3}')[0],400)
        self.assertEqual((self.app.status['message'],self.app.status['error']),('fake update',None))
        self.idle()


if __name__=='__main__':
    import argparse
    p=argparse.ArgumentParser();p.add_argument('--long',action='store_true');p.add_argument('--seconds',type=float,default=300);p.add_argument('--seed',type=int)
    args,rest=p.parse_known_args()
    if args.seed is not None:SEED=args.seed
    if args.long:SECONDS=args.seconds
    print(f'fuzz seed={SEED} seconds={SECONDS or "default"}',file=sys.stderr)
    unittest.main(argv=[sys.argv[0]]+rest)
