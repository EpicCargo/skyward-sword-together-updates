"""The launcher web page: structure, labels and accessibility checks on the served HTML, and its
script run under Node against a stub DOM and a stub fetch (no browser)."""
import html.parser,http.client,json,re,shutil,subprocess,sys,tempfile,threading,unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import sst_launcher as m

VOID={'area','base','br','col','embed','hr','img','input','link','meta','source','track','wbr'}

class Tree(html.parser.HTMLParser):
    """Flat element list with parent links and own text; enough for label/order/handler checks."""
    def __init__(self):
        super().__init__(convert_charrefs=True);self.nodes=[];self.stack=[];self.script=''
    def handle_starttag(self,tag,attrs):
        node={'i':len(self.nodes),'tag':tag,'attrs':dict(attrs),'raw':attrs,'parent':self.stack[-1] if self.stack else None,'text':''}
        self.nodes.append(node)
        if tag not in VOID:self.stack.append(node['i'])
    def handle_endtag(self,tag):
        for k in range(len(self.stack)-1,-1,-1):
            if self.nodes[self.stack[k]]['tag']==tag:del self.stack[k:];break
    def handle_data(self,data):
        if self.stack and self.nodes[self.stack[-1]]['tag']=='script':self.script+=data
        for i in self.stack:self.nodes[i]['text']+=data
    def ancestors(self,node):
        while node['parent'] is not None:
            node=self.nodes[node['parent']];yield node

def parse(page):
    t=Tree();t.feed(page);t.close();return t

def serve_page():
    tmp=tempfile.TemporaryDirectory();app=m.Launcher(Path(tmp.name)/'app',target_platform='linux-x86_64')
    server=m.Server(('127.0.0.1',0),app);threading.Thread(target=server.serve_forever,daemon=True).start()
    try:
        c=http.client.HTTPConnection('127.0.0.1',server.server_port,timeout=10)
        c.putrequest('GET','/',skip_host=True);c.putheader('Host',f'127.0.0.1:{server.server_port}');c.endheaders()
        r=c.getresponse();body=r.read().decode('utf-8');headers=dict(r.getheaders());c.close()
        return r.status,headers,body
    finally:server.shutdown();server.server_close();tmp.cleanup()

class ServedHtml(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.status,cls.headers,cls.page=serve_page();cls.t=parse(cls.page)
    def by_id(self,i):
        found=[n for n in self.t.nodes if n['attrs'].get('id')==i];self.assertEqual(len(found),1,i);return found[0]

    def test_served_as_html_without_auth_and_matches_ui(self):
        self.assertEqual(self.status,200);self.assertTrue(self.headers['Content-Type'].startswith('text/html'))
        self.assertEqual(self.page,m.UI);self.assertEqual(self.headers.get('X-Frame-Options'),'DENY')

    def test_ids_are_unique(self):
        ids=[n['attrs']['id'] for n in self.t.nodes if 'id' in n['attrs']]
        self.assertEqual(len(ids),len(set(ids)))

    def test_every_input_has_a_label(self):
        labels={n['attrs'].get('for') for n in self.t.nodes if n['tag']=='label'}
        controls=[n for n in self.t.nodes if n['tag'] in {'input','select','textarea'}]
        self.assertGreaterEqual(len(controls),10)
        for n in controls:
            with self.subTest(id=n['attrs'].get('id')):
                i=n['attrs'].get('id');self.assertTrue(i)
                self.assertIn(i,labels,'needs a visible <label for=...>')
                label=next(x for x in self.t.nodes if x['tag']=='label' and x['attrs'].get('for')==i)
                self.assertTrue(label['text'].strip())

    def test_buttons_have_names(self):
        for n in self.t.nodes:
            if n['tag']=='button':
                with self.subTest(button=n['attrs']):self.assertTrue(n['text'].strip() or n['attrs'].get('aria-label'))

    def test_primary_actions_come_first_and_outside_collapsed_sections(self):
        wanted={('data-action','update-play'):'Update & Play',('data-action','play'):'Play without updating',
                ('data-online','host'):'Host & Play',('data-online','join'):'Join & Play'}
        first_details=min(n['i'] for n in self.t.nodes if n['tag']=='details')
        for (attr,value),text in wanted.items():
            with self.subTest(text=text):
                found=[n for n in self.t.nodes if n['tag']=='button' and n['attrs'].get(attr)==value]
                self.assertEqual(len(found),1);b=found[0]
                self.assertEqual(b['text'].strip(),text);self.assertLess(b['i'],first_details)
                self.assertFalse(any(a['tag']=='details' for a in self.t.ancestors(b)))
        for text in ['Update & Play','Host & Play','Join & Play']:
            b=next(n for n in self.t.nodes if n['tag']=='button' and n['text'].strip()==text)
            self.assertIn('primary',b['attrs'].get('class','').split())
        # The room code field sits with Join & Play.
        self.assertLess(self.by_id('room-code')['i'],first_details)

    def test_advanced_sections_are_collapsible_and_remembered(self):
        details=[n for n in self.t.nodes if n['tag']=='details']
        ids={n['attrs'].get('id') for n in details if 'data-remember' in n['attrs']}
        self.assertEqual(ids,{'recent-box','direct-box','problem-box','restore-box','settings'})
        for n in details:self.assertNotIn('open',n['attrs'])
        for i in ['net-check','diagnostics','backups-load','save','game_dir','room_service']:
            with self.subTest(id=i):self.assertTrue(any(a['tag']=='details' for a in self.t.ancestors(self.by_id(i))))

    def test_existing_controls_kept(self):
        for i in ['version','protocol','launcher','message','progress','notes','room-code','online-status','recent','recent-clear',
                  'direct-address','direct-room','direct-team','net-check','net-check-result','diag-folder','browse-diag','diagnostics',
                  'diag-result','backups-load','backups','backups-note','restore-result','settings','game_dir','browse-game','data_dir',
                  'browse-data','setup_jobs','feed','room_service','save','quit']:
            with self.subTest(id=i):self.by_id(i)
        actions={n['attrs']['data-action'] for n in self.t.nodes if 'data-action' in n['attrs']}
        self.assertEqual(actions,{'update-play','play','setup','check','update','rollback'})
        online={n['attrs']['data-online'] for n in self.t.nodes if 'data-online' in n['attrs']}
        self.assertEqual(online,{'host','join','leave'})
        self.assertEqual([o['attrs']['value'] for o in self.t.nodes if o['tag']=='option' and o['parent']==self.by_id('setup_jobs')['i']],['1','2','4','8'])

    def test_no_inline_event_handlers_or_html_injection_sinks(self):
        for n in self.t.nodes:
            for k,v in n['raw']:
                with self.subTest(tag=n['tag'],attr=k):
                    self.assertFalse(k.lower().startswith('on'),'inline handler')
                    self.assertNotIn('javascript:',(v or '').lower())
        self.assertEqual(len([n for n in self.t.nodes if n['tag']=='script']),1)
        self.assertNotIn('src',next(n for n in self.t.nodes if n['tag']=='script')['attrs'])
        for sink in ['innerHTML','outerHTML','insertAdjacentHTML','document.write','eval(','new Function','.onclick','.onkeydown','setAttribute(\'on']:
            with self.subTest(sink=sink):self.assertNotIn(sink,self.t.script)

    def test_errors_and_reasons_sit_next_to_their_controls(self):
        for section,error,reason in [('play','play-error','play-reason'),('together','online-error','online-reason'),('settings','settings-error','settings-reason')]:
            with self.subTest(section=section):
                s=self.by_id(section);self.assertEqual(s['attrs'].get('data-errors'),error)
                for i in (error,reason):self.assertIn(s,list(self.t.ancestors(self.by_id(i))))
                self.assertEqual(self.by_id(error)['attrs'].get('role'),'alert')
        self.assertEqual(self.by_id('message')['attrs'].get('role'),'status')

    def test_focus_is_visible_and_narrow_layout_wraps(self):
        css=next(n for n in self.t.nodes if n['tag']=='style')['text']
        self.assertIn(':focus-visible',css);self.assertNotIn('outline:none',css.replace(' ',''))
        self.assertIn('box-sizing:border-box',css);self.assertIn('flex-wrap:wrap',css);self.assertIn('overflow-wrap:anywhere',css)
        # Nothing with a fixed width wider than a 900 px window minus padding.
        for w in re.findall(r'(?:min-)?width:\s*(\d+)px',self.page):self.assertLessEqual(int(w),860)
        self.assertIn('width=device-width',self.page)

    def test_one_term_for_room_codes_and_no_jargon(self):
        visible=' '.join(n['text'] for n in self.t.nodes if n['tag'] not in {'script','style'} and not any(a['tag'] in {'script','style'} for a in self.t.ancestors(n)))
        lower=visible.lower()+' '+' '.join((n['attrs'].get('placeholder') or '').lower() for n in self.t.nodes)
        for word in ['runtime','channel','room service','loopback','entrypoint','manifest','installed build','direct host']:
            with self.subTest(word=word):self.assertNotIn(word,lower)
        self.assertIn('room code',lower)
        # Strings the script writes: same rules, and the online status says "Room code", not "Room".
        for text in ['runtime','room service','Online service',"'Room '","'Protocol '",'PASS:','FAIL:']:
            with self.subTest(js=text):self.assertNotIn(text,self.t.script)
        self.assertIn("'Room code '",self.t.script)

class SectionState(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.app=m.Launcher(Path(self.tmp.name)/'app',target_platform='linux-x86_64')
        self.server=m.Server(('127.0.0.1',0),self.app);threading.Thread(target=self.server.serve_forever,daemon=True).start()
    def tearDown(self):self.server.shutdown();self.server.server_close();self.tmp.cleanup()
    def call(self,body,headers=None):
        port=self.server.server_port;h={'Host':f'127.0.0.1:{port}','Authorization':'Bearer '+self.server.token,'Content-Type':'application/json',**(headers or {})}
        raw=json.dumps(body).encode();c=http.client.HTTPConnection('127.0.0.1',port,timeout=10)
        try:
            c.putrequest('POST','/api/ui',skip_host=True)
            for k,v in {**h,'Content-Length':str(len(raw))}.items():c.putheader(k,v)
            c.endheaders(raw);r=c.getresponse();return r.status,json.loads(r.read())
        finally:c.close()

    def test_saved_in_launcher_settings_and_reported_outside_config(self):
        self.assertEqual(self.call({'section':'restore-box','open':True}),(200,{'ui_open':{'restore-box':True}}))
        self.assertEqual(self.call({'section':'settings','open':False})[1],{'ui_open':{'restore-box':True,'settings':False}})
        saved=json.loads((self.app.root/'launcher-config.json').read_text());self.assertEqual(saved['ui_open'],{'restore-box':True,'settings':False})
        snap=self.app.snapshot();self.assertEqual(snap['ui_open'],{'restore-box':True,'settings':False});self.assertNotIn('ui_open',snap['config'])
        again=m.Launcher(self.app.root,target_platform='linux-x86_64');self.assertEqual(again.snapshot()['ui_open'],{'restore-box':True,'settings':False})

    def test_rejects_unknown_sections_and_values_without_touching_status(self):
        before=dict(self.app.status)
        for body in [{'section':'evil','open':True},{'section':'settings','open':'yes'},{'section':['settings'],'open':True},{}]:
            with self.subTest(body=body):self.assertEqual(self.call(body)[0],400)
        self.assertEqual(self.app.status,before);self.assertEqual(self.app.snapshot()['ui_open'],{})

    def test_tampered_settings_are_cleaned(self):
        m.atomic_json(self.app.root/'launcher-config.json',{'ui_open':{'settings':True,'x':True,'direct-box':'1'}})
        self.assertEqual(m.Launcher(self.app.root,target_platform='linux-x86_64').snapshot()['ui_open'],{'settings':True})
        m.atomic_json(self.app.root/'launcher-config.json',{'ui_open':['settings']})
        self.assertEqual(m.Launcher(self.app.root,target_platform='linux-x86_64').snapshot()['ui_open'],{})

    def test_works_while_game_runs_or_busy_and_settings_save_keeps_it(self):
        self.app.status['busy']=True;self.app.running_processes=lambda:True
        self.assertEqual(self.call({'section':'direct-box','open':True})[0],200)
        self.app.status['busy']=False;self.app.running_processes=lambda:False
        self.app.save_config({'setup_jobs':2});self.assertEqual(self.app.snapshot()['ui_open'],{'direct-box':True})

    def test_requires_token_host_and_origin(self):
        for headers in [{'Authorization':'Bearer wrong'},{'Host':'evil.example'},{'Origin':'http://evil.example'}]:
            with self.subTest(headers=headers):self.assertEqual(self.call({'section':'settings','open':True},headers)[0],403)
        self.assertEqual(self.app.snapshot()['ui_open'],{})

# ---- Node run of the page script against a stub DOM ---------------------------------------------
HARNESS=r'''
const fs=require('fs'),vm=require('vm');
const input=JSON.parse(fs.readFileSync(0,'utf8'));
const htmlWrites=[];const calls=[];const confirms=[];const storage=Object.assign({},input.storage||{});
class El{
  constructor(tag,attrs){this.tagName=tag.toUpperCase();this.attrs=Object.assign({},attrs||{});this.children=[];this.parent=null;this._text='';this.listeners={};
    this.dataset={};for(const[k,v]of Object.entries(this.attrs))if(k.startsWith('data-'))this.dataset[k.slice(5).replace(/-([a-z])/g,(_,c)=>c.toUpperCase())]=v;
    this.id=this.attrs.id||'';this.className=this.attrs.class||'';this.hidden='hidden'in this.attrs;this.disabled='disabled'in this.attrs;this._open='open'in this.attrs;this.value=this.attrs.value||'';this.title=this.attrs.title||'';}
  get open(){return this._open}set open(v){v=!!v;if(v!==this._open){this._open=v;this.dispatch('toggle')}}
  get textContent(){return this._text+this.children.map(c=>typeof c==='string'?c:c.textContent).join('')}
  set textContent(v){this._text=String(v);this.children=[]}
  get innerHTML(){return this.textContent}set innerHTML(v){htmlWrites.push(String(v));throw Error('innerHTML write')}
  set outerHTML(v){htmlWrites.push(String(v));throw Error('outerHTML write')}
  insertAdjacentHTML(_,v){htmlWrites.push(String(v));throw Error('insertAdjacentHTML')}
  get tBodies(){return this.children.filter(c=>c.tagName==='TBODY')}
  setAttribute(k,v){if(/^on/i.test(k))htmlWrites.push(k);this.attrs[k]=String(v)}getAttribute(k){return k in this.attrs?this.attrs[k]:null}removeAttribute(k){delete this.attrs[k]}hasAttribute(k){return k in this.attrs}
  append(...xs){for(const x of xs){if(typeof x!=='string')x.parent=this;this.children.push(x)}}
  replaceChildren(...xs){this._text='';this.children=[];this.append(...xs)}
  addEventListener(t,f){(this.listeners[t]=this.listeners[t]||[]).push(f)}
  dispatch(t,ev){const e=Object.assign({type:t,target:this,preventDefault(){this.defaultPrevented=true}},ev||{});for(const f of this.listeners[t]||[])f(e);return e}
  click(){if(!this.disabled)this.dispatch('click')}
  focus(){doc.activeElement=this}
  matches(sel){return matches(this,sel)}
  closest(sel){for(let n=this;n;n=n.parent)if(n instanceof El&&matches(n,sel))return n;return null}
  all(){const out=[];const walk=n=>{for(const c of n.children)if(c instanceof El){out.push(c);walk(c)}};walk(this);return out}
}
function matches(el,sel){const m=/^([a-z]*)((?:\[[^\]]+\])*)$/.exec(sel.trim());if(!m)throw Error('selector '+sel);if(m[1]&&el.tagName!==m[1].toUpperCase())return false;
  for(const a of m[2].match(/\[[^\]]+\]/g)||[]){const p=/^\[([\w-]+)(?:="([^"]*)")?\]$/.exec(a);if(!(p[1]in el.attrs))return false;if(p[2]!==undefined&&el.attrs[p[1]]!==p[2])return false}return true}
const body=new El('body',{});const els=[];
for(const n of input.nodes){const e=new El(n.tag,n.attrs);els.push(e);(n.parent===null?body:els[n.parent]).append(e)}
for(const e of els)if(e.tagName==='SELECT'){const o=e.children.find(c=>c instanceof El&&c.tagName==='OPTION');if(o&&!e.value)e.value=o.attrs.value}
const doc={body,activeElement:null,getElementById:i=>body.all().find(e=>e.id===i)||null,querySelectorAll:s=>body.all().filter(e=>matches(e,s)),querySelector:s=>body.all().find(e=>matches(e,s))||null,createElement:t=>new El(t,{})};
const responses=input.responses||{};let statusCalls=0;
async function fetchStub(url,opts){const path=url.replace('/api/','');const b=opts.body?JSON.parse(opts.body):null;calls.push({path,method:opts.method,body:b,auth:opts.headers.Authorization});
  let r=path==='status'?[200,input.statuses[Math.min(statusCalls++,input.statuses.length-1)]]:responses[path]||[200,{ok:true}];return{ok:r[0]<400,status:r[0],json:async()=>r[1]}}
const ctx={document:doc,fetch:fetchStub,location:{hash:'#token=T0K'},URLSearchParams,JSON,Object,Math,Error,String,Promise,
  localStorage:{getItem:k=>k in storage?storage[k]:null,setItem:(k,v)=>{storage[k]=String(v)}},
  setTimeout:()=>0,setInterval:()=>0,confirm:t=>{confirms.push(t);return input.confirm!==false},console};
vm.createContext(ctx);
const flush=async()=>{for(let i=0;i<20;i++)await new Promise(r=>setImmediate(r))};
(async()=>{let thrown=null;try{vm.runInContext(input.script,ctx)}catch(e){thrown=String(e)}await flush();
  for(const step of input.steps||[]){const el=step.sel?doc.querySelector(step.sel):step.id?doc.getElementById(step.id):null;
    if(step.set)el.value=step.set;if(step.click)el.click();if(step.key)el.dispatch('keydown',{key:step.key});if(step.toggle!==undefined)el.open=step.toggle;if(step.refresh)ctx.refresh();await flush()}
  const out={};for(const e of body.all()){const k=e.id||(e.attrs['data-action']&&'action:'+e.attrs['data-action'])||(e.attrs['data-online']&&'online:'+e.attrs['data-online']);
    if(k)out[k]={text:e.textContent,hidden:e.hidden,disabled:e.disabled,title:e.title,cls:e.className,open:e.open,value:e.value,attrs:e.attrs}}
  const rows=id=>{const t=doc.getElementById(id);return t?t.tBodies[0].children.map(tr=>tr.children.map(td=>({text:td.textContent,buttons:td.children.filter(c=>c instanceof El).map(b=>({text:b.textContent,disabled:b.disabled,title:b.title}))}))):[]};
  process.stdout.write(JSON.stringify({els:out,calls,confirms,storage,htmlWrites,thrown,active:doc.activeElement&&doc.activeElement.id,recent:rows('recent'),backups:rows('backups'),body:body.children.map(c=>c.textContent)}))})();
'''

EVIL='<img src=x onerror=alert(1)>'

def status(**kw):
    d={'busy':False,'running':False,'message':'Ready to check for updates.','error':None,'progress':0,'launcher_version':m.LAUNCHER_VERSION,
       'active':{'id':'v1','protocol':47},'online':{'state':'offline','code':'','role':''},'recent':[],
       'config':{'game_dir':'/games/sshd','data_dir':'/data','feed':'https://example.invalid/feed.json','setup_jobs':'1','room_service':'https://rooms.example.invalid'}}
    for k,v in kw.items():
        if k=='config':d['config'].update(v)
        else:d[k]=v
    return d

@unittest.skipUnless(shutil.which('node'),'Requires Node')
class PageScript(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        t=parse(m.UI);cls.script=t.script
        keep=lambda n:n['tag'] not in {'script','style','meta','title'}
        index={};cls.nodes=[]
        for n in t.nodes:
            if not keep(n):continue
            parent=n['parent']
            while parent is not None and parent not in index:parent=t.nodes[parent]['parent']
            index[n['i']]=len(cls.nodes);cls.nodes.append({'tag':n['tag'],'attrs':{k:(v if v is not None else '') for k,v in n['raw']},'parent':index.get(parent) if parent is not None else None})
        cls.tmp=tempfile.TemporaryDirectory();cls.harness=Path(cls.tmp.name)/'harness.js';cls.harness.write_text(HARNESS)
    @classmethod
    def tearDownClass(cls):cls.tmp.cleanup()
    def run_page(self,st,steps=(),responses=None,storage=None,confirm=True):
        payload=json.dumps({'nodes':self.nodes,'script':self.script,'statuses':st if isinstance(st,list) else [st],'steps':list(steps),'responses':responses or {},'storage':storage or {},'confirm':confirm})
        p=subprocess.run([shutil.which('node'),str(self.harness)],input=payload,capture_output=True,text=True,timeout=60)
        self.assertEqual(p.returncode,0,p.stderr);r=json.loads(p.stdout)
        self.assertIsNone(r['thrown']);self.assertEqual(r['htmlWrites'],[]);return r

    def test_ready_state_enables_primary_actions_and_fills_settings(self):
        r=self.run_page(status());e=r['els']
        for k in ['action:update-play','action:play','online:host','online:join','online:leave']:
            with self.subTest(k=k):self.assertFalse(e[k]['disabled']);self.assertEqual(e[k]['title'],'')
        for k in ['play-reason','online-reason','settings-reason','play-error','online-error','settings-error']:self.assertTrue(e[k]['hidden'],k)
        self.assertEqual(e['version']['text'],'SST v1');self.assertEqual(e['protocol']['text'],'Co-op protocol 47')
        self.assertEqual(e['game_dir']['value'],'/games/sshd');self.assertEqual(e['room_service']['value'],'https://rooms.example.invalid')
        self.assertFalse(e['settings']['open']);self.assertTrue(all(c['auth']=='Bearer T0K' for c in r['calls']))

    def test_game_running_disables_with_reason(self):
        r=self.run_page(status(running=True));e=r['els']
        for k in ['action:update-play','action:play','action:check','action:rollback','online:host','online:join']:
            with self.subTest(k=k):self.assertTrue(e[k]['disabled']);self.assertIn('Game is running',e[k]['title'])
        self.assertFalse(e['online:leave']['disabled'])
        for k in ['play-reason','settings-reason','online-reason']:self.assertFalse(e[k]['hidden']);self.assertIn('Game is running',e[k]['text'])

    def test_busy_disables_with_reason(self):
        r=self.run_page(status(busy=True,message='Downloading… 40%',progress=40));e=r['els']
        for k in ['action:update-play','action:play','online:host','online:join','online:leave']:
            with self.subTest(k=k):self.assertTrue(e[k]['disabled']);self.assertIn('Please wait',e[k]['title'])
        self.assertIn('Please wait',e['play-reason']['text']);self.assertEqual(e['message']['text'],'Downloading… 40%')

    def test_no_room_server_explains_and_opens_settings_without_game_folder(self):
        r=self.run_page(status(config={'room_service':'','game_dir':''}));e=r['els']
        self.assertTrue(e['online:host']['disabled']);self.assertIn('not set up',e['online-reason']['text'])
        self.assertFalse(e['action:play']['disabled']);self.assertTrue(e['settings']['open'])

    def test_server_text_is_rendered_as_text(self):
        st=status(message=EVIL,online={'state':'hosting','code':'K7QM3X','message':EVIL},
                  recent=[{'id':'room:K7QM3X','kind':'room','label':'Room K7QM3X','code':'K7QM3X','age':120,'expired':False},
                          {'id':'direct:h:1','kind':'direct','label':EVIL,'address':'h:1','age':7200,'expired':False},
                          {'id':'room:OLD234','kind':'room','label':'Room OLD234','code':'OLD234','age':30000,'expired':True}])
        r=self.run_page(st);e=r['els']
        self.assertEqual(e['message']['text'],EVIL);self.assertEqual(e['online-status']['text'],'Room code K7QM3X · '+EVIL)
        self.assertEqual(r['recent'][0][0]['text'],'Room code K7QM3X');self.assertEqual(r['recent'][1][0]['text'],EVIL);self.assertTrue(r['recent'][2][2]['buttons'][0]['disabled']);self.assertIn('expired',r['recent'][2][2]['buttons'][0]['title']);self.assertEqual(r['recent'][0][1]['text'],'Joined 2 min ago · room codes last 6 hours')
        self.assertEqual(r['recent'][1][1]['text'],'Connection tested 2 hours ago');self.assertTrue(e['recent-empty']['hidden'])

    def test_join_error_shows_beside_room_code(self):
        r=self.run_page(status(),steps=[{'id':'room-code','set':' k7qm3x '},{'sel':'[data-online="join"]','click':True}],
                        responses={'online':[400,{'error':EVIL}]})
        e=r['els'];self.assertEqual(e['online-error']['text'],EVIL);self.assertFalse(e['online-error']['hidden'])
        self.assertEqual(e['room-code']['attrs'].get('aria-invalid'),'true');self.assertEqual(r['active'],'room-code')
        self.assertEqual(e['message']['text'],'Ready to check for updates.')
        online=[c for c in r['calls'] if c['path']=='online'];self.assertEqual(online[0]['body'],{'action':'join','code':'K7QM3X'})
        # Config is saved before joining, as before.
        paths=[c['path'] for c in r['calls']];self.assertLess(paths.index('config'),paths.index('online'))

    def test_enter_in_room_code_joins(self):
        r=self.run_page(status(),steps=[{'id':'room-code','set':'ABC123'},{'id':'room-code','key':'Enter'}])
        self.assertEqual([c['body'] for c in r['calls'] if c['path']=='online'],[{'action':'join','code':'ABC123'}])

    def test_action_error_shows_in_its_section(self):
        r=self.run_page(status(),steps=[{'sel':'[data-action="rollback"]','click':True}],responses={'action':[400,{'error':'No previous version.'}]})
        e=r['els'];self.assertEqual(e['settings-error']['text'],'No previous version.');self.assertTrue(e['play-error']['hidden'])
        r=self.run_page(status(),steps=[{'sel':'[data-action="play"]','click':True}],responses={'config':[400,{'error':'Bad folder.'}]})
        e=r['els'];self.assertEqual(e['play-error']['text'],'Bad folder.');self.assertTrue(e['settings-error']['hidden'])
        self.assertNotIn('action',[c['path'] for c in r['calls']])

    def test_sections_remember_open_state(self):
        r=self.run_page(status(),storage={'sst.open.direct-box':'1','sst.open.settings':'0'},steps=[{'id':'problem-box','toggle':True},{'id':'direct-box','toggle':False}])
        e=r['els'];self.assertTrue(e['problem-box']['open']);self.assertFalse(e['direct-box']['open']);self.assertFalse(e['settings']['open'])
        self.assertEqual(r['storage'],{'sst.open.direct-box':'0','sst.open.settings':'0','sst.open.problem-box':'1'})
        # Only the player's own toggles are saved to the launcher, never the remembered state being applied.
        self.assertEqual([c['body'] for c in r['calls'] if c['path']=='ui'],[{'section':'problem-box','open':True},{'section':'direct-box','open':False}])
        r=self.run_page(status(),storage={'sst.open.direct-box':'1'});self.assertTrue(r['els']['direct-box']['open'])

    def test_launcher_saved_sections_win_over_browser_storage(self):
        r=self.run_page(status(ui_open={'restore-box':True,'direct-box':False}),storage={'sst.open.direct-box':'1'})
        e=r['els'];self.assertTrue(e['restore-box']['open']);self.assertFalse(e['direct-box']['open'])
        self.assertNotIn('ui',[c['path'] for c in r['calls']])
        # No game folder yet: settings opens, but that is not saved as the player's choice.
        r=self.run_page(status(ui_open={'settings':False},config={'game_dir':''}));self.assertTrue(r['els']['settings']['open'])
        self.assertNotIn('ui',[c['path'] for c in r['calls']])

    def test_background_failure_shows_beside_the_button_that_started_it(self):
        busy=status(busy=True,message='Rolling back…');failed=status(message='No previous version to go back to.',error='No previous version to go back to.')
        r=self.run_page([status(),busy,failed,status(message='Ready.')],steps=[{'sel':'[data-action="rollback"]','click':True},{'refresh':True},{'refresh':True}])
        e=r['els'];self.assertEqual(e['settings-error']['text'],'No previous version to go back to.');self.assertFalse(e['settings-error']['hidden'])
        self.assertTrue(e['play-error']['hidden']);self.assertEqual(e['message']['cls'],'error')
        r=self.run_page([status(),failed,status(message='Ready.')],steps=[{'sel':'[data-online="host"]','click':True},{'refresh':True},{'refresh':True}])
        self.assertTrue(r['els']['online-error']['hidden'],'cleared once the error is gone')
        # An error from before the page loaded stays only at the top.
        r=self.run_page(failed);self.assertTrue(r['els']['settings-error']['hidden']);self.assertTrue(r['els']['play-error']['hidden'])

    def test_network_check_and_backups_render_as_text(self):
        responses={'network-check':[200,{'ok':False,'address':EVIL,'lines':['FAIL: '+EVIL],'hint':EVIL}],
                   'backups':[200,{'backups':[{'name':'b1','time':EVIL,'size':2048,'files':[EVIL],'baseline':True,'usable':False,'problem':EVIL}],'backup_folder':'/b','save_folder':'/s'}]}
        r=self.run_page(status(),steps=[{'id':'direct-address','set':'h:7623'},{'id':'net-check','click':True},{'id':'backups-load','click':True}],responses=responses)
        e=r['els'];self.assertIn('Could not connect: '+EVIL,e['net-check-result']['text']);self.assertIn('Tip: '+EVIL,e['net-check-result']['text'])
        self.assertEqual(e['net-check-result']['cls'],'error');self.assertFalse(e['net-check']['disabled'])
        row=r['backups'][0];self.assertEqual(row[0]['text'],EVIL+'before co-op');self.assertTrue(row[3]['buttons'][0]['disabled']);self.assertEqual(row[3]['buttons'][0]['title'],EVIL)

    def test_quit_replaces_page_with_text(self):
        r=self.run_page(status(),steps=[{'id':'quit','click':True}])
        self.assertEqual(r['body'],['Launcher closed.','You can close this tab.']);self.assertEqual(r['calls'][-1]['path'],'quit')
        self.assertEqual(r['confirms'],[])

    def test_quit_asks_first_while_a_room_is_open(self):
        hosting=status(online={'state':'online','code':'K7QM3X','role':'host','message':'Room open'})
        r=self.run_page(hosting,steps=[{'id':'quit','click':True}],confirm=False)
        self.assertEqual(len(r['confirms']),1);self.assertIn('closes your online room',r['confirms'][0])
        self.assertNotIn('quit',[c['path'] for c in r['calls']])
        r=self.run_page(hosting,steps=[{'id':'quit','click':True}]);self.assertEqual(r['calls'][-1]['path'],'quit')

    def test_game_folder_problem_shows_under_the_field_and_opens_settings(self):
        r=self.run_page(status(game_dir_problem=EVIL));e=r['els']
        self.assertEqual(e['game-dir-problem']['text'],EVIL);self.assertFalse(e['game-dir-problem']['hidden'])
        self.assertTrue(e['settings']['open']);self.assertEqual(e['game_dir']['attrs'].get('aria-invalid'),'true')
        r=self.run_page(status(game_dir_problem=''));e=r['els']
        self.assertTrue(e['game-dir-problem']['hidden']);self.assertFalse(e['settings']['open'])

if __name__=='__main__':unittest.main()
