#!/usr/bin/env python3
"""SST Update & Play. Standard library only; game/save data never enters managed updates."""
from __future__ import annotations
import argparse, ast, contextlib, ctypes, errno, hashlib, hmac, http.client, http.server, io, ipaddress, json, math, os, platform, re, secrets, shutil
import socket, ssl, stat, subprocess, sys, tempfile, threading, time, urllib.error, urllib.parse, urllib.request, webbrowser, zipfile
from pathlib import Path, PurePosixPath

APP_ID = 'skyward-sword-together'
LAUNCHER_VERSION = 12
MAX_JSON = 8 * 1024 * 1024
MAX_ARCHIVE = 512 * 1024 * 1024
MAX_EXPANDED = 3 * 1024 * 1024 * 1024
RESERVED = {'save','sst-backups','user-data','exefs','mods','cache','user','.git','launcher-runtime'}
PRIVATE = {'prod.keys','title.keys','romfs.bin','skygame.dll','skygame.so','skygame.dylib','wiiking2.sav',
           'unsaved-world.bin','sst-scenes-v1.bin','sst-outage-v1.bin','skyrecomp.ini','launcher-config.json','launcher-state.json','launcher-session.json','installed-manifest.json'}
DEFAULT_FEED = 'https://github.com/EpicCargo/skyward-sword-together-updates/releases/latest/download/sst-updates.json'
DEFAULT_ROOM_SERVICE = 'https://sst-opaque-rooms.sst-epiccargo.workers.dev'

class UpdateError(Exception): pass

# ---- Plain-language errors for first-run problems (read-only folder, OneDrive, antivirus, long paths) ----
MOVE_HINT = 'Move the whole SST folder to a short folder you own, such as C:\\Games\\SST (not Program Files, not inside the ZIP).'

def in_onedrive(path) -> bool:
    """True when path is inside a OneDrive folder (Documents and Desktop are often redirected there)."""
    text=str(path)
    roots=[os.environ.get(k,'') for k in ('OneDrive','OneDriveConsumer','OneDriveCommercial')]
    if any(r and len(r)>3 and text.casefold().startswith(r.rstrip('\\/').casefold()) for r in roots):return True
    return any(part.casefold().startswith('onedrive') for part in re.split(r'[\\/]+',text))

def _winerror(exc):
    return getattr(exc,'winerror',None)

def file_locked(exc) -> bool:
    """Another program (antivirus scan, OneDrive sync, an open Explorer preview) holds the file."""
    return isinstance(exc,OSError) and (_winerror(exc) in (32,33) or exc.errno in (errno.EBUSY,getattr(errno,'ETXTBSY',-1)))

NETWORK_HINT = 'Check your internet connection; a firewall, proxy or antivirus web filter may also block it.'

def explain_network_error(exc):
    """A sentence for a failed download (urllib/socket error), or '' when exc is not one."""
    if isinstance(exc,urllib.error.HTTPError):
        return f'The update server answered with an error (HTTP {exc.code}). Try again later; if it keeps happening, check the Update address under Game folder & settings.'
    if isinstance(exc,urllib.error.URLError):
        reason=exc.reason
        if isinstance(reason,ssl.SSLError):
            return 'The secure connection to the update server could not be verified. Check that the date and time of this PC are right; antivirus that scans HTTPS can also cause this.'
        if isinstance(reason,(TimeoutError,socket.timeout)):return 'The update server did not answer in time. '+NETWORK_HINT
        if isinstance(reason,FileNotFoundError):return explain_os_error(reason)
        return 'The update server could not be reached. '+NETWORK_HINT
    return ''

def update_error_text(exc) -> str:
    """user_message for a failed update download, where bare socket errors also mean the update server."""
    if isinstance(exc,ssl.SSLError):return 'The secure connection to the update server failed. '+NETWORK_HINT
    if isinstance(exc,(TimeoutError,socket.timeout)):return 'The update server did not answer in time. '+NETWORK_HINT
    if isinstance(exc,ConnectionError):return 'The connection to the update server was lost. '+NETWORK_HINT
    return user_message(exc)

def explain_os_error(exc: OSError) -> str:
    """One actionable sentence or two for an OSError; never a traceback or bare errno."""
    network=explain_network_error(exc)
    if network:return network
    where=exc.filename if isinstance(exc.filename,(str,bytes,os.PathLike)) else ''
    where=os.fsdecode(where) if where else ''
    at=f' ({where})' if where else ''
    win=_winerror(exc);onedrive=' This folder is in OneDrive, which can lock or offload files while it syncs: pause OneDrive or move SST outside OneDrive.' if where and in_onedrive(where) else ''
    if win==206 or exc.errno==errno.ENAMETOOLONG or (win==3 and len(where)>=260):
        return f'A file path is too long for Windows{at}. {MOVE_HINT}'
    if exc.errno==errno.ENOSPC or win in (112,39):
        return f'The disk is full{at}. Free some space and try again.'
    if win in (225,226):
        return f'Your antivirus blocked a file SST needs{at}. Restore it from quarantine or add the SST folder as an antivirus exclusion, then try again.'
    if file_locked(exc):
        return f'Another program is using a file SST needs{at}, often antivirus scanning it or OneDrive syncing it. Wait a minute and try again; if it keeps happening, add the SST folder as an antivirus exclusion.'+onedrive
    if exc.errno in (errno.EACCES,errno.EPERM,errno.EROFS) or win in (5,19):
        return (f'SST is not allowed to write here{at}. The folder may be read-only, protected (Program Files, or Controlled folder access in Windows Security) '
                f'or a file may be held by antivirus. {MOVE_HINT}')+onedrive
    if exc.errno==errno.ENOENT or win in (2,3):
        return f'A file or folder was not found{at}. If it is on a USB or network drive, connect it; otherwise choose the folder again.'
    return f'{exc.strerror or type(exc).__name__}{at}.'

def user_message(exc) -> str:
    return explain_os_error(exc) if isinstance(exc,OSError) else str(exc)

# Texts of installed online runtimes that name no cause or next step: the room server was not reached.
ROOM_SERVER_UNREACHABLE = frozenset({'Could not create a secure relay room','Could not connect to the relay',
                                     'Secure relay connection failed','Invalid relay handshake'})

# Generic refusals (an unexpected HTTP status, such as a web filter's 403) of the same runtimes.
ROOM_SERVER_REFUSED = frozenset({'Room creation was refused','Room unavailable, full, expired, or credentials refused'})
BY_ADDRESS = 'Without the room server you can still play by address: see Connect by address.'

def online_error_text(action, exc) -> str:
    """Host & Play / Join & Play failure as a sentence with what to do next."""
    text=(user_message(exc) or type(exc).__name__).strip();bare=text.rstrip('.')
    button='Host & Play' if action=='host' else 'Join & Play'
    if bare in ROOM_SERVER_UNREACHABLE:
        return f'The SST room server could not be reached. {NETWORK_HINT} Then click {button} again. {BY_ADDRESS}'
    if bare in ROOM_SERVER_REFUSED:
        what=('to open a room' if action=='host' else
              'this room code: the room may be full, closed or expired, so check the code with the host')
        return (f'The SST room server refused {what}. Wait a minute and click {button} again; if it keeps happening, a firewall, '
                f'proxy or antivirus web filter may be blocking the room server. {BY_ADDRESS}')
    return text if text.endswith(('.','!','?',')')) else text+'.'

def retry_locked(fn, *args, attempts=6, delay=0.25):
    """Run a rename/replace again while a scanner briefly holds the file (Windows only reports it this way)."""
    for attempt in range(attempts):
        try:return fn(*args)
        except PermissionError as exc:
            if attempt==attempts-1 or _winerror(exc) not in (5,32,33):raise
            time.sleep(delay*(attempt+1))

def long_paths_enabled() -> bool:
    if os.name!='nt':return True
    with contextlib.suppress(Exception):
        import winreg
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,r'SYSTEM\CurrentControlSet\Control\FileSystem') as key:
            return winreg.QueryValueEx(key,'LongPathsEnabled')[0]==1
    return False

def windows_path_limit(target_platform):
    """Longest usable path (characters) for a Windows install, or None when there is no limit."""
    if not str(target_platform).startswith('windows') or long_paths_enabled():return None
    return 259  # MAX_PATH minus the terminating NUL

# Windows NTSTATUS exit codes of a program that could not start at all.
GAME_START_FAILURES = {
    0xC0000135:'SST closed right away because a Windows component is missing. Install the Microsoft Visual C++ 2015-2022 Redistributable (x64) from https://aka.ms/vs/17/release/vc_redist.x64.exe, install pending Windows updates and update your graphics driver, then click Update & Play again.',
    0xC0000139:'SST closed right away because Windows is missing an update. Install pending Windows updates (Windows 10 or 11 is required), then click Update & Play again.',
    0xC000007B:'SST closed right away because a system file has the wrong type (32-bit instead of 64-bit). Reinstall the Microsoft Visual C++ 2015-2022 Redistributable (x64) and click Update & Play to repair SST.',
    0xC0000142:'SST closed right away because a Windows component failed to start. Restart the PC; if it happens again, reinstall the Microsoft Visual C++ 2015-2022 Redistributable (x64).',
}

def game_exit_message(code):
    return GAME_START_FAILURES.get(code&0xFFFFFFFF,'') if type(code) is int else ''

# The Linux runtime loads SDL3, FFmpeg, shaderc and Vulkan from the system; ld.so exits 127 before main without one.
LINUX_LIBRARY_PROVIDERS=(('libSDL3','SDL3'),('libav','FFmpeg'),('libswscale','FFmpeg'),('libshaderc','shaderc'),('libvulkan','the Vulkan loader'))

def linux_loader_message(code,log_tail:bytes)->str:
    """One sentence for a Linux runtime the dynamic loader could not start (exit 127), naming the missing library."""
    if code!=127:return ''
    found=re.findall(rb'error while loading shared libraries: ([^\s:]+): cannot open shared object file',log_tail or b'')
    if not found:return ''
    name=found[-1].decode('utf-8','replace');what=next((p for prefix,p in LINUX_LIBRARY_PROVIDERS if name.startswith(prefix)),'')
    # (Not "install it with your package manager": Ubuntu 24.04, for one, ships no SDL3 and only FFmpeg 60.)
    return (f'SST closed right away because the system library {name}{" ("+what+")" if what else ""} is missing. '
            f'Install a {what or "package"} version that provides {name} if your Linux distribution has one, then click Update & Play again.')

EXEFS_MODULES = ('main','sdk','subsdk0','subsdk1')  # the game code builder generates all four (engine gamebuild.c)

def game_folder_problem(folder: Path) -> str:
    """'' for a prepared game folder (exefs/main and romfs.bin), else what is wrong and what to choose."""
    ready=lambda p:(p/'exefs'/'main').is_file() and (p/'romfs.bin').is_file()
    try:
        if ready(folder):
            # First setup builds game code from all four exefs modules; a folder with only main fails minutes in.
            lost=[n for n in EXEFS_MODULES[1:] if not (folder/'exefs'/n).is_file()]
            if not lost:return ''
            return (f'The exefs folder in {folder} is missing {", ".join(lost[:-1])+" and "+lost[-1] if len(lost)>1 else lost[0]}. '
                    'Copy the whole exefs folder from your game (main, sdk, subsdk0 and subsdk1), not only main.')
        if not folder.exists():return f'The game folder {folder} was not found. It may have been moved or renamed, or its drive is not connected. Choose the prepared game folder again under Game folder & settings.'
        if not folder.is_dir():return f'The game folder setting points to a file ({folder.name}). Choose the folder that contains exefs and romfs.bin.'
        if folder.name.casefold()=='exefs' and ready(folder.parent):return f'You chose the exefs folder. Choose the folder above it instead: {folder.parent}'
        children=sorted(p for p in folder.iterdir() if p.is_dir())[:200]
        for child in children:
            if ready(child):return f'The game files are one folder deeper. Choose {child} as the game folder.'
        if (folder/'romfs').is_dir() and not (folder/'romfs.bin').is_file():
            return 'This folder has an extracted romfs folder, but SST needs the packed romfs.bin file next to exefs. Choose a folder that has exefs/main and romfs.bin (see "The game folder" in READ-ME-FIRST.txt).'
        if any(p.suffix.casefold() in {'.nsp','.xci'} for p in folder.iterdir()):
            return 'This folder holds a game dump (.nsp or .xci), not a prepared game folder. Choose a folder that has exefs/main and romfs.bin (see "The game folder" in READ-ME-FIRST.txt).'
        missing=[n for n,ok in (('exefs/main',(folder/'exefs'/'main').is_file()),('romfs.bin',(folder/'romfs.bin').is_file())) if not ok]
        return f'The game folder {folder} is missing {" and ".join(missing)}. Choose your prepared Skyward Sword HD 1.0.0 folder containing exefs and romfs.bin.'
    except OSError as exc:return 'The game folder could not be read. '+explain_os_error(exc)

def setup_jobs(value):
    if type(value) is int and value in (1,2,4,8):return value
    if isinstance(value,str) and value in {'1','2','4','8'}:return int(value)
    raise UpdateError('Choose 1, 2, 4 or 8 compilers for first-time setup.')

# Recent sessions live in launcher-config.json: kind, room code or host:port, launcher-made label and
# join time only. Never names, Room/Team, tokens or passwords.
RECENT_MAX = 8
ROOM_CODE_HOURS = 6
ROOM_CODE = re.compile(r'[ABCDEFGHJKLMNPQRSTUVWXYZ23456789]{6}\Z')
DIRECT_HOST = re.compile(r'(?:\[[0-9A-Fa-f:.]{2,45}\]|[A-Za-z0-9](?:[A-Za-z0-9.-]{0,252}))\Z')
CHECK_TIMEOUT = 25  # the checker gives up on its own after 12 s
CHECK_OUTPUT = 8192

def direct_address(value):
    """Normalize HOST[:PORT] the way the in-game Multiplayer tab reads it (default port 7623)."""
    if not isinstance(value,str):raise UpdateError('Enter the host address, such as 203.0.113.5:7623.')
    text=value.strip()
    if text.startswith('tcp://'):text=text[6:]
    if text.startswith('['):
        host,sep,port=text.partition(']');host+=']'
        if not sep or (port and not port.startswith(':')):host=''
        port=port[1:] if port.startswith(':') else ''
    elif text.count(':')==1:host,port=text.split(':')
    else:host,port=text,''
    if not host or not DIRECT_HOST.fullmatch(host):raise UpdateError('Enter the host address, such as 203.0.113.5:7623.')
    if port and not (port.isascii() and port.isdigit() and 1<=int(port)<=65535):raise UpdateError('The port must be a number from 1 to 65535.')
    return f'{host}:{int(port) if port else 7623}'

def direct_address_note(address):
    """A plain warning when a normalized HOST:PORT cannot work across the internet as typed, or ''.
    Pure: no lookups. Hostnames and public IPv4 addresses get no note. Mirrors relay.js addressScope."""
    host=address.rpartition(':')[0].strip('[]').partition('%')[0]
    try:ip=ipaddress.ip_address(host)
    except ValueError:return ''
    if ip.version==6 and ip.ipv4_mapped:ip=ip.ipv4_mapped
    if ip.version==6:
        return ('The in-game host listens on IPv4 only, so an IPv6 address reaches only a Node relay listening on IPv6. '
                'To join a player\'s game, use the host\'s public IPv4 address, a VPN IPv4 address, or a launcher room code.')
    if ip.is_loopback:return 'This address is this PC itself. Friends cannot use it; give them your public or VPN address.'
    if ip.is_link_local:return 'A 169.254 address means that PC got no address from its router. It cannot be reached from the internet.'
    if ip in ipaddress.ip_network('100.64.0.0/10'):
        return ('100.64-100.127 addresses are VPN addresses (such as Tailscale) or carrier-grade NAT. A VPN address works '
                'only while both PCs are on the same VPN. A router WAN address in this range cannot be reached from the '
                'internet: use a launcher room code.')
    # Only the RFC 1918 home ranges: ipaddress.is_private also covers documentation ranges such as 203.0.113.0/24.
    if any(ip in ipaddress.ip_network(n) for n in ('10.0.0.0/8','172.16.0.0/12','192.168.0.0/16')):
        return ('This is a home network (LAN) address. It works only from the same home network or VPN. Over the '
                'internet, use the host\'s public address or a launcher room code.')
    return ''

def direct_field(value, label):
    if not isinstance(value,str) or len(value.encode('utf-8'))>63 or any(ord(c)<32 or ord(c)==127 for c in value):
        raise UpdateError(f'{label} must be at most 63 bytes without control characters.')
    return value

def recent_key(entry):
    return entry['kind']+':'+(entry.get('code') or entry.get('address'))

# Which fold-out sections of the launcher page are open. The page gets a new port (origin) on every
# start, so browser storage alone would forget this; only these ids and booleans are ever kept.
UI_SECTIONS=('recent-box','direct-box','problem-box','restore-box','settings')
def clean_ui_open(value):
    return {k:v for k,v in value.items() if k in UI_SECTIONS and isinstance(v,bool)} if isinstance(value,dict) else {}

def clean_recent(items, now=None):
    """Keep only well-formed entries, newest first, without duplicates; labels are rebuilt."""
    now=time.time() if now is None else now;result=[];seen=set()
    for item in items if isinstance(items,list) else []:
        if not isinstance(item,dict):continue
        when=item.get('time')
        if type(when) not in (int,float) or not 0<when<float('inf'):continue  # NaN fails too
        when=int(min(when,now))
        if item.get('kind')=='room' and isinstance(item.get('code'),str) and ROOM_CODE.fullmatch(item['code']):
            entry={'kind':'room','code':item['code'],'label':'Room '+item['code'],'time':when}
        elif item.get('kind')=='direct' and isinstance(item.get('address'),str):
            try:address=direct_address(item['address'])
            except UpdateError:continue
            entry={'kind':'direct','address':address,'label':'Direct '+address,'time':when}
        else:continue
        if recent_key(entry) in seen:continue
        seen.add(recent_key(entry));result.append(entry)
    result.sort(key=lambda e:-e['time'])
    return result[:RECENT_MAX]

def digest(path: Path) -> str:
    with path.open('rb') as f: return hashlib.file_digest(f, 'sha256').hexdigest()

def runtime_file_mode(name, entrypoint):
    # Only these root-level runtime programs may be executable on POSIX.
    return 0o755 if name in {entrypoint,'sst-session-host','sst-network-check','skygen/skygen'} else 0o644

# Linux first setup runs skygen/skygen (publish.py LINUX_GENERATOR: the engine base tree's tools/gen.py) with a
# Python that has these modules; the Windows skygen.exe pins the same versions.
GENERATOR_MODULES=('capstone','unicorn','lz4')
GENERATOR_PINS='capstone==5.0.9 unicorn==2.1.4 lz4==4.4.5'

def generator_python(root:Path,environ=None)->str:
    """A Python for the Linux game code generator: SST_GEN_PYTHON, <launcher>/gen-python, then this one; '' if none."""
    environ=os.environ if environ is None else environ
    if environ.get('SST_GEN_PYTHON'):return environ['SST_GEN_PYTHON']
    venv=root/'gen-python'
    if (venv/'bin/python').exists() and any(all((site/name).is_dir() for name in GENERATOR_MODULES) for site in venv.glob('lib/python3*/site-packages')):
        return str(venv/'bin/python')
    import importlib.util
    if all(importlib.util.find_spec(name) for name in GENERATOR_MODULES):return sys.executable
    return ''

def linux_setup_problem(root:Path,folder:Path,env:dict)->str:
    """One sentence if this Linux build cannot run the game code builder. Sets SST_GEN_PYTHON whenever a generator
    Python is found: the runtime also rebuilds an outdated library from its own start screen."""
    if env.get('LARECOMP_GEN') or not (folder/'skygen/skygen').is_file():return ''  # (older builds: the runtime says so)
    python=generator_python(root,env)
    if python:env['SST_GEN_PYTHON']=python
    if not env.get('LARECOMP_CC') and not shutil.which('clang'):
        return 'First setup on Linux needs the clang compiler to build the game code. Install clang with your package manager (for example: sudo apt install clang), then press Update & Play again.'
    if not python:
        import shlex  # (quoted for a POSIX shell: the folder may hold spaces, quotes, $ or backquotes)
        venv=root/'gen-python';q=shlex.quote
        return (f'First setup on Linux needs the Python modules {", ".join(GENERATOR_MODULES)} to build the game code. '
                f'Install them once with: python3 -m venv {q(str(venv))} && {q(str(venv/"bin/pip"))} install {GENERATOR_PINS} '
                '(on Debian or Ubuntu first: sudo apt install python3-venv); then press Update & Play again.')
    return ''

def atomic_json(path: Path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, name = tempfile.mkstemp(prefix=path.name+'.', dir=path.parent)
    try:
        with os.fdopen(fd,'w',encoding='utf-8') as f:
            json.dump(data,f,indent=2);f.write('\n');f.flush();os.fsync(f.fileno())
        retry_locked(os.replace,name,path)
    finally:
        if os.path.exists(name): os.unlink(name)

def read_json(path: Path, default):
    if not path.exists(): return default
    try:
        if path.stat().st_size > MAX_JSON: raise UpdateError('Configuration is too large.')
        return json.loads(path.read_text(encoding='utf-8-sig'))  # Notepad may add a BOM
    except OSError as exc: raise UpdateError(f'Could not read {path.name}: {explain_os_error(exc)}') from exc
    except (ValueError,RecursionError) as exc: raise UpdateError(f'Could not read {path.name}: {type(exc).__name__ if isinstance(exc,RecursionError) else exc}') from exc

def _finite(text):
    value=float(text)
    if not math.isfinite(value):raise ValueError(f'number out of range: {text[:40]}')
    return value

def _no_constant(name):raise ValueError(f'{name} is not a JSON number')

def strict_json_loads(raw):
    """json.loads without NaN/Infinity or overflowing numbers such as 1e99999: the status page could not parse them."""
    return json.loads(raw,parse_constant=_no_constant,parse_float=_finite)

def finite_json(value):
    """A copy with every non-finite float replaced by None, so a reply is always standard JSON."""
    if isinstance(value,float):return value if math.isfinite(value) else None
    if isinstance(value,dict):return {k:finite_json(v) for k,v in value.items()}
    if isinstance(value,(list,tuple)):return [finite_json(v) for v in value]
    return value

def finite_dumps(data, **kw):
    """json.dumps that never writes NaN/Infinity: only a reply that holds one is scrubbed (deeply nested
    data stays on the C encoder's path)."""
    try:return json.dumps(data,allow_nan=False,**kw)
    except ValueError:return json.dumps(finite_json(data),allow_nan=False,**kw)

def clean_state(data):
    """launcher-state.json: active/previous are None or a record whose id is a valid release id."""
    if not isinstance(data,dict):raise UpdateError('launcher-state.json is damaged.')
    for key in ('active','previous'):
        value=data.get(key)
        if value is not None and not (isinstance(value,dict) and isinstance(value.get('id'),str) and re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}',value['id'])
                                      and all(type(value.get(n,0)) is int for n in ('sequence','protocol'))):raise UpdateError('launcher-state.json is damaged.')
    return data

def safe_name(name: str) -> str:
    if not isinstance(name,str) or not name or '\\' in name or '\0' in name:
        raise UpdateError('Invalid update filename.')
    p=PurePosixPath(name)
    if p.is_absolute() or any(x in ('','..','.') or ':' in x or x.rstrip(' .')!=x for x in name.split('/')):
        raise UpdateError('An update contains an unsafe path.')
    for segment in p.parts:
        stem=segment.split('.')[0].upper()
        if stem in {'CON','PRN','AUX','NUL'} or re.fullmatch(r'(COM|LPT)[1-9]',stem):
            raise UpdateError('An update contains a reserved filename.')
    if p.parts[0].casefold() in RESERVED or p.name.casefold() in PRIVATE or p.suffix.casefold() in {'.sav','.nsp','.xci','.nso','.screenshot'}:
        raise UpdateError('An update tried to include game files, saves or user configuration.')
    return name

def release_id_ok(rid):
    # Windows drops a trailing '.' from folder names (versions/v1. becomes versions/v1, which prune then
    # treats as unlisted) and reserves device names; such IDs never become version folders.
    return (isinstance(rid,str) and bool(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}',rid)) and not rid.endswith('.')
            and not re.fullmatch(r'(?i)(CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])(\..*)?',rid))

def platform_key():
    if platform.machine().lower() not in {'amd64','x86_64'}: raise UpdateError('This build supports x64 PCs.')
    return ('windows' if os.name=='nt' else 'linux')+'-x86_64'

def location(value: str, base: str|None=None) -> str:
    # Resolve only relative references. An absolute HTTPS URL must never become
    # a child path of the launcher's local configuration directory.
    parsed=urllib.parse.urlparse(value)
    drive=os.name=='nt' and re.match(r'^[A-Za-z]:[\\/]',value)
    if not parsed.scheme and not Path(value).is_absolute():
        if base and urllib.parse.urlparse(base).scheme in {'https','http','file'}:
            value=urllib.parse.urljoin(base,value)
        elif base:value=str(Path(base).parent/value)
    u=urllib.parse.urlparse(value)
    if base and urllib.parse.urlparse(base).scheme in {'https','http'} and u.scheme not in {'https','http'}:
        raise UpdateError('An online update address cannot read update files from this PC.')
    if base and urllib.parse.urlparse(base).scheme=='https' and u.scheme=='http':
        raise UpdateError('An HTTPS update address cannot name plain HTTP downloads.')
    if os.name=='nt' and len(value)>2 and value[0].isalpha() and value[1]==':' and value[2] in '/\\':return str(Path(value).absolute())
    if u.scheme in {'https','file'}:return value
    if u.scheme=='http' and u.hostname in {'127.0.0.1','localhost','::1'}:return value
    if u.scheme:raise UpdateError('Online updates require HTTPS. Local folders are also supported.')
    return str(Path(value).absolute())

# The built-in channel is a GitHub release: /releases/latest/download/<asset> on github.com answers 302 to
# /releases/download/<tag>/<asset>, which answers 302 to a signed asset URL on release-assets.githubusercontent.com
# (objects.githubusercontent.com before 2025). codeload.github.com serves source archives. Until the feed is
# signed, its file URLs and every redirect hop must stay on these HTTPS hosts. A custom channel is not pinned.
DEFAULT_FEED_HOSTS = frozenset({'github.com','objects.githubusercontent.com','release-assets.githubusercontent.com','codeload.github.com'})

def pinned_url_ok(value: str) -> bool:
    u=urllib.parse.urlparse(value)
    return u.scheme=='https' and (u.hostname or '') in DEFAULT_FEED_HOSTS and not u.username and not u.password

class _HttpsRedirects(urllib.request.HTTPRedirectHandler):
    # Checked on every hop: an https -> http -> https chain must not pass because only its last hop is HTTPS.
    pinned=False
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if urllib.parse.urlparse(req.full_url).scheme=='https' and urllib.parse.urlparse(newurl).scheme!='https':
            fp.close();raise UpdateError('An update redirected away from HTTPS.')
        if self.pinned and not pinned_url_ok(newurl):
            fp.close();raise UpdateError('An update from the official update server redirected away from GitHub.')
        return super().redirect_request(req, fp, code, msg, headers, newurl)

def open_source(value: str, ca_file: Path|None=None, timeout=45, channel: str|None=None):
    # channel: the feed this file was named by. The default feed and everything it names are host-pinned.
    u=urllib.parse.urlparse(value);pinned=DEFAULT_FEED in (value,channel)
    if pinned and not pinned_url_ok(value):raise UpdateError('The official update server may only download from GitHub over https://.')
    if not u.scheme or (os.name=='nt' and re.match(r'^[A-Za-z]:[\\/]',value)):
        return Path(value).open('rb')
    ctx=ssl.create_default_context(cafile=str(ca_file) if ca_file and ca_file.exists() else None)
    request=urllib.request.Request(value,headers={'User-Agent':'SST-Update-Play/1','Cache-Control':'no-cache'})
    redirects=_HttpsRedirects();redirects.pinned=pinned
    response=urllib.request.build_opener(urllib.request.HTTPSHandler(context=ctx),redirects).open(request,timeout=timeout)
    final=urllib.parse.urlparse(response.geturl())
    if u.scheme=='https' and final.scheme!='https': response.close();raise UpdateError('An update redirected away from HTTPS.')
    if pinned and not pinned_url_ok(response.geturl()): response.close();raise UpdateError('An update from the official update server redirected away from GitHub.')
    return response

def fetch_json(value: str, ca_file=None, expected=None, timeout=45, channel=None):
    # http.client errors (a non-HTTP reply) and RecursionError (deeply nested JSON) are not OSError/ValueError:
    # they must still become UpdateError so check() can fall back to the installed build.
    try:
        with open_source(value,ca_file,timeout,channel) as f: raw=f.read(MAX_JSON+1)
    except http.client.HTTPException as exc: raise UpdateError('The update server did not answer.') from exc
    if len(raw)>MAX_JSON: raise UpdateError('Update metadata is too large.')
    if expected and hashlib.sha256(raw).hexdigest()!=expected: raise UpdateError('Update metadata checksum mismatch.')
    try: return strict_json_loads(raw)
    except (ValueError,RecursionError) as exc: raise UpdateError('The update server did not send a valid SST update list.') from exc

def validate_manifest(data):
    if not isinstance(data,dict) or data.get('schema')!=1 or data.get('app')!=APP_ID or not isinstance(data.get('files'),dict):
        raise UpdateError('This is not an SST update file list.')
    files=data['files'];seen=set();total=0
    if not 1<=len(files)<=30000: raise UpdateError('Unexpected update file count.')
    for name,meta in files.items():
        safe_name(name)
        if name.casefold() in seen: raise UpdateError('Duplicate filenames in update.')
        seen.add(name.casefold())
        if not isinstance(meta,dict) or not re.fullmatch(r'[a-f0-9]{64}',str(meta.get('sha256',''))): raise UpdateError('Invalid file checksum.')
        n=meta.get('size')
        if type(n)!=int or not 0<=n<=MAX_ARCHIVE: raise UpdateError('Invalid update file size.')
        total+=n
    if total>MAX_EXPANDED: raise UpdateError('Expanded update is too large.')
    entry=data.get('entrypoint');safe_name(entry)
    if entry not in files: raise UpdateError('The update has no game executable.')
    return data

def launcher_smoke_test(script: Path, timeout=20):
    # A verified download can still fail to start (missing import, runtime error).
    # Start it once against a throwaway folder before it replaces working code.
    with tempfile.TemporaryDirectory(prefix='sst-launcher-check-') as folder:
        try:result=subprocess.run([sys.executable,'-I',str(script),'--app-dir',folder,'--cli','status'],cwd=folder,
                                  stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,timeout=timeout,
                                  creationflags=getattr(subprocess,'CREATE_NO_WINDOW',0))
        except (OSError,subprocess.SubprocessError) as exc:raise UpdateError('The launcher update could not be started; the current launcher was kept.') from exc
    if result.returncode:raise UpdateError('The launcher update failed its start-up check; the current launcher was kept.')

def upgrade_launcher(root: Path, feed, source, ca_file=None, smoke_test=launcher_smoke_test):
    meta=feed.get('launcher',{}) if isinstance(feed,dict) else None
    if not isinstance(meta,dict):raise UpdateError('Invalid launcher update metadata.')
    if type(meta.get('version'))!=int or meta['version']<=LAUNCHER_VERSION:return False
    if not re.fullmatch(r'[a-f0-9]{64}',str(meta.get('sha256',''))) or type(meta.get('size'))!=int or not 0<meta['size']<=512*1024 or not isinstance(meta.get('url'),str):
        raise UpdateError('Invalid launcher update metadata.')
    with open_source(location(meta['url'],source),ca_file,timeout=10,channel=source) as f:raw=f.read(512*1024+1)
    if len(raw)!=meta['size'] or hashlib.sha256(raw).hexdigest()!=meta['sha256']:raise UpdateError('Launcher update checksum mismatch.')
    try:tree=ast.parse(raw)
    except (SyntaxError,ValueError) as exc:raise UpdateError('The launcher update is not valid Python; the current launcher was kept.') from exc
    constants={}
    for node in tree.body:
        if isinstance(node,ast.Assign) and isinstance(node.value,ast.Constant):
            for name in node.targets:
                if isinstance(name,ast.Name):constants[name.id]=node.value.value
    if constants.get('LAUNCHER_VERSION')!=meta['version'] or constants.get('APP_ID')!=APP_ID:raise UpdateError('Launcher update identity/version mismatch.')
    target=root/'sst_launcher.py';backup=root/'launcher-backups';backup.mkdir(exist_ok=True)
    if target.exists():
        saved=backup/(digest(target)+'.py')
        if not saved.exists():shutil.copy2(target,saved)
    fd,name=tempfile.mkstemp(prefix='.launcher-update-',dir=root,suffix='.py')
    try:
        with os.fdopen(fd,'wb') as f:f.write(raw);f.flush();os.fsync(f.fileno())
        if smoke_test:smoke_test(Path(name))
        os.replace(name,target)
    finally:
        if os.path.exists(name):os.unlink(name)
    return True

# ---- Save diagnostics: one redacted, guard-checked ZIP for bug reports ----------------------------
DIAG_LOG_TAIL = 2 * 1024 * 1024   # newest bytes kept from each log
DIAG_LOGS_PER_FOLDER = 6
DIAG_EXCLUDED_DIRS = {'save','saves','savedata','sst-backups','romfs','exefs','user','cache','versions','launcher-runtime','online-sessions'}
_ROOM = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789'
_ROOM_CONTEXT = re.compile(r'((?i:\b(?:sst_session_room|session_room|room(?:[ _-]?code)?|code)\b)[^A-Za-z0-9\r\n]{1,4})(['+_ROOM+r']{6})(?![A-Za-z0-9])')
_ROOM_PATH = re.compile(r'(/r/)(['+_ROOM+r']{6})(?![A-Za-z0-9])')
# Secret values run to whitespace, a quote or '&' (to the closing quote when quoted) so nothing after a '%' or '!' survives.
_QUOTED = r'''(?:\\.|[^"'\\\r\n]|(?!(?P=q))["'])+'''  # after an opening quote (?P<q>): up to the matching one, \" escapes included
_TOKEN_FIELD = re.compile(r'''(?P<pre>(?i:\b[\w-]*?(?P<key>token|secret|password|passwd|api[_-]?key|sig|sid|signature|session[_-]?id)\b)\\*["']?\s*[:=]\s*\\*(?P<q>["'])?(?i:bearer\s+)?)(?P<val>(?(q)'''+_QUOTED+r'''|(?:[^\s"'&\\]|\\+(?!["']))+))''')
_TOKEN_HEADER = re.compile(r'''(?P<pre>(?i:\b[\w-]*?(?:authorization|cookie))\\*["']?\s*[:=]\s*\\*(?P<q>["'])?(?i:(?:bearer|basic|digest|negotiate|ntlm)\s+)?)(?(q)'''+_QUOTED+r'''|[^\s"'\\][^\r\n]*?(?=\\*"[,}\]]*[ \t]*(?:[\r\n]|$)|[\r\n]|$))''')
_TOKEN_BEARER = re.compile(r'''(?i)(\bbearer\s+)[A-Za-z0-9._~+/=-]{6,}[^\s"'&]*''')
_TOKEN_LITERAL = re.compile(r'(?i)(?:null|none|true|false)[,}\]]*')
_USERINFO = re.compile(r'''(?i)\b([a-z][a-z0-9+.-]{1,15}://)[^\s/?#"'<>]+@''')  # https://user:p@ss@host: up to the last '@'
_LEASE = re.compile(r'sst-[0-9a-f]{32}\.lease')
# Separators may be raw, doubled by repr/JSON, or URL-encoded (C%3A%5CUsers%5Cname).
_SEP = r'(?:\\+|/|%5C|%2F)'
_NAME_END = r'%(?:5C|2F|3A|22|27|26|3F|23|3D)'
_HOME_PATH = re.compile(r'''(?i)(?:[A-Za-z](?::|%3A|\$|%24))?'''+_SEP+r'''(?:home|Users)'''+_SEP+r'''(?:(?!'''+_NAME_END+r''')[^\\/\r\n"'<>|:*?]){1,64}''')
# UNC host: \\PC\share, \\?\UNC\PC\share and //PC/c$/ (the user name is handled by _HOME_PATH).
_UNC_HOST = re.compile(r'''(?:(?<![\w\\~$.:%<])\\{2,}|(?i:\\+\?\\+UNC\\+))([A-Za-z0-9][^\\/\s"'<>|:*?]{0,252})(?=\\)'''
                      r'''|(?<![\w:/])(//)([A-Za-z0-9][^\\/\s"'<>|:*?]{0,252})(?=/(?:[A-Za-z]\$|(?i:users)/))'''
                      r'''|(?i:(?<![\w%])(?:%5C){2,}|\bfile://)((?!localhost[/\\]|%5C)[A-Za-z0-9][^\\/\s"'<>|:*?%]{0,252})(?=[/\\]|%5C|%2F)''')
_EMAIL = re.compile(r'(?<![A-Za-z0-9._%+-])[A-Za-z0-9._%+-]{1,64}@[A-Za-z0-9-]{1,63}(?:\.[A-Za-z0-9-]{1,63})*\.[A-Za-z]{2,24}(?![A-Za-z0-9-])')
# '_' may precede an address (peer_192.168.1.77); letters, digits and dots may not (v1.2.3.4, 6.1.2.3-generic).
_IPV4 = re.compile(r'(?<![A-Za-z0-9.])(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?![A-Za-z0-9]|\.\d|-[A-Za-z])')
_IPV6 = re.compile(r'(?<![A-Za-z0-9:.])([0-9A-Fa-f]{0,4}(?::[0-9A-Fa-f]{0,4}){2,7})(?![A-Za-z0-9:])')

class Redactor:
    """Strip personal and session details from diagnostics text before it leaves the PC."""
    def __init__(self, secrets=(), codes=(), homes=()):
        self.secrets=sorted({s for s in secrets if isinstance(s,str) and len(s)>=6},key=len,reverse=True)
        self.codes={c for c in codes if isinstance(c,str) and len(c)==6 and all(x in _ROOM for x in c)}
        variants=set()
        for home in homes:
            if not home:continue
            home=str(home).rstrip('/\\')
            if len(home)<3:continue
            # Any separator spelling and escaping depth (str(OSError) then json.dumps gives four backslashes).
            # ...and URL-encoded (%3A, %5C, %2F, %20 or '+').
            parts=[''.join({':':'(?::|%3A)',' ':r'(?:\ |%20|\+)'}.get(ch,re.escape(ch)) for ch in x) for x in re.split(r'[\\/]+',home) if x]
            if parts:variants.add((_SEP if home[0] in '\\/' else '')+_SEP.join(parts))
        self.homes=[re.compile(v+r'(?=$|[\\/\r\n"\'<>|:*?]|'+_NAME_END+')',re.I) for v in sorted(variants,key=len,reverse=True)]
    @staticmethod
    def _token_field(match):
        value=match.group('val')
        if _TOKEN_LITERAL.fullmatch(value):return match.group(0)  # JSON null/true/false
        if match.group('key').lower() in ('sig','sid') and re.fullmatch(r'\d{1,5}[,;)}\]]*',value):return match.group(0)  # signal/slot numbers
        return match.group('pre')+'<token>'
    @staticmethod
    def _unc_host(match):
        host=next(n for n in (1,3,4) if match.group(n))
        return match.group(0)[:match.start(host)-match.start(0)]+'<host>'
    @staticmethod
    def _ipv4(match):
        octets=[int(x) for x in match.groups()]
        if any(x>255 for x in octets):return match.group(0)
        if octets[0]==127 or octets==[0,0,0,0]:return match.group(0)  # loopback/any identify nobody
        return 'x.x.x.%d'%octets[3]
    @staticmethod
    def _ipv6(match):
        text=match.group(1)
        if '::' not in text and text.count(':')!=7:return text
        try:import ipaddress;address=ipaddress.IPv6Address(text)
        except ValueError:return text
        if address.is_loopback or address.is_unspecified:return text
        return 'x:…:'+text.rsplit(':',1)[1]
    def __call__(self, text):
        for secret in self.secrets:text=text.replace(secret,'<token>')
        text=_TOKEN_HEADER.sub(lambda m:m.group('pre')+'<token>',text)
        text=_TOKEN_FIELD.sub(self._token_field,text)
        text=_TOKEN_BEARER.sub(lambda m:m.group(1)+'<token>',text)
        text=_USERINFO.sub(lambda m:m.group(1)+'<user>@',text)
        text=_LEASE.sub('sst-<lease>.lease',text)
        for code in self.codes:text=re.sub(r'(?<![A-Za-z0-9])'+code+r'(?![A-Za-z0-9])','<room>',text)
        text=_ROOM_CONTEXT.sub(lambda m:m.group(1)+'<room>',text)
        text=_ROOM_PATH.sub(lambda m:m.group(1)+'<room>',text)
        text=_UNC_HOST.sub(self._unc_host,text)
        for home in self.homes:text=home.sub('~',text)
        text=_HOME_PATH.sub('~',text)
        text=_EMAIL.sub('<email>',text)
        text=_IPV4.sub(self._ipv4,text)
        return _IPV6.sub(self._ipv6,text)

def diagnostics_excluded(path):
    """True for anything a bug report must never carry: saves, backups, game files, game libraries."""
    parts=[p.casefold() for p in Path(path).parts]
    name=parts[-1] if parts else ''
    if any(p in DIAG_EXCLUDED_DIRS for p in parts[:-1]):return True
    if name.startswith(('skygame','romfs','exefs')) or name in {'save','sst-backups'}:return True
    return name.endswith(('.sav','.bin','.keys','.ini','.nso','.nca','.nsp','.xci','.dll','.so','.exe'))

class LogEncodingError(ValueError):
    """The log is not text the redactor can read reliably; it is left out of the report."""

_LOG_BOMS=((b'\xff\xfe\0\0','utf-32-le',4),(b'\0\0\xfe\xff','utf-32-be',4),(b'\xef\xbb\xbf','utf-8',1),(b'\xff\xfe','utf-16-le',2),(b'\xfe\xff','utf-16-be',2))
_NUL_PADDING=re.compile(rb'\0{8,}')  # crash/power-loss padding, not part of the text encoding
# UTF-8/ASCII bytes read as UTF-16 become characters whose two bytes are both printable ASCII; a run of
# them means part of the file is in another encoding, which the redactor would never see.
_MISDECODED=re.compile('['+''.join('%s-%s'%(chr(h<<8|0x20),chr(h<<8|0x7e)) for h in range(0x20,0x7f))+']{8,}')

def guess_log_encoding(raw, offset=0):
    """UTF-8 unless the NUL bytes fall on alternating positions (BOM-less UTF-16); None when unsure."""
    counts=[0,0];sizes=[0,0];start=0
    for gap in [*_NUL_PADDING.finditer(raw),None]:
        end=gap.start() if gap else len(raw);chunk=raw[start:end];first=(offset+start)%2
        for parity in (0,1):
            part=chunk[(parity-first)%2::2];counts[parity]+=part.count(0);sizes[parity]+=len(part)
        if gap:start=gap.end()
    if not sizes[0] or not sizes[1]:return 'utf-8'
    even,odd=counts[0]/sizes[0],counts[1]/sizes[1]
    if max(even,odd)<0.02:return 'utf-8'
    if odd>0.3 and even<odd/4:return 'utf-16-le'
    if even>0.3 and odd<even/4:return 'utf-16-be'
    return None

def read_tail(path: Path, limit=DIAG_LOG_TAIL):
    """The newest `limit` bytes as text: BOM or NUL-pattern detected UTF-16/32, else UTF-8.

    Raises LogEncodingError when the encoding cannot be told, so nothing unredactable ships."""
    with path.open('rb') as f:
        head=f.read(4);f.seek(0,os.SEEK_END);size=f.tell()
        encoding,unit,bom=None,1,0
        for mark,name,width in _LOG_BOMS:
            if head.startswith(mark):encoding,unit,bom=name,width,len(mark);break
        start=max(bom,size-limit)
        if encoding is None:start-=start%2  # keep a BOM-less UTF-16 tail on a character boundary
        else:start-=(start-bom)%unit
        f.seek(start);raw=f.read(size-start)
    if encoding is None:
        encoding=guess_log_encoding(raw,start)
        if encoding is None:raise LogEncodingError('text encoding not recognized (not UTF-8 or UTF-16)')
    text=_NUL_PADDING.sub(b'',raw).decode(encoding,'replace') if encoding=='utf-8' else raw.decode(encoding,'replace')
    if text.count('\ufffd')>len(text)//10+8:raise LogEncodingError(f'text does not decode as {encoding}')
    if encoding!='utf-8' and _MISDECODED.search(text):raise LogEncodingError(f'mixed text encodings ({encoding} with UTF-8 parts)')
    text=text.replace('\0','')
    if start>bom:text=f'[... {start-bom} older bytes omitted ...]\n'+text.split('\n',1)[-1]
    return text

def load_package_guard(candidates):
    """Import the first usable scripts/package_guard.py copy; fail closed when none is present."""
    import importlib.util
    for path in candidates:
        try:
            if path.is_symlink() or not path.is_file():continue
            spec=importlib.util.spec_from_file_location('_sst_diag_package_guard',path);module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
            if callable(getattr(module,'Scanner',None)) and callable(getattr(module,'name_reason',None)):return module
        except Exception:continue
    raise UpdateError('Diagnostics were not saved: the safety checker (package_guard.py) is missing. Update SST with Update & Play and try again.')

def system_summary():
    """OS, RAM and GPU from files, the registry or system calls only; never the PC name."""
    info={'os':platform_label(),'machine':platform.machine(),'cpus':os.cpu_count(),'python':'.'.join(map(str,sys.version_info[:3]))}
    with contextlib.suppress(Exception):info['ram_gb']=round(total_ram()/1024**3,1)
    with contextlib.suppress(Exception):info['gpus']=gpu_names()
    return info

def platform_label():
    if os.name=='nt':
        v=sys.getwindowsversion();label=f'Windows {v.major}.{v.minor} build {v.build}'
        with contextlib.suppress(Exception):
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,r'SOFTWARE\Microsoft\Windows NT\CurrentVersion') as key:
                name=winreg.QueryValueEx(key,'ProductName')[0]
                with contextlib.suppress(OSError):name+=' '+winreg.QueryValueEx(key,'DisplayVersion')[0]
                label=f'{name} (build {v.build})'
        return label
    u=os.uname();label=f'{u.sysname} {u.release}'
    with contextlib.suppress(OSError):
        for line in Path('/etc/os-release').read_text(encoding='utf-8',errors='replace').splitlines():
            if line.startswith('PRETTY_NAME='):label=line.split('=',1)[1].strip().strip('"')+f' ({u.sysname} {u.release})'
    return label

def total_ram():
    if os.name=='nt':
        class Status(ctypes.Structure):
            _fields_=[('length',ctypes.c_uint32),('load',ctypes.c_uint32),('total',ctypes.c_uint64),('avail',ctypes.c_uint64),('page',ctypes.c_uint64),('apage',ctypes.c_uint64),('virtual',ctypes.c_uint64),('avirtual',ctypes.c_uint64),('ext',ctypes.c_uint64)]
        s=Status();s.length=ctypes.sizeof(s)
        if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s)):raise OSError('GlobalMemoryStatusEx failed')
        return s.total
    for line in Path('/proc/meminfo').read_text().splitlines():
        if line.startswith('MemTotal:'):return int(line.split()[1])*1024
    raise OSError('MemTotal missing')

def gpu_names():
    names=[]
    if os.name=='nt':
        import winreg
        base=r'SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,base) as key:
            for i in range(32):
                try:sub=winreg.EnumKey(key,i)
                except OSError:break
                with contextlib.suppress(OSError),winreg.OpenKey(key,sub) as child:names.append(str(winreg.QueryValueEx(child,'DriverDesc')[0]))
        return sorted(set(names))
    for info in sorted(Path('/proc/driver/nvidia/gpus').glob('*/information')):
        with contextlib.suppress(OSError):
            for line in info.read_text().splitlines():
                if line.startswith('Model:'):names.append(line.split(':',1)[1].strip())
    vendors={'0x10de':'NVIDIA','0x1002':'AMD','0x8086':'Intel','0x1af4':'virtio'}
    for card in sorted(Path('/sys/class/drm').glob('card[0-9]*')):
        if '-' in card.name:continue
        with contextlib.suppress(OSError):
            vendor=(card/'device/vendor').read_text().strip();device=(card/'device/device').read_text().strip()
            names.append(f'{vendors.get(vendor,vendor)} PCI device {device}')
    return list(dict.fromkeys(names))

# ---- Save backup restore --------------------------------------------------------------------------
# The game (client/src/sst_backup.c) writes <data>/sst-backups/save_0/<YYYYmmdd-HHMMSS[-NN]>/ through a
# .partial-* staging folder, keeps the newest 20 plus the oldest (the pre-co-op baseline) and stores its
# in-memory world capture as unsaved-world.bin, which is not a save. A restore never deletes anything.
# Never restored either (any case; Windows names are case-insensitive): sst-outage-v1.bin, the outage
# carry (docs/world-sync.md). A copy is stale and would queue old offline switches for the next join.
# sst-scenes-v1.bin is restored with its save: recovery only learns bits the restored save has set.
BACKUP_NAME = re.compile(r'\d{8}-\d{6}(?:-\d{2})?',re.ASCII)
BACKUP_NOT_SAVE = frozenset({'unsaved-world.bin','sst-outage-v1.bin'})

def _is_link(path):
    """A symlink or (Windows) junction; such entries are never followed by a restore."""
    try:st=os.lstat(path)
    except FileNotFoundError:return False
    if stat.S_ISLNK(st.st_mode):return True
    return bool(getattr(st,'st_file_attributes',0)&getattr(stat,'FILE_ATTRIBUTE_REPARSE_POINT',0x400))

def _hash_file(path):
    """(size, sha256) of a regular file opened without following a final symlink."""
    flags=os.O_RDONLY|getattr(os,'O_BINARY',0)|getattr(os,'O_NOFOLLOW',0)
    fd=os.open(path,flags)
    with os.fdopen(fd,'rb') as f:
        if not stat.S_ISREG(os.fstat(f.fileno()).st_mode):raise UpdateError(f'{Path(path).name} is not a regular file.')
        h=hashlib.sha256();size=0
        while chunk:=f.read(1024*1024):h.update(chunk);size+=len(chunk)
    return size,h.hexdigest()

def _sync_dir(path):
    if os.name=='nt':return  # no directory handles through the CRT; NTFS journals the renames
    with contextlib.suppress(OSError):
        fd=os.open(path,os.O_RDONLY)
        try:os.fsync(fd)
        finally:os.close(fd)

def _backup_time(name):
    s=name[:15];return f'{s[0:4]}-{s[4:6]}-{s[6:8]} {s[9:11]}:{s[11:13]}:{s[13:15]}'

CONFIG_KEYS=('feed','fallback_feed','game_dir','data_dir','room_service','setup_jobs')  # what the page sees; unknown keys in a hand-edited file stay private

class Launcher:
    def __init__(self, root: Path, target_platform=None):
        self.root=root.absolute();self.root.mkdir(parents=True,exist_ok=True)
        self.platform=target_platform or platform_key();self.ca=self.root/'ca-bundle.pem'
        default_data=str(Path.home()/'.local/share/skyward-sword-together') if self.platform.startswith('linux') else str(self.root/'user-data/skyrecomp')
        defaults={'feed':DEFAULT_FEED,'fallback_feed':'updates/sst-updates.json','game_dir':'','data_dir':default_data,'room_service':DEFAULT_ROOM_SERVICE}
        notes=[]
        # A damaged settings or state file must not stop the launcher: use defaults and say so.
        try:saved=read_json(self.root/'launcher-config.json',{})
        except UpdateError:saved=None
        if not isinstance(saved,dict):
            saved={};notes.append('The launcher configuration must be an object; it was damaged, so defaults are shown until you save. A copy is kept as launcher-config.json.damaged.')
            with contextlib.suppress(OSError):shutil.copyfile(self.root/'launcher-config.json',self.root/'launcher-config.json.damaged')
        self.config={**defaults,**saved}
        for key,value in defaults.items():
            if not isinstance(self.config[key],str) or len(self.config[key])>2048 or '\0' in self.config[key]:self.config[key]=value
        try:self.config['setup_jobs']=setup_jobs(self.config.get('setup_jobs',1))
        except UpdateError:self.config['setup_jobs']=1
        self.state={'active':None,'previous':None}
        try:
            note=self.load_state()
            if note:notes.append(note)
        except UpdateError as exc:notes.append(f'{exc} Close anything using the SST folder, then try again.')
        self.status={'busy':False,'message':' '.join(notes) or 'Ready to check for updates.','progress':0,'error':' '.join(notes) or None}
        if self.platform.startswith('windows') and in_onedrive(self.root):
            self.status['message']+=' SST is inside a OneDrive folder; if an update or the game reports locked or missing files, move the SST folder outside OneDrive (for example C:\\Games\\SST).'
        self.mutex=threading.Lock();self.operation=threading.Lock();self.game=None;self.feed=None;self._game_exit_noted=True;self._game_log_start=0
        self.online=None;self._game_dir_checked=None;self._game_dir_lock=threading.Lock()
        self._online_lock=threading.RLock();self._online_epoch=0;self._closing=False
        self.config['recent']=clean_recent(self.config.get('recent'));self.config['ui_open']=clean_ui_open(self.config.get('ui_open'))
        self._config_lock=threading.RLock();self._check_lock=threading.Lock()

    def load_state(self):
        """Read launcher-state.json into self.state (a missing file keeps the current record). Damaged content
        is moved aside, never deleted, and the launcher continues with no install record, so Update & Play
        reinstalls instead of every action failing. Returns the notice to show, or ''. A file that cannot be
        read at all (locked, no permission) is left alone and raises: its record may be fine."""
        path=self.root/'launcher-state.json'
        try:self.state=clean_state(read_json(path,self.state));return ''
        except UpdateError as exc:
            if isinstance(exc.__cause__,OSError):raise
        kept=None;stamp=time.strftime('%Y%m%d-%H%M%S')
        for n in range(100):
            target=self.root/(f'launcher-state.json.damaged-{stamp}'+(f'-{n}' if n else ''))
            if target.exists():continue
            try:retry_locked(os.rename,path,target);kept=target.name
            except OSError:
                with contextlib.suppress(OSError):
                    shutil.copyfile(path,target);kept=target.name
                    # The copy is kept: reset the record so the next action does not copy it again.
                    atomic_json(path,{'active':None,'previous':None})
            break
        self.state={'active':None,'previous':None}
        self.log_event(f'launcher-state.json was damaged; kept as {kept}' if kept else 'launcher-state.json was damaged and could not be kept')
        return ('The installed-version record (launcher-state.json) was damaged'+(f' and was moved to {kept}' if kept else '')
                +'. The launcher started fresh: Update & Play will install the latest SST build again. Your saves and settings are unchanged.')

    def report(self,message,progress=None):
        with self.mutex:
            self.status['message']=message
            if progress is not None:self.status['progress']=progress

    def note_game_exit(self):
        """Once per launch: turn a Windows 'could not start' exit code into the status error."""
        game=self.game
        if game is None or self._game_exit_noted:return
        code=game.poll()
        if code is None:return
        self._game_exit_noted=True;why=game_exit_message(code)
        if not why and self.platform.startswith('linux'):
            try:
                with (self.root/'game-launch.log').open('rb') as log:
                    log.seek(max(self._game_log_start,log.seek(0,os.SEEK_END)-65536));why=linux_loader_message(code,log.read())
            except OSError:pass
        if why:
            with self.mutex:self.status.update(error=why,message=why)
            self.log_event(f'Game could not start (exit code 0x{code&0xFFFFFFFF:08X})')

    def snapshot(self):
        self.note_game_exit()
        with self.mutex: result=dict(self.status)
        result.update({'app':APP_ID,'launcher_version':LAUNCHER_VERSION,'platform':self.platform,'active':self.state.get('active'),
                       'previous':self.state.get('previous'),'config':{k:v for k,v in self.config.items() if k in CONFIG_KEYS},'recent':self.recent_sessions(),'ui_open':dict(self.config.get('ui_open') or {}),'running':bool(self.game and self.game.poll() is None),
                       'latest':self.feed.get('release') if self.feed else None})
        online=self.online
        result['online']=online.snapshot() if online else {'state':'offline','code':'','role':''}
        result['game_dir_problem']=self.game_dir_problem()
        return result

    def game_dir_problem(self):
        """What is wrong with the chosen game folder, for the page to show beside it ('' when fine or unset).
        Re-checked when the setting changes or after 3 s, so a folder fixed in Explorer clears it."""
        value=self.config.get('game_dir') or '';now=time.monotonic();cached=self._game_dir_checked
        if not value:return ''
        if cached and cached[0]==value and now-cached[1]<3:return cached[2]
        if not self._game_dir_lock.acquire(False):return cached[2] if cached and cached[0]==value else ''
        try:
            problem=game_folder_problem(Path(value))
            self._game_dir_checked=(value,time.monotonic(),problem);return problem
        finally:self._game_dir_lock.release()

    @contextlib.contextmanager
    def install_lock(self):
        lock=self.root/'operation.lock';f=lock.open('a+b')
        try:
            if os.name=='nt':
                import msvcrt
                f.seek(0);f.write(b'0');f.flush();f.seek(0)
                try: msvcrt.locking(f.fileno(),msvcrt.LK_NBLCK,1)
                except OSError as exc: raise UpdateError('Another SST launcher is updating. Wait for it to finish.') from exc
            else:
                import fcntl
                try:fcntl.flock(f,fcntl.LOCK_EX|fcntl.LOCK_NB)
                except BlockingIOError as exc:raise UpdateError('Another SST launcher is updating. Wait for it to finish.') from exc
            yield
        finally:f.close()

    def save_config(self, values):
        with self._config_lock:self._save_config(values)

    def _save_config(self, values):
        if self.status['busy'] or self.running_processes(): raise UpdateError('Close the game and finish the current update before changing settings.')
        candidate=dict(self.config)
        if 'setup_jobs' in values:candidate['setup_jobs']=setup_jobs(values['setup_jobs'])
        for name in ['feed','game_dir','data_dir','room_service']:
            if name in values:
                value=values[name]
                if not isinstance(value,str) or len(value)>2048 or '\0' in value:raise UpdateError('Invalid setting.')
                if name=='room_service':
                    if value:
                        parsed=urllib.parse.urlsplit(value)
                        if parsed.scheme not in {'https','http'} or not parsed.hostname or parsed.username or parsed.password or parsed.query or parsed.fragment or (parsed.scheme=='http' and parsed.hostname not in {'127.0.0.1','localhost','::1'}):raise UpdateError('The room server address must start with https:// (http:// works only for a server on this PC).')
                elif name=='feed':location(value)
                else:
                    # Explorer's "Copy as path" pastes the folder in double quotes; stray spaces come with it.
                    value=value.strip()
                    if len(value)>=2 and value[0]==value[-1]=='"':value=value[1:-1].strip()
                    if value:value=str(Path(value).expanduser().absolute())
                candidate[name]=value
        if not candidate.get('data_dir'):raise UpdateError('Choose a save/settings folder.')
        for key in ['data_dir','game_dir']:
            if candidate.get(key):
                chosen=Path(candidate[key]).resolve()
                if any(chosen.is_relative_to((self.root/folder).resolve()) for folder in ['versions','cache','launcher-runtime']):raise UpdateError('Game files and saves must stay outside the launcher\'s own versions, cache and launcher-runtime folders.')
        atomic_json(self.root/'launcher-config.json',candidate)
        self.config=candidate

    def recent_sessions(self):
        """Recent joins for the UI, newest first, with their age. Room codes expire after 6 hours."""
        now=time.time();result=[]
        for entry in clean_recent(self.config.get('recent'),now):
            age=max(0,int(now-entry['time']))
            result.append({**entry,'id':recent_key(entry),'age':age,'expired':entry['kind']=='room' and age>=ROOM_CODE_HOURS*3600})
        return result

    def _write_recent(self, items):
        with self._config_lock:
            candidate=dict(self.config);candidate['recent']=clean_recent(items)
            atomic_json(self.root/'launcher-config.json',candidate)
            self.config=candidate

    def set_ui_open(self, section, is_open):
        """Remember one fold-out section's state. Allowed while the game runs or an update is busy."""
        if section not in UI_SECTIONS or not isinstance(is_open,bool):raise UpdateError('Invalid page section.')
        with self._config_lock:
            candidate=dict(self.config);candidate['ui_open']={**clean_ui_open(self.config.get('ui_open')),section:is_open}
            atomic_json(self.root/'launcher-config.json',candidate)
            self.config=candidate
        return dict(candidate['ui_open'])

    def remember_session(self, kind, value):
        """Put a joined room code or a tested direct address first. Never fails the join itself."""
        entry={'kind':kind,'time':int(time.time()),('code' if kind=='room' else 'address'):value}
        with self._config_lock,contextlib.suppress(OSError):
            self._write_recent([entry]+list(self.config.get('recent') or []))

    def forget_session(self, key=None):
        """Forget one entry by its id, or all of them when key is None."""
        with self._config_lock:
            items=clean_recent(self.config.get('recent'))
            if key is None:items=[]
            elif not isinstance(key,str) or key not in {recent_key(e) for e in items}:raise UpdateError('That recent session is no longer in the list.')
            else:items=[e for e in items if recent_key(e)!=key]
            self._write_recent(items)
        return self.recent_sessions()

    def network_checker(self):
        name='sst-network-check.exe' if self.platform.startswith('windows') else 'sst-network-check'
        missing='This SST version has no verified connection checker. Update SST, then try again.'
        try:folder=self.active_dir()
        except UpdateError:raise UpdateError('Install an SST release first with Update & Play.') from None
        manifest=read_json(folder/'installed-manifest.json',{})
        files=manifest.get('files',{}) if isinstance(manifest,dict) else {}
        expected=files.get(name) if isinstance(files,dict) else None
        checker=folder/name
        if not isinstance(expected,dict) or checker.is_symlink() or not checker.is_file() or checker.stat().st_size!=expected.get('size') or digest(checker)!=expected.get('sha256'):
            raise UpdateError(missing)
        if os.name!='nt' and not self.platform.startswith('windows'):checker.chmod(0o755)
        return checker

    def network_check(self, address, room='', team='', timeout=CHECK_TIMEOUT):
        """Run the runtime's sst-network-check against a direct host. It only opens a short test
        connection, so it may run while SST is running; it waits only for updates and rollbacks."""
        address=direct_address(address);room=direct_field(room,'Room');team=direct_field(team,'Team')
        with self.mutex:
            if self.status['busy']:raise UpdateError('Wait for the current launcher action to finish, then test again.')
        if not self._check_lock.acquire(False):raise UpdateError('A connection test is already running.')
        try:
            checker=self.network_checker()
            args=[str(checker),address]
            if room or team:args.append(room)
            if team:args.append(team)
            args.append('--udp')
            extra={'creationflags':subprocess.CREATE_NO_WINDOW} if os.name=='nt' else {'start_new_session':True}
            self.log_event('Connection test started')
            proc=subprocess.Popen(args,cwd=checker.parent,stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,**extra)
            timed_out=False
            try:raw,_=proc.communicate(timeout=timeout)
            except subprocess.TimeoutExpired:
                timed_out=True
                if os.name=='nt':proc.kill()
                else:
                    with contextlib.suppress(OSError):os.killpg(proc.pid,9)
                try:raw,_=proc.communicate(timeout=5)
                except subprocess.TimeoutExpired:raw=b''
            text=(raw or b'')[:CHECK_OUTPUT].decode('utf-8','replace')
            lines=[line.strip()[:300] for line in text.splitlines() if line.strip()][:20]
            hint=next((line[5:].strip() for line in lines if line.startswith('Hint:')),'')
            lines=[line for line in lines if not line.startswith('Hint:')]
            ok=not timed_out and proc.returncode==0 and any(line.startswith('PASS:') for line in lines)
            if timed_out:lines.append(f'FAIL: the connection checker did not finish within {timeout} seconds.')
            elif not ok and not any(line.startswith('FAIL') for line in lines):lines.append(f'FAIL: the connection checker stopped with code {proc.returncode}.')
            udp=next((line for line in lines if line.startswith('UDP ')),'')
            self.log_event('Connection test '+('passed' if ok else 'failed'))
            if ok:self.remember_session('direct',address)
            return {'ok':ok,'address':address,'lines':lines,'hint':hint,'udp':udp,'timed_out':timed_out,'note':direct_address_note(address)}
        finally:self._check_lock.release()

    def _channel(self, source):
        data=fetch_json(source,self.ca)
        if not isinstance(data,dict) or data.get('schema')!=1 or data.get('app')!=APP_ID or not isinstance(data.get('release'),dict):raise UpdateError('This update address is not for Skyward Sword Together.')
        release=data['release'];rid=release.get('id','')
        if not release_id_ok(rid):raise UpdateError('Invalid release identifier.')
        if type(release.get('sequence'))!=int or type(release.get('protocol'))!=int:raise UpdateError('Invalid release version.')
        return data

    def downgrade_reason(self, release):
        """Why installing this release would move the runtime backwards, or ''."""
        active=self.state.get('active') or {};previous=self.state.get('previous') or {}
        if not active:return ''
        if release['id']==active.get('id'):return ''
        if release['sequence']<active.get('sequence',0):return 'The update server offers an older SST build than the one you have, so yours was kept. To go back on purpose, use Go back to previous version under Game folder & settings.'
        if release['sequence']==active.get('sequence'):return 'The update server offers a different SST build with the same version number. Your installed build was kept.'
        # After an explicit rollback, the newer build stays the floor for the channel.
        if previous.get('sequence',0)>active.get('sequence',0) and release['id']!=previous.get('id') and release['sequence']<=previous['sequence']:
            return 'The update server offers a build older than one you already installed. Your installed build was kept.'
        return ''

    def check(self, allow_fallback=False):
        source=location(self.config['feed'],str(self.root/'launcher-config.json'));using_fallback=False
        try:data=self._channel(source)
        except (OSError,ValueError,urllib.error.URLError,UpdateError) as exc:
            if not allow_fallback:raise UpdateError(f'Could not check for updates. {update_error_text(exc)} Your installed build is unchanged.') from exc
            try:
                fallback=location(self.config.get('fallback_feed','updates/sst-updates.json'),str(self.root/'launcher-config.json'))
                data=self._channel(fallback);source=fallback;using_fallback=True
            except (OSError,ValueError,UpdateError):
                active=self.state.get('active')
                if not active:raise UpdateError(f'SST could not be downloaded and no SST build is installed yet. {update_error_text(exc)} Then click Update & Play again.') from exc
                # Offline play: the installed, verified runtime stays usable.
                data={'schema':1,'app':APP_ID,'release':dict(active)};source=str(self.root/'launcher-state.json');using_fallback=True
            self.report('The update server could not be reached; using the verified SST build on this PC.')
        release=data['release'];why=self.downgrade_reason(release)
        if why:
            if using_fallback:data['release']=dict(self.state['active'])
            else:raise UpdateError(why)
        self.feed=data;self.feed['_source']=source;self.feed['_fallback']=using_fallback
        return data

    def check_summary(self, data):
        release=data['release'];active=self.state.get('active')
        if not active:return f'SST {release["id"]} is available. Click Update & Play to install it.'
        if release['id']==active['id']:return 'You have the latest available SST build.'
        text=f'SST {release["id"]} is available. Click Update & Play to install it.'
        if release['protocol']!=active.get('protocol'):
            text+=f' It changes the co-op protocol ({active.get("protocol")} to {release["protocol"]}): everyone playing together needs to update.'
        return text

    def running_processes(self):
        if self.game and self.game.poll() is None:return True
        if os.name=='nt':
            TH32CS_SNAPPROCESS=2
            class Entry(ctypes.Structure):
                _fields_=[('size',ctypes.c_uint32),('usage',ctypes.c_uint32),('pid',ctypes.c_uint32),('heap',ctypes.c_size_t),('module',ctypes.c_uint32),('threads',ctypes.c_uint32),('parent',ctypes.c_uint32),('priority',ctypes.c_long),('flags',ctypes.c_uint32),('exe',ctypes.c_wchar*260)]
            k=ctypes.WinDLL('kernel32',use_last_error=True);k.CreateToolhelp32Snapshot.restype=ctypes.c_void_p
            h=k.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0)
            if h in (None,ctypes.c_void_p(-1).value):raise UpdateError('Could not check whether SST is running.')
            try:
                e=Entry();e.size=ctypes.sizeof(e);ok=k.Process32FirstW(ctypes.c_void_p(h),ctypes.byref(e))
                while ok:
                    if e.exe.lower()=='skyrecomp.exe':return True
                    ok=k.Process32NextW(ctypes.c_void_p(h),ctypes.byref(e))
            finally:k.CloseHandle(ctypes.c_void_p(h))
        else:
            for p in Path('/proc').glob('[0-9]*'):
                try:
                    if (p/'comm').read_text().strip()=='skyrecomp':return True
                except OSError:pass
        return False

    def active_dir(self):
        active=self.state.get('active')
        if not active:raise UpdateError('Install an SST release first with Update & Play.')
        rid=active['id']
        if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}',rid):raise UpdateError('Invalid installed version record.')
        return self.root/'versions'/rid

    def clean_interrupted(self):
        """Remove leftovers of an update that was killed (power loss, crash). Install lock held."""
        versions=self.root/'versions';cache=self.root/'cache'
        if versions.is_dir():
            for item in versions.iterdir():
                if item.is_symlink() or not item.is_dir():continue
                # Staging folders never ran. A damaged folder was a live runtime: the game may have
                # written saves there (its Windows default data root is the exe folder), so only
                # files listed in its manifest go.
                if item.name.startswith('.staging-'):shutil.rmtree(item,ignore_errors=True)
                elif item.name.startswith('.damaged-'):self.remove_runtime(item)
        if cache.is_dir():
            for item in cache.glob('*.part'):item.unlink(missing_ok=True)

    def prune(self, keep_archive: Path):
        """Keep the active and previous runtimes and the latest archive; older copies only fill the disk."""
        keep={x['id'] for x in (self.state.get('active'),self.state.get('previous')) if isinstance(x,dict) and isinstance(x.get('id'),str)}
        with contextlib.suppress(OSError):
            for item in (self.root/'cache').glob('*.zip'):
                if item!=keep_archive and re.fullmatch(r'[0-9a-f]{64}\.zip',item.name):item.unlink(missing_ok=True)
            for item in (self.root/'versions').iterdir():
                if item.name not in keep and not item.is_symlink() and item.is_dir() and re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,95}',item.name):
                    self.remove_runtime(item)

    @staticmethod
    def remove_runtime(folder: Path):
        # Remove only files this launcher installed; anything else written there survives.
        # Never through a link: folder itself (incl. a Windows junction) and every listed file must resolve inside it.
        try:
            real=folder.resolve(strict=True)
            if real!=folder.parent.resolve(strict=True)/folder.name:return
        except OSError:return
        try:files=validate_manifest(read_json(folder/'installed-manifest.json',None) or {})['files']
        except UpdateError:return
        for name in files:
            with contextlib.suppress(OSError):
                target=folder/name
                if not target.is_symlink() and target.is_file() and target.resolve(strict=True).is_relative_to(real):target.unlink()
        with contextlib.suppress(OSError):(folder/'installed-manifest.json').unlink()
        for current,dirs,_ in sorted(os.walk(folder),key=lambda x:-len(x[0])):
            with contextlib.suppress(OSError):Path(current).rmdir()

    def require_space(self, size):
        needed=size+16*1024*1024
        if shutil.disk_usage(self.root).free<needed:
            raise UpdateError(f'Not enough free disk space for the SST update: about {needed//(1024*1024)+1} MB is needed. Free some space and try again. Your installed build is unchanged.')

    def installed_ok(self):
        try:self.verify_entrypoint();return True
        except UpdateError:return False

    def update(self):
        if self.running_processes():raise UpdateError('Close Skyward Sword Together before updating. Saves and settings stay in place.')
        data=self.check(allow_fallback=True);release=data['release'];active=self.state.get('active')
        if active and active['id']==release['id']:
            if data['_fallback'] or self.installed_ok():
                self.verify_entrypoint();self.report('Using your installed build; the online channel could not be checked.' if data['_fallback'] else 'You have the latest available SST build.',100);return False
            self.report('Your installed build is damaged or incomplete; repairing it…',1)
        package=release.get('platforms',{}).get(self.platform) if isinstance(release.get('platforms'),dict) else None
        if not isinstance(package,dict):raise UpdateError('This release has no build for your operating system.')
        patches=package.get('patches',{})
        if not isinstance(patches,dict):raise UpdateError('Invalid patch metadata.')
        self.clean_interrupted()
        patch=patches.get(active['id']) if active and active['id']!=release['id'] and self.installed_ok() else None
        if isinstance(patch,dict):
            try:return self.install(data,{**package,**patch,'kind':'patch'})
            except UpdateError as exc:
                # A patch only fits one exact base build. A changed or different base gets the full package.
                self.report(f'The small update did not fit your installed build ({exc}); downloading the full update…',2)
        return self.install(data,package)

    def install(self, data, package):
        release=data['release'];active=self.state.get('active')
        try:return self._install(data,release,active,package)
        except UpdateError:raise
        except zipfile.BadZipFile as exc:raise UpdateError('The downloaded update is damaged. Your installed build is unchanged; try Update & Play again.') from exc
        except OSError as exc:
            if exc.errno==errno.ENOSPC:raise UpdateError('Not enough free disk space to install the SST update. Free some space and try again. Your installed build is unchanged.') from exc
            raise UpdateError(f'The update could not be completed. {update_error_text(exc)} Your installed build is unchanged; try Update & Play again.') from exc

    def _install(self, data, release, active, package):
        for key in ['manifest_sha256','sha256']:
            if not re.fullmatch(r'[0-9a-f]{64}',str(package.get(key,''))):raise UpdateError('Missing update checksum.')
        size=package.get('size')
        if type(size)!=int or not 0<size<=MAX_ARCHIVE:raise UpdateError('Invalid download size.')
        if not isinstance(package.get('manifest'),str) or not isinstance(package.get('url'),str):raise UpdateError('Invalid update location.')
        manifest=validate_manifest(fetch_json(location(package['manifest'],data['_source']),self.ca,package['manifest_sha256'],channel=data['_source']))
        if not isinstance(package.get('prefix',''),str) or '\\' in package.get('prefix',''):raise UpdateError('Invalid archive prefix.')
        if manifest.get('release_id')!=release['id'] or manifest.get('platform')!=self.platform:raise UpdateError('Update manifest version mismatch.')
        self.check_path_lengths(manifest['files'],release['id'])
        cache=self.root/'cache';cache.mkdir(exist_ok=True);archive=cache/(package['sha256']+'.zip')
        cached=archive.exists() and archive.stat().st_size==size and digest(archive)==package['sha256']
        if not cached:self.require_space(size)
        if not cached:
            temp=archive.with_suffix('.part');h=hashlib.sha256();total=0
            self.report('Downloading SST update…',2)
            try:
                try:
                    with open_source(location(package['url'],data['_source']),self.ca,channel=data['_source']) as src,temp.open('wb') as dst:
                        while chunk:=src.read(1024*1024):
                            total+=len(chunk)
                            if total>size:raise UpdateError('Download exceeds its declared size.')
                            dst.write(chunk);h.update(chunk);self.report('Downloading SST update…',2+int(65*total/size))
                        dst.flush();os.fsync(dst.fileno())
                except (OSError,http.client.HTTPException) as exc:
                    if getattr(exc,'errno',None)==errno.ENOSPC:raise
                    raise UpdateError('The download was interrupted. Your installed build is unchanged; try Update & Play again.') from exc
                if total!=size or h.hexdigest()!=package['sha256']:raise UpdateError('Download checksum failed. Your installed build is unchanged.')
                retry_locked(os.replace,temp,archive)
            finally:temp.unlink(missing_ok=True)
        versions=self.root/'versions';versions.mkdir(exist_ok=True);stage=Path(tempfile.mkdtemp(prefix='.staging-',dir=versions))
        final=versions/release['id']
        try:
            files=manifest['files'];self.report('Verifying and preparing the new version…',70)
            with zipfile.ZipFile(archive) as z:
                prefix=package.get('prefix','');members={};seen=set()
                for item in z.infolist():
                    if item.is_dir():continue
                    if prefix and not item.filename.startswith(prefix):raise UpdateError('Unexpected archive root.')
                    name=item.filename[len(prefix):] if prefix else item.filename;safe_name(name)
                    mode=(item.external_attr>>16)&0xffff
                    if stat.S_ISLNK(mode) or name.casefold() in seen:raise UpdateError('Unsafe or duplicate archive entry.')
                    seen.add(name.casefold());members[name]=item
                if package.get('kind','full')=='full' and set(members)!=set(files):raise UpdateError('Update archive and manifest disagree.')
                if not set(members)<=set(files):raise UpdateError('Unexpected update file.')
                self.require_space(sum(info.file_size for info in members.values()))
                base=self.active_dir() if active else None
                for index,(name,meta) in enumerate(files.items()):
                    target=stage/Path(name);target.parent.mkdir(parents=True,exist_ok=True)
                    if name in members:
                        info=members[name]
                        if info.file_size!=meta['size']:raise UpdateError('Expanded file size mismatch.')
                        # fsync before the folder is renamed into place: after power loss a
                        # published version must never hold empty or partial files.
                        with z.open(info) as src,target.open('xb') as dst:shutil.copyfileobj(src,dst,1024*1024);dst.flush();os.fsync(dst.fileno())
                    elif base and (base/name).is_file() and (base/name).stat().st_size==meta['size'] and digest(base/name)==meta['sha256']:
                        try:os.link(base/name,target)
                        except OSError:shutil.copy2(base/name,target)
                    else:raise UpdateError('This patch needs a full package for your installed build.')
                    if not target.is_file():raise UpdateError(f'{name} disappeared right after it was unpacked; antivirus software probably quarantined it. Restore it from quarantine or add the SST folder as an antivirus exclusion, then click Update & Play again. Your installed build is unchanged.')
                    if target.stat().st_size!=meta['size'] or digest(target)!=meta['sha256']:raise UpdateError('Installed file checksum mismatch.')
                    if os.name!='nt':target.chmod(runtime_file_mode(name,manifest['entrypoint']))
                    if index%100==0:self.report('Verifying the new version…',70+int(28*(index+1)/len(files)))
            atomic_json(stage/'installed-manifest.json',manifest)
            if final.exists() or final.is_symlink():
                # A complete, matching folder (left by an update interrupted before its
                # state was saved) is reused. A damaged one is moved aside and replaced.
                try:intact=final.is_dir() and not final.is_symlink() and read_json(final/'installed-manifest.json',None)==manifest
                except UpdateError:intact=False
                for name,meta in files.items():
                    if not intact:break
                    intact=(final/name).is_file() and digest(final/name)==meta['sha256']
                if not intact:
                    damaged=versions/f'.damaged-{release["id"]}-{secrets.token_hex(4)}';retry_locked(os.rename,final,damaged)
                    # Cleanup removes only manifest-listed files; a crash leftover without a readable
                    # manifest gets this release's list, or it would stay on disk forever.
                    if damaged.is_dir() and not damaged.is_symlink():
                        try:validate_manifest(read_json(damaged/'installed-manifest.json',None))
                        except UpdateError:
                            with contextlib.suppress(OSError):atomic_json(damaged/'installed-manifest.json',manifest)
                    try:retry_locked(os.rename,stage,final)
                    except OSError:
                        with contextlib.suppress(OSError):os.rename(damaged,final)  # keep the old files where the state record expects them
                        raise
            else:retry_locked(os.rename,stage,final)
            previous=self.state.get('previous') if active and active['id']==release['id'] else active
            next_state={'active':{**{k:release[k] for k in ['id','sequence','protocol']},'entrypoint':manifest['entrypoint']},'previous':previous}
            atomic_json(self.root/'launcher-state.json',next_state);self.state=next_state
            message='SST is updated. Your game files, saves and settings were preserved.'
            if active and active.get('protocol')!=release['protocol']:
                message+=f' This build uses co-op protocol {release["protocol"]} (was {active.get("protocol")}): friends must update too before you can play together.'
            self.prune(archive)
            self.report(message,100);return True
        finally:
            if stage.exists():shutil.rmtree(stage,ignore_errors=True)

    def check_path_lengths(self, files, release_id=None):
        """Refuse before downloading when Windows (without long paths) could not create every file."""
        limit=windows_path_limit(self.platform)
        if not limit or not files:return
        # Files are unpacked under versions\.staging-xxxxxxxx and then live under versions\<release id>;
        # Windows counts UTF-16 units, so a character outside the BMP (an emoji) takes two.
        folder=max('.staging-xxxxxxxx',str(release_id or ''),key=len)
        width=lambda text:len(text.encode('utf-16-le','surrogatepass'))//2
        needed=width(str(self.root/'versions')+'\\'+folder+'\\')+max(width(name) for name in [*files,'installed-manifest.json'])
        if needed>limit:
            raise UpdateError(f'The SST folder path is too long for Windows: the update needs paths of {needed} characters and Windows allows {limit}. '
                              f'{MOVE_HINT} Your installed build is unchanged.')

    def verify_entrypoint(self):
        folder=self.active_dir();manifest=read_json(folder/'installed-manifest.json',None)
        if not manifest:raise UpdateError('The installed SST build is incomplete (its file list is missing). Click Update & Play while connected to the internet to repair it.')
        validate_manifest(manifest);entry=manifest['entrypoint'];target=folder/entry
        if not target.exists():raise UpdateError(f'The SST program ({entry}) is missing from the installed build; antivirus software may have quarantined it. Restore it or add the SST folder as an antivirus exclusion, then click Update & Play to repair SST.')
        if not target.is_file() or digest(target)!=manifest['files'][entry]['sha256']:raise UpdateError('The installed SST program was changed or damaged. Click Update & Play while connected to the internet to repair it.')
        return target

    def rollback(self):
        if self.running_processes():raise UpdateError('Close SST before rolling back.')
        previous=self.state.get('previous')
        if not previous:raise UpdateError('There is no previous version yet.')
        old=self.state;self.state={'active':previous,'previous':old.get('active')}
        try:self.verify_entrypoint();atomic_json(self.root/'launcher-state.json',self.state)
        except Exception:self.state=old;raise
        self.report('The previous SST version is back. Saves and settings were not changed.',100)

    def play(self, setup=False):
        with self._online_lock:
            if self._closing:raise UpdateError('The launcher is closing.')
        if self.running_processes():raise UpdateError('SST is already running.')
        executable=self.verify_entrypoint();data=Path(self.config['data_dir']).expanduser().absolute()
        try:data.mkdir(parents=True,exist_ok=True)
        except OSError as exc:raise UpdateError(f'The save and settings folder could not be created. {explain_os_error(exc)} You can also choose another save and settings folder under Game folder & settings.') from exc
        env=dict(os.environ,LARECOMP_DATA_ROOT=str(data),SST_BUILD_JOBS=str(setup_jobs(self.config.get('setup_jobs',1))));game=self.config.get('game_dir','');args=[str(executable)]
        online=self.online
        if online:
            session_env=online.environment()
            if not session_env:raise UpdateError('The online room closed before SST could start. Create or join a room again.')
            env.update(session_env)
        if game:
            game_path=Path(game)
            problem=game_folder_problem(game_path)
            if problem:raise UpdateError(problem)
            library='skygame.dll' if self.platform.startswith('windows') else 'skygame.so'
            if not setup and (game_path/library).is_file():args.append('--play')
            args.append(str(game_path))
        if self.platform.startswith('linux') and shutil.which('clang'):env.setdefault('LARECOMP_CC',shutil.which('clang'))
        if self.platform.startswith('linux'):
            problem=linux_setup_problem(self.root,executable.parent,env)
            if problem and game and '--play' not in args:raise UpdateError(problem)
        with self._online_lock:
            if self._closing:raise UpdateError('The launcher is closing.')
            try:
                with (self.root/'game-launch.log').open('ab') as log:self._game_log_start=log.tell();self.game=subprocess.Popen(args,cwd=executable.parent,env=env,stdout=log,stderr=subprocess.STDOUT)
            except OSError as exc:
                if _winerror(exc)==193 or exc.errno==errno.ENOEXEC:raise UpdateError('The installed SST program is damaged or not a 64-bit Windows program. Click Update & Play to repair it.') from exc
                raise UpdateError(f'SST could not be started. {explain_os_error(exc)}') from exc
            self._game_exit_noted=False
        if '--play' in args:started='SST started.'
        elif game:started=(f'SST started. First-time setup builds the game code in the SST window with {env["SST_BUILD_JOBS"]} compiler(s); '
                           'this can take tens of minutes. Later starts reuse it.')
        else:started='SST started. Choose your prepared game folder in the SST window, or under Game folder & settings here.'
        self.report(started,100)

    def begin_shutdown(self):
        with self._online_lock:
            self._closing=True;self._online_epoch+=1

    def close_online(self, *, shutdown=False):
        with self._online_lock:
            if shutdown:self._closing=True
            self._online_epoch+=1
            online,self.online=self.online,None
        if online:online.close()

    def online_runtime(self):
        # Online code is shipped as checksum-verified runtime files, so existing
        # single-file launcher upgrades also receive all companion modules.
        import importlib.util
        folder=self.active_dir()/'online'
        manifest=read_json(self.active_dir()/'installed-manifest.json',{})
        for name in ['__init__.py','sst_online.py','sst_online_transport.py']:
            path=folder/name;expected=manifest.get('files',{}).get('online/'+name,{})
            if not path.is_file() or path.is_symlink() or digest(path)!=expected.get('sha256'):raise UpdateError('Update SST to a version with online rooms before joining.')
        for name in list(sys.modules):
            if name=='_sst_online_runtime' or name.startswith('_sst_online_runtime.'):del sys.modules[name]
        spec=importlib.util.spec_from_file_location('_sst_online_runtime',folder/'__init__.py',submodule_search_locations=[str(folder)])
        module=importlib.util.module_from_spec(spec);sys.modules[spec.name]=module;spec.loader.exec_module(module)
        return module

    def online_action(self, action, code=''):
        if not self.operation.acquire(False):raise UpdateError('Another launcher action is already running.')
        with self.mutex:self.status.update(busy=True,error=None,progress=0)
        try:
            with self._online_lock:
                if self._closing:raise UpdateError('The launcher is closing.')
                epoch=self._online_epoch
            self.log_event('Online '+str(action))
            if action=='leave':
                self.close_online();self.report('Online room closed. Your game can keep running offline.',100);self.log_event('Online room closed');return
            if action not in {'host','join'}:raise UpdateError('Unknown online action.')
            if self.running_processes():raise UpdateError('Close SST before starting a new online room, then use Host & Play or Join & Play.')
            if self.online:raise UpdateError('Leave the current online room first.')
            # A wrong game folder would stop the game right after the room opened; say so first.
            problem=game_folder_problem(Path(self.config['game_dir'])) if self.config.get('game_dir') else ''
            if problem:raise UpdateError(problem)
            service=self.config.get('room_service','')
            if not service:raise UpdateError('Online rooms are not set up yet. Add a room server address under Game folder & settings.')
            self.verify_entrypoint()
            helper=self.active_dir()/('sst-session-host.exe' if self.platform.startswith('windows') else 'sst-session-host')
            if action=='host':
                helper=self.verify_online_helper()
            module=self.online_runtime()
            lease=self.root/'online-sessions'/('sst-'+secrets.token_hex(16)+'.lease')
            online=module.OnlineSession(service,helper=helper,ca=self.ca if self.ca.is_file() else None,lease=lease)
            try:
                online.host() if action=='host' else online.join(code)
                with self._online_lock:
                    if self._closing or epoch!=self._online_epoch:
                        raise UpdateError('The online connection was cancelled before SST could start.')
                    # Commit the room and game launch together with respect to
                    # shutdown. A pending join cannot publish after cleanup.
                    self.online=online;self.play()
            except Exception:
                try:online.close()
                finally:
                    with self._online_lock:
                        if self.online is online:self.online=None
                raise
            self.report('Room created. Share the code with your friends.' if action=='host' else 'SST started. Connecting to the room…',100)
            if action=='join':
                # Remember the code exactly as the runtime joined it (full-width, pasted
                # invisible characters and dashes folded). Older runtimes lack the helper.
                normalize=getattr(getattr(module,'sst_online',None),'normalize_code',None)
                with contextlib.suppress(Exception):
                    joined=normalize(code) if callable(normalize) else ''.join(code.split()).replace('-','').upper() if isinstance(code,str) else ''
                    if isinstance(joined,str) and ROOM_CODE.fullmatch(joined):self.remember_session('room',joined)
            self.log_event('Online '+action+' ok')
        except Exception as exc:
            text=online_error_text(action,exc)
            with self.mutex:self.status.update(error=text,message=text)
            self.log_event('Online '+str(action)+' failed: '+text)
            if isinstance(exc,OSError):raise UpdateError(text) from exc
            raise
        finally:
            with self.mutex:self.status['busy']=False
            self.operation.release()

    def log_event(self, text):
        """Append one line to launcher.log (rotated at 256 KiB) for Save diagnostics; never fails an action."""
        with contextlib.suppress(OSError):
            log=self.root/'launcher.log'
            if log.is_file() and log.stat().st_size>256*1024:os.replace(log,self.root/'launcher.log.1')
            with log.open('a',encoding='utf-8') as f:f.write(time.strftime('%Y-%m-%d %H:%M:%S ')+str(text).replace('\n',' ')[:2000]+'\n')

    def diagnostics_folder(self, folder=''):
        if folder:
            if not isinstance(folder,str) or len(folder)>2048 or '\0' in folder:raise UpdateError('Invalid diagnostics folder.')
            chosen=Path(folder).expanduser().absolute()
            if not chosen.is_dir():raise UpdateError('Choose an existing folder for the diagnostics ZIP.')
            return chosen
        home=Path.home()
        onedrive=[Path(os.environ[k])/'Desktop' for k in ('OneDrive','OneDriveConsumer','OneDriveCommercial') if os.environ.get(k)]
        for candidate in (home/'Desktop',*onedrive,home/'OneDrive'/'Desktop',home/'Downloads'):
            if candidate.is_dir():return candidate
        return self.root

    def guard_candidates(self):
        here=Path(__file__).resolve().parent;found=[]
        with contextlib.suppress(UpdateError,OSError,AttributeError,TypeError):  # damaged manifest: not a candidate
            folder=self.active_dir();manifest=read_json(folder/'installed-manifest.json',{})
            path=folder/'online/package_guard.py';expected=manifest.get('files',{}).get('online/package_guard.py',{}) if isinstance(manifest,dict) else {}
            if path.is_file() and not path.is_symlink() and digest(path)==expected.get('sha256'):found.append(path)
        found.append(here/'package_guard.py')  # bundled beside the launcher by build_bundle.py
        # The unverified repo copy only counts in a source checkout (SOURCE-SHA256.json beside scripts/),
        # never for an installed launcher, where ../scripts is outside anything SST verified.
        marker=here.parent/'SOURCE-SHA256.json'
        if marker.is_file() and not marker.is_symlink():found.append(here.parent/'scripts/package_guard.py')
        return found

    def build_diagnostics(self, known_secrets=()):
        """Return (zip bytes, member names). Only named logs and records are read, never a folder walk."""
        try:state=read_json(self.root/'launcher-state.json',self.state) or {}
        except UpdateError:state=self.state  # a damaged record is exactly when a bug report is needed
        if not isinstance(state,dict):state={}
        active=state.get('active') if isinstance(state.get('active'),dict) else None
        tokens=set(known_secrets)
        with contextlib.suppress(Exception):
            session=read_json(self.root/'launcher-session.json',{})
            tokens.update(urllib.parse.parse_qs(urllib.parse.urlparse(session.get('url','')).fragment).get('token',[]))
        snap=self.snapshot();online=snap.get('online') or {}
        codes={online.get('code','')}
        with contextlib.suppress(Exception):codes.add(self.online.code)
        homes={str(Path.home()),os.environ.get('USERPROFILE',''),os.environ.get('HOME','')}
        redact=Redactor(tokens,codes,homes);files={};notes=[]
        runtime=None
        if active:
            with contextlib.suppress(UpdateError):runtime=self.active_dir()
        data=Path(str(self.config.get('data_dir') or '')).expanduser() if self.config.get('data_dir') else None
        # (zip folder, base folder, exact names or None for the newest *.log at the top of base)
        sources=[('launcher',self.root,['launcher.log','launcher.log.1','launcher-error.log']),
                 ('logs/launcher-root',self.root,['game-launch.log']),
                 ('logs/runtime',runtime,None),('logs/data',data,['skyrecomp.log','sst-netdiag.log','sst-netdiag.log.1'])]
        for zdir,base,names in sources:
            if base is None:notes.append(f'{zdir}: no folder (no runtime installed or no data folder set)');continue
            if not base.is_dir():notes.append(f'{zdir}: folder not found: {redact(str(base))}');continue
            if names is None:
                with contextlib.suppress(OSError):
                    logs=[p for p in base.glob('*.log') if p.is_file() and not p.is_symlink()]
                    names=[p.name for p in sorted(logs,key=lambda p:p.stat().st_mtime,reverse=True)[:DIAG_LOGS_PER_FOLDER]]
            found=False
            for name in names or []:
                path=base/name
                if diagnostics_excluded(name) or path.is_symlink() or not path.is_file():continue
                try:text=read_tail(path);modified=time.strftime('%Y-%m-%d %H:%M:%S',time.localtime(path.stat().st_mtime))
                except OSError as exc:notes.append(f'{zdir}/{name}: unreadable ({exc.strerror or exc})');continue
                except LogEncodingError as exc:notes.append(f'{zdir}/{name}: excluded, {exc}; it could not be redacted safely');continue
                files[f'{zdir}/{name}.txt']=f'# {name}, last modified {modified}\n'+redact(text);found=True
            if not found:notes.append(f'{zdir}: no logs found')
        manifest=None
        if runtime:
            with contextlib.suppress(UpdateError):manifest=read_json(runtime/'installed-manifest.json',None)
        if manifest:files['runtime/installed-manifest.json']=redact(json.dumps(manifest,indent=2))
        else:notes.append('runtime/installed-manifest.json: missing (no runtime installed?)')
        runtime_protocol=None
        if runtime:
            with contextlib.suppress(OSError,TypeError):runtime_protocol=int(re.search(r'^SST_PROTO\s*=\s*(\d+)',(runtime/'online/sst_online.py').read_text(encoding='utf-8'),re.M)[1])
        latest=snap.get('latest') if isinstance(snap.get('latest'),dict) else {}
        version={'app':APP_ID,'launcher_version':LAUNCHER_VERSION,'platform':self.platform,
                 'runtime':{k:active.get(k) for k in ('id','sequence','protocol','entrypoint')} if active else None,
                 'previous_runtime':{k:state['previous'].get(k) for k in ('id','sequence','protocol')} if isinstance(state.get('previous'),dict) else None,
                 'protocol':active.get('protocol') if active else None,'runtime_online_protocol':runtime_protocol,
                 'channel_latest':{k:latest.get(k) for k in ('id','sequence','protocol')} if latest else None,
                 'game_running':snap.get('running'),'created':time.strftime('%Y-%m-%d %H:%M:%S %z')}
        files['version.json']=redact(json.dumps(version,indent=2))
        status={k:snap.get(k) for k in ('message','error','progress','busy','running')}
        status['online']={k:online.get(k) for k in ('state','role','message','transport','code') if k in online}
        status['config']={k:snap.get('config',{}).get(k) for k in ('game_dir','data_dir','feed','room_service','setup_jobs')}
        files['launcher/status.json']=redact(json.dumps(status,indent=2))
        files['system.json']=redact(json.dumps(system_summary(),indent=2))
        summary=[f'Skyward Sword Together diagnostics, {version["created"]}',
                 f'Launcher {LAUNCHER_VERSION} on {self.platform}',
                 f'Runtime: {active["id"] if active else "none installed"}; co-op protocol {version["protocol"] if version["protocol"] is not None else "unknown"}',
                 'Redacted: home folders (~), PC names in network paths, emails, room codes, IP addresses (last octet kept), session tokens, passwords, cookies and URL user names.',
                 'Never included: saves, sst-backups, game files (romfs/exefs), game libraries (skygame*), skyrecomp.ini.',
                 'Network state changes are in logs/data/sst-netdiag.log; add the ESC -> Developer "Copy diagnostics" text for a live snapshot if asked.','',
                 'Included:',*('  '+name for name in sorted(files)),'','Notes:',*('  '+redact(n) for n in notes or ['none'])]
        files['summary.txt']=redact('\n'.join(summary)+'\n')
        for name in files:
            if diagnostics_excluded(name):raise UpdateError('Diagnostics were not saved: an excluded file was selected ('+name+').')
        buffer=io.BytesIO()
        with zipfile.ZipFile(buffer,'w',zipfile.ZIP_DEFLATED,compresslevel=6) as z:
            for name in sorted(files):
                info=zipfile.ZipInfo('SST-diagnostics/'+name,time.localtime()[:6]);info.compress_type=zipfile.ZIP_DEFLATED;info.external_attr=0o644<<16
                z.writestr(info,files[name].encode('utf-8'))
        return buffer.getvalue(),sorted(files)

    def save_diagnostics(self, folder='', known_secrets=()):
        """Write a redacted bug-report ZIP; refuse when package_guard blocks anything in it."""
        target=self.diagnostics_folder(folder)
        guard=load_package_guard(self.guard_candidates())
        self.log_event('Saving diagnostics')
        raw,names=self.build_diagnostics(known_secrets)
        scanner=guard.Scanner(pii='fail');scanner.scan_zip_file(io.BytesIO(raw),'diagnostics.zip!',0)
        blocking=[f for f in scanner.findings if f.blocking]
        if blocking:
            self.log_event(f'Diagnostics refused by the safety check ({len(blocking)} finding(s))')
            raise UpdateError('Diagnostics were not saved: the safety check blocked '+'; '.join(f'{f.location.split("!",1)[-1]}: {f.reason}' for f in blocking[:5]))
        stamp=time.strftime('%Y%m%d-%H%M%S');path=target/f'SST-diagnostics-{stamp}.zip';n=2
        while path.exists() or path.is_symlink():path=target/f'SST-diagnostics-{stamp}-{n}.zip';n+=1
        fd,temp=tempfile.mkstemp(prefix='.SST-diagnostics-',suffix='.part',dir=target)
        try:
            with os.fdopen(fd,'wb') as f:f.write(raw);f.flush();os.fsync(f.fileno())
            try:os.link(temp,path)  # never replaces an existing file
            except FileExistsError:raise
            except OSError:os.replace(temp,path)  # file systems without hard links
        except OSError as exc:raise UpdateError(f'Could not write the diagnostics ZIP ({exc.strerror or exc}).') from exc
        finally:
            with contextlib.suppress(OSError):os.unlink(temp)
        self.log_event(f'Diagnostics saved ({len(raw)} bytes, {len(names)} files)')
        self.report(f'Diagnostics saved to {path} ({len(raw)//1024+1} KB). Send this file with your bug report.')
        return {'path':str(path),'size':len(raw),'files':names}

    # ---- Restore a save backup ----
    def save_paths(self):
        """(data folder, save/save_0, sst-backups/save_0). Below the data folder nothing may be a link."""
        value=self.config.get('data_dir')
        if not value:raise UpdateError('Choose a save/settings folder first.')
        data=Path(value).expanduser().absolute()
        for part in ('save','save/save_0','sst-backups','sst-backups/save_0'):
            if _is_link(data/part):raise UpdateError(f'{part} in your save folder is a link; restore refuses to follow links.')
        return data,data/'save'/'save_0',data/'sst-backups'/'save_0'

    @staticmethod
    def _folder_files(folder, *, skip_not_save=True):
        """Regular files of a flat save/backup folder: {name: path}. Links or odd entries refuse the folder."""
        files={}
        with os.scandir(folder) as entries:
            for entry in entries:
                name=entry.name
                if _is_link(entry.path):raise UpdateError(f'{name} in {Path(folder).name} is a link; restore refuses to follow links.')
                if name.startswith('.'):continue  # staging and temp files (.partial-*, .sst-restore-*)
                if entry.is_dir(follow_symlinks=False):continue  # backups are flat; the game ignores subfolders
                if not entry.is_file(follow_symlinks=False):raise UpdateError(f'{name} in {Path(folder).name} is not a regular file.')
                if skip_not_save and name.lower() in BACKUP_NOT_SAVE:continue
                files[name]=Path(entry.path)
        return files

    def list_backups(self):
        """The finished backups, oldest first, with time, size and which one is the pre-co-op baseline."""
        _,save,root=self.save_paths();found=[]
        if root.is_dir():
            with os.scandir(root) as entries:
                for entry in entries:
                    if not BACKUP_NAME.fullmatch(entry.name):continue
                    item={'name':entry.name,'time':_backup_time(entry.name),'baseline':False}
                    if _is_link(entry.path) or not entry.is_dir(follow_symlinks=False):
                        item.update(usable=False,problem='This backup is a link or not a folder; it cannot be restored.',files=[],size=0)
                    else:
                        try:
                            files=self._folder_files(entry.path)
                            item.update(usable=bool(files),files=sorted(files),size=sum(p.stat().st_size for p in files.values()),
                                        world_capture=(Path(entry.path)/'unsaved-world.bin').is_file())
                            if not files:item['problem']='This backup holds no save files.'
                        except (OSError,UpdateError) as exc:item.update(usable=False,problem=str(exc),files=[],size=0)
                    found.append(item)
        found.sort(key=lambda x:x['name'])
        if found:
            # The game never prunes the backup named in .baseline (sst_backup.c); without a usable record, the oldest.
            mark=''
            with contextlib.suppress(OSError,ValueError):
                record=root/'.baseline'
                if record.is_file() and not _is_link(record):
                    with open(record,'rb') as f:mark=f.read(32).decode('ascii').strip()
            next((b for b in found if b['name']==mark),found[0])['baseline']=True
        return {'save_folder':str(save),'backup_folder':str(root),'backups':found}

    def _backup(self, root, name):
        """The backup folder chosen by name, looked up in a listing; client text never becomes a path."""
        if not isinstance(name,str) or not BACKUP_NAME.fullmatch(name):raise UpdateError('Choose a backup from the list.')
        if not root.is_dir():raise UpdateError('No backups were found.')
        with os.scandir(root) as entries:
            match=next((e for e in entries if e.name==name),None)
        if match is None:raise UpdateError('That backup no longer exists.')
        folder=root/match.name
        if _is_link(folder) or not folder.is_dir():raise UpdateError('That backup is a link or not a folder; restore refuses to follow links.')
        if folder.resolve(strict=True).parent!=root.resolve(strict=True):raise UpdateError('That backup is outside the backup folder.')
        return folder

    def _plan(self, name):
        data,save,root=self.save_paths();folder=self._backup(root,name)
        files=self._folder_files(folder)
        if not files:raise UpdateError('That backup holds no save files.')
        if save.exists() and not save.is_dir():raise UpdateError('save/save_0 is not a folder.')
        current=self._folder_files(save,skip_not_save=False) if save.is_dir() else {}
        plan=[]
        for fname,src in sorted(files.items()):
            size,sha=_hash_file(src);entry={'name':fname,'new_size':size,'new_sha256':sha}
            if fname in current:
                old_size,old_sha=_hash_file(current[fname]);entry.update(old_size=old_size,old_sha256=old_sha,action='unchanged' if old_sha==sha and old_size==size else 'replace')
            else:entry['action']='add'
            plan.append(entry)
        kept=sorted(n for n in current if n not in files)
        skipped=sorted(e.name for e in os.scandir(folder) if e.name.lower() in BACKUP_NOT_SAVE and e.is_file(follow_symlinks=False))
        return {'backup':name,'time':_backup_time(name),'save_folder':str(save),'files':plan,'kept':kept,'skipped':skipped}

    def restore_preview(self, name):
        """What restoring this backup would change; writes nothing."""
        return self._plan(name)

    def _safety_backup(self, save, root):
        """Copy save/save_0 to a new backup named after every existing one (so it never becomes the
        baseline the game keeps), through .partial-* staging and a verified rename, like the game does."""
        files=self._folder_files(save,skip_not_save=False) if save.is_dir() else {}
        if not files:return None
        root.mkdir(parents=True,exist_ok=True)
        if _is_link(root):raise UpdateError('The backup folder is a link; restore refuses to follow links.')
        names=[e.name for e in os.scandir(root) if BACKUP_NAME.fullmatch(e.name)]
        stamp=time.strftime('%Y%m%d-%H%M%S')
        newest=max((n[:15] for n in names),default='')
        if newest>stamp:stamp=newest  # clock behind the newest backup: stay after it
        used=[int(n[16:]) if len(n)==18 else 0 for n in names if n[:15]==stamp]
        nxt=max(used)+1 if used else 0
        if nxt>=100:raise UpdateError('Too many backups this second; try again.')
        name=stamp if nxt==0 else f'{stamp}-{nxt:02d}'
        staging=root/f'.partial-{name}-{os.getpid()}';staging.mkdir()
        try:
            for fname,src in files.items():
                size,sha=self._copy_verified(src,staging/fname,exclusive=True)
                if _hash_file(src)!=(size,sha):raise UpdateError(f'{fname} changed during the safety backup; close the game and try again.')
            _sync_dir(staging)
            final=root/name
            if final.exists() or _is_link(final):raise UpdateError('A backup with the same name appeared; try again.')
            os.rename(staging,final);_sync_dir(root)
        except BaseException:
            # Only the staging copy this call just made goes; the save and every backup stay.
            with contextlib.suppress(OSError):
                for p in staging.iterdir():p.unlink()
                staging.rmdir()
            raise
        return final

    def _copy_verified(self, src, dst, exclusive=False):
        """Copy src to dst (a new file), fsync, then read dst back and check size and sha256."""
        h=hashlib.sha256();size=0
        flags=os.O_RDONLY|getattr(os,'O_BINARY',0)|getattr(os,'O_NOFOLLOW',0)
        with os.fdopen(os.open(src,flags),'rb') as fin,open(dst,'xb' if exclusive else 'wb') as fout:
            if not stat.S_ISREG(os.fstat(fin.fileno()).st_mode):raise UpdateError(f'{Path(src).name} is not a regular file.')
            while chunk:=fin.read(1024*1024):self._write_chunk(fout,chunk);h.update(chunk);size+=len(chunk)
            fout.flush();os.fsync(fout.fileno())
        if _hash_file(dst)!=(size,h.hexdigest()):raise UpdateError(f'The copy of {Path(src).name} did not verify.')
        return size,h.hexdigest()

    @staticmethod
    def _write_chunk(f, chunk):f.write(chunk)  # separate so tests can fail a copy part-way

    def restore_backup(self, name, confirm=False):
        """Restore one backup's save files into save/save_0 after a fresh safety backup.

        Every file is staged and verified before any is replaced; unsaved-world.bin and the outage carry are never copied;
        files the backup does not have are kept; nothing is deleted."""
        if confirm is not True:raise UpdateError('Confirm the restore first.')
        if not self.operation.acquire(False):raise UpdateError('Another launcher action is already running.')
        with self.mutex:self.status.update(busy=True,error=None,progress=0)
        temps=[]
        try:
            if self.running_processes():raise UpdateError('Close Skyward Sword Together before restoring a backup. Nothing was changed.')
            self.log_event(f'Restore backup {name}')
            plan=self._plan(name);_,save,root=self.save_paths();folder=self._backup(root,name)
            changes=[f for f in plan['files'] if f['action']!='unchanged']
            if not changes:
                self.report(f'Your save already matches the backup from {plan["time"]}. Nothing was changed.',100)
                return {**plan,'safety_backup':None,'changed':False}
            self.report('Making a safety backup of your current save…',10)
            safety=self._safety_backup(save,root)
            save.mkdir(parents=True,exist_ok=True)
            if _is_link(save):raise UpdateError('save/save_0 is a link; restore refuses to follow links.')
            self.report('Copying and verifying the backup files…',40)
            staged=[]
            for f in changes:
                fd,temp=tempfile.mkstemp(prefix='.sst-restore-',suffix='.tmp',dir=save);os.close(fd);temps.append(temp)
                size,sha=self._copy_verified(folder/f['name'],temp)
                if (size,sha)!=(f['new_size'],f['new_sha256']):raise UpdateError(f'{f["name"]} in the backup changed during the restore. Nothing was replaced.')
                staged.append((temp,save/f['name'],f))
            # Last check before anything is replaced: the game must still be closed and the
            # destinations must still be what the plan saw (no links, no new files).
            if self.running_processes():raise UpdateError('The game was started during the restore. Nothing was replaced.')
            for _,target,f in staged:
                if _is_link(target):raise UpdateError(f'{f["name"]} in your save folder is a link. Nothing was replaced.')
                now=_hash_file(target) if target.exists() else None
                was=(f['old_size'],f['old_sha256']) if 'old_sha256' in f else None
                if now!=was:raise UpdateError(f'{f["name"]} changed during the restore. Nothing was replaced.')
            self.report('Replacing save files…',80);done=[]
            try:
                for temp,target,f in staged:os.replace(temp,target);temps.remove(temp);done.append(f['name'])
            except OSError as exc:
                raise UpdateError(f'The restore stopped after {", ".join(done) or "no files"} ({exc.strerror or exc}). '
                                  f'Your previous save is in {safety}.') from exc
            _sync_dir(save)
            for _,target,f in staged:
                try:ok=_hash_file(target)==(f['new_size'],f['new_sha256'])
                except OSError:ok=False
                if not ok:raise UpdateError(f'{f["name"]} did not verify after the restore. Your previous save is in {safety}.')
            result={**plan,'safety_backup':str(safety) if safety else None,'changed':True}
            self.report(f'Restored the backup from {plan["time"]}: '+', '.join(f'{f["name"]} {"replaced" if f["action"]=="replace" else "added"}' for f in changes)
                        +(f'. Your previous save was kept in {safety}.' if safety else '.'),100)
            self.log_event('Restore done: '+', '.join(f'{f["name"]} {f["action"]}' for f in changes)+f'; safety backup {safety}')
            return result
        except Exception as exc:
            with self.mutex:self.status.update(error=str(exc),message=str(exc))
            self.log_event(f'Restore {name} failed: {exc}')
            if isinstance(exc,OSError):raise UpdateError(f'The restore failed ({exc.strerror or exc}). Your save was not replaced.') from exc
            raise
        finally:
            for temp in temps:  # only the temp copies this call created
                with contextlib.suppress(OSError):os.unlink(temp)
            with self.mutex:self.status['busy']=False
            self.operation.release()

    def verify_online_helper(self):
        helper=self.active_dir()/('sst-session-host.exe' if self.platform.startswith('windows') else 'sst-session-host')
        manifest=read_json(self.active_dir()/'installed-manifest.json',{})
        expected=manifest.get('files',{}).get(helper.name,{})
        if helper.is_symlink() or not helper.is_file() or helper.stat().st_size!=expected.get('size') or digest(helper)!=expected.get('sha256'):
            raise UpdateError('Update SST to a version with online rooms before hosting.')
        # Launcher4 installed every companion as0644. Repair this exact verified
        # helper when a Launcher5 upgrade reuses an already installed runtime.
        if self.platform.startswith('linux') and os.name!='nt':helper.chmod(0o755)
        return helper

    def run(self, action):
        if not self.operation.acquire(False):raise UpdateError('Another launcher action is already running.')
        with self.mutex:self.status.update(busy=True,error=None,progress=0)
        note=''
        try:
            with self.install_lock():
                if self.online and action in {'update','update-play','rollback','setup'}:raise UpdateError('Leave the online room before updating or changing the SST version.')
                note=self.load_state()
                if note:
                    with self.mutex:self.status.update(error=note,message=note)
                if action=='check':self.report(self.check_summary(self.check()),100)
                elif action in {'update','update-play'}:
                    self.update()
                    if action=='update-play':self.play()
                elif action=='play':self.play()
                elif action=='setup':self.play(True)
                elif action=='rollback':self.rollback()
                else:raise UpdateError('Unknown action.')
            self.log_event(f'Action {action}: {self.status.get("message","")}')
        except Exception as exc:
            text=user_message(exc)
            if note:text=f'{note} {text}'  # the reason the install record is gone stays visible
            with self.mutex:self.status['error']=text;self.status['message']=text
            self.log_event(f'Action {action} failed: {text}')
            if isinstance(exc,OSError):raise UpdateError(text) from exc
            raise
        finally:
            with self.mutex:self.status['busy']=False
            self.operation.release()

def choose_folder():
    if os.name=='nt':
        class Browse(ctypes.Structure):
            _fields_=[('owner',ctypes.c_void_p),('root',ctypes.c_void_p),('display',ctypes.c_wchar_p),('title',ctypes.c_wchar_p),('flags',ctypes.c_uint),('callback',ctypes.c_void_p),('param',ctypes.c_ssize_t),('image',ctypes.c_int)]
        shell=ctypes.WinDLL('shell32');ole=ctypes.WinDLL('ole32');ole.CoInitialize(None)
        try:
            display=ctypes.create_unicode_buffer(32768);info=Browse(None,None,ctypes.cast(display,ctypes.c_wchar_p),'Choose a folder',0x41,None,0,0)
            shell.SHBrowseForFolderW.restype=ctypes.c_void_p;p=shell.SHBrowseForFolderW(ctypes.byref(info))
            if not p:return ''
            try:
                result=ctypes.create_unicode_buffer(32768)
                if not shell.SHGetPathFromIDListEx(ctypes.c_void_p(p),result,len(result),0):raise UpdateError('Could not read that folder path.')
                return result.value
            finally:ole.CoTaskMemFree(ctypes.c_void_p(p))
        finally:ole.CoUninitialize()
    import tkinter as tk
    from tkinter import filedialog
    root=tk.Tk();root.withdraw()
    try:return filedialog.askdirectory(title='Choose a folder')
    finally:root.destroy()

class Server(http.server.ThreadingHTTPServer):
    daemon_threads=True
    def __init__(self,address,app):
        self.app=app;self.token=secrets.token_urlsafe(32);super().__init__(address,Handler)

class Handler(http.server.BaseHTTPRequestHandler):
    timeout=30  # a stalled or trickling client cannot hold a handler thread forever
    def log_message(self,*args):pass
    def handle_one_request(self):
        # Last line of defence: an unexpected error answers 500 without any traceback text.
        try:super().handle_one_request()
        except (OSError,http.client.HTTPException):self.close_connection=True
        except Exception as exc:
            self.close_connection=True
            with contextlib.suppress(Exception):self.server.app.log_event(f'Local API error: {type(exc).__name__}')
            with contextlib.suppress(Exception):self.send(500,{'error':'The launcher hit an internal error. Save diagnostics and report it.'})
    def send(self,status,data,kind='application/json'):
        raw=data if isinstance(data,bytes) else finite_dumps(data).encode();self.send_response(status)
        self.send_header('Content-Type',kind);self.send_header('Content-Length',str(len(raw)));self.send_header('Cache-Control','no-store')
        self.send_header('X-Content-Type-Options','nosniff');self.send_header('X-Frame-Options','DENY');self.end_headers();self.wfile.write(raw)
    def authorized(self):
        host=f'127.0.0.1:{self.server.server_port}';origin=self.headers.get('Origin')
        if any(len(self.headers.get_all(name) or ())>1 for name in ('Host','Origin','Authorization')):return False
        return self.headers.get('Host')==host and (not origin or origin==f'http://{host}') and hmac.compare_digest(self.headers.get('Authorization','').encode('utf-8','surrogateescape'), ('Bearer '+self.server.token).encode())
    def do_GET(self):
        if self.headers.get('Host')!=f'127.0.0.1:{self.server.server_port}':self.send(403,{'error':'Invalid host'});return
        if self.path=='/':
            self.send(200,UI.encode(),'text/html; charset=utf-8');return
        if not self.authorized():self.send(403,{'error':'Open the launcher shortcut to authorize this local window.'});return
        if self.path=='/api/status':self.send(200,self.server.app.snapshot())
        elif self.path=='/api/backups':
            try:self.send(200,self.server.app.list_backups())
            except (OSError,UpdateError) as exc:self.send(400,{'error':user_message(exc)})
        else:self.send(404,{'error':'Not found'})
    def do_POST(self):
        if not self.authorized():self.send(403,{'error':'Unauthorized'});return
        try:
            size=int(self.headers.get('Content-Length','0'))
            if not 0<=size<=16384:raise UpdateError('Request too large.')
            data=json.loads(self.rfile.read(size) or b'{}')
            if not isinstance(data,dict):raise UpdateError('Invalid request.')
            if self.path=='/api/config':self.server.app.save_config(data);self.send(200,{'ok':True})
            elif self.path=='/api/browse':self.send(200,{'path':choose_folder()})
            elif self.path=='/api/diagnostics':
                folder=data.get('folder','')
                if not isinstance(folder,str):raise UpdateError('Invalid diagnostics folder.')
                self.send(200,self.server.app.save_diagnostics(folder,known_secrets=[self.server.token]))
            elif self.path in ('/api/restore-preview','/api/restore'):
                name=data.get('backup')
                if not isinstance(name,str):raise UpdateError('Choose a backup from the list.')
                if self.path=='/api/restore-preview':self.send(200,self.server.app.restore_preview(name))
                else:self.send(200,self.server.app.restore_backup(name,confirm=data.get('confirm') is True))
            elif self.path=='/api/action':
                action=data.get('action')
                if not isinstance(action,str) or action not in {'check','update','update-play','play','setup','rollback'}:raise UpdateError('Unknown action.')
                def work():
                    try:self.server.app.run(action)
                    except Exception:pass
                threading.Thread(target=work,daemon=True).start();self.send(202,{'ok':True})
            elif self.path=='/api/online':
                action=data.get('action');code=data.get('code','')
                if not isinstance(action,str) or action not in {'host','join','leave'} or not isinstance(code,str):raise UpdateError('Invalid online action.')
                def online_work():
                    try:self.server.app.online_action(action,code)
                    except Exception:pass
                threading.Thread(target=online_work,daemon=True).start();self.send(202,{'ok':True})
            elif self.path in ('/api/network-check','/api/recent','/api/ui'):
                # Answered in place: a refused test must not overwrite the launcher's own status line.
                try:
                    if self.path=='/api/network-check':
                        fields=[data.get(k,'') for k in ('address','room','team')]
                        if not all(isinstance(v,str) for v in fields):raise UpdateError('Invalid connection test.')
                        self.send(200,self.server.app.network_check(*fields))
                    elif self.path=='/api/ui':self.send(200,{'ui_open':self.server.app.set_ui_open(data.get('section'),data.get('open'))})
                    elif data.get('action')=='forget' and isinstance(data.get('id'),str):self.send(200,{'recent':self.server.app.forget_session(data['id'])})
                    elif data.get('action')=='clear':self.send(200,{'recent':self.server.app.forget_session(None)})
                    else:raise UpdateError('Invalid recent sessions action.')
                except (ValueError,UpdateError,OSError) as exc:self.send(400,{'error':user_message(exc)})
            elif self.path=='/api/quit':
                self.server.app.begin_shutdown()
                try:self.send(200,{'ok':True})
                finally:threading.Thread(target=self.server.shutdown,daemon=True).start()
            else:self.send(404,{'error':'Not found'})
        except (ValueError,UpdateError,OSError,RecursionError) as exc:  # RecursionError: JSON nested too deeply
            if isinstance(exc,RecursionError):exc=UpdateError('Invalid request.')
            text=user_message(exc)
            with self.server.app.mutex:
                # Echo the error on the idle status line; never overwrite a running action's progress.
                if not self.server.app.status['busy']:self.server.app.status.update(error=text,message=text)
            self.send(400,{'error':text})

UI = r'''<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Skyward Sword Together · Update & Play</title>
<style>:root{color-scheme:dark;font-family:system-ui,sans-serif;background:#101b22;color:#ecf3ee}*,*::before,*::after{box-sizing:border-box}
body{max-width:860px;margin:4vh auto;padding:20px;overflow-wrap:anywhere}small,.muted{color:#aebfb7}h1{font-size:clamp(26px,5vw,42px);margin:.3em 0}h2{font-size:22px;margin:0 0 8px}
header{border-left:4px solid #c7b272;padding-left:20px}main{margin-top:24px;display:grid;gap:16px;grid-template-columns:minmax(0,1fr)}
.card{background:#1a2a30;border:1px solid #3b4e50;border-radius:16px;padding:20px 22px;min-width:0}
button{border:1px solid #61766f;background:#243b41;color:#fff;border-radius:10px;padding:12px 18px;cursor:pointer;font:inherit;font-weight:650}
button.primary{background:#c6b67f;color:#172328;border:1px solid #c6b67f;font-size:19px;padding:15px 26px}
button:disabled{opacity:.5;cursor:not-allowed}
button:focus-visible,summary:focus-visible,input:focus-visible,select:focus-visible,a:focus-visible{outline:3px solid #ffe08a;outline-offset:3px}
.row{display:flex;flex-wrap:wrap;gap:10px;align-items:center;margin:12px 0}.row>input{flex:1 1 200px;width:auto;min-width:0;margin:0}
progress{width:100%;height:14px;accent-color:#c6b67f}
input,select{width:100%;max-width:100%;background:#101b22;color:#eaf1ed;border:1px solid #4c6263;border-radius:8px;padding:11px;font:inherit;margin:4px 0 12px}
input[aria-invalid=true]{border-color:#ff8f7a}
label{display:block;color:#cbd8d1;font-weight:600;margin-top:6px}.field{flex:1 1 200px;min-width:0}.field input{margin:4px 0 0}
details.card>summary{cursor:pointer;font-size:19px;font-weight:650;padding:2px 0}details.card[open]>summary{margin-bottom:10px}
.error{color:#ffb5a7}.reason{color:#e9d9a3;margin:6px 0}
table{width:100%;border-collapse:collapse;margin:10px 0;table-layout:fixed}td,th{text-align:left;padding:6px 8px;border-bottom:1px solid #3b4e50;font-size:14px;vertical-align:top}td button{padding:7px 12px;margin:2px 0}
.badge{border:1px solid #c7b272;color:#dacb97;border-radius:10px;padding:2px 8px;font-size:12px;margin-left:6px;white-space:nowrap}
.pill{border:1px solid #526963;border-radius:18px;padding:5px 11px;font-size:13px}
footer{font-size:13px;margin-top:22px;color:#acbbb7;display:flex;flex-wrap:wrap;gap:12px;align-items:center;justify-content:space-between}a{color:#dacb97}
pre.check{white-space:pre-wrap;overflow-wrap:anywhere;background:#101b22;border:1px solid #3b4e50;border-radius:8px;padding:10px;margin:6px 0}
[hidden]{display:none!important}</style>
<header><small>SKYWARD SWORD TOGETHER</small><h1>Update once. Play together.</h1><p class="muted">Your game files and saves stay on your PC. The launcher keeps SST up to date.</p></header>
<main>
<section class="card" id="status-card" aria-label="Launcher status"><div class="row"><span class="pill" id="version">SST not installed yet</span><span class="pill" id="protocol" title="Friends need the same co-op protocol number">Testing build</span><span class="pill" id="launcher">Launcher</span></div>
<p id="message" role="status" aria-live="polite">Connecting to the launcher…</p><progress id="progress" max="100" value="0" aria-label="Progress"></progress></section>

<section class="card" id="play" aria-labelledby="play-h" data-errors="play-error"><h2 id="play-h">Play</h2>
<div class="row"><button class="primary" data-action="update-play" aria-describedby="play-reason">Update &amp; Play</button><button data-action="play" aria-describedby="play-reason">Play without updating</button></div>
<p id="play-reason" class="reason" hidden></p><p id="play-error" class="error" role="alert" hidden></p>
<p class="muted" id="notes">First time? Open <b>Game folder &amp; settings</b> below and choose your prepared Skyward Sword HD 1.0.0 game folder. Game files are not included.</p></section>

<section class="card" id="together" aria-labelledby="together-h" data-errors="online-error"><h2 id="together-h">Play together online</h2>
<p class="muted">Host a room and send the room code to your friends, or type a friend's room code and join. No router setup or VPN. Host or join before the game starts.</p>
<div class="row"><button class="primary" data-online="host" aria-describedby="online-reason">Host &amp; Play</button></div>
<label for="room-code">Room code from a friend</label>
<div class="row"><input id="room-code" maxlength="40" placeholder="For example K7QM3X" autocomplete="off" autocapitalize="characters" spellcheck="false" aria-describedby="online-error online-reason"><button class="primary" data-online="join" aria-describedby="online-reason">Join &amp; Play</button><button data-online="leave">Leave room</button></div>
<p id="online-reason" class="reason" hidden></p><p id="online-error" class="error" role="alert" hidden></p>
<p id="online-status" class="muted" aria-live="polite">Online rooms are not set up yet.</p>
<p class="muted">Closing the launcher closes its room. You can close this browser tab and keep the launcher running.</p></section>

<details class="card" id="recent-box" data-remember data-errors="recent-error"><summary>Recent sessions</summary>
<p class="muted">Room codes you joined and addresses that passed <b>Test connection</b>. Only the room code or address and the time are kept, in the launcher settings. No names, room names, team names or passwords.</p>
<p id="recent-empty" class="muted">Nothing here yet.</p>
<table id="recent" hidden><thead><tr><th scope="col">Room code or address</th><th scope="col">When</th><th scope="col">Actions</th></tr></thead><tbody></tbody></table>
<div class="row"><button id="recent-clear" hidden>Clear list</button></div><p id="recent-error" class="error" role="alert" hidden></p></details>

<details class="card" id="direct-box" data-remember><summary>Connect by address (advanced)</summary>
<p class="muted">For a friend who hosts from the game with <b>Host game</b> under ESC → Multiplayer, or through a relay. Test the address here, then type the same address, room name and team name into the game under ESC → Multiplayer (fields Host address, Room and Team). The test also works while the game is running.</p>
<div class="row"><div class="field" style="flex:2 1 240px"><label for="direct-address">Address (host:port)</label><input id="direct-address" placeholder="For example 203.0.113.5:7623" maxlength="300" autocomplete="off" spellcheck="false"></div>
<div class="field"><label for="direct-room">Room name (optional)</label><input id="direct-room" placeholder="Blank means public" maxlength="63" autocomplete="off"></div>
<div class="field"><label for="direct-team">Team name (optional)</label><input id="direct-team" placeholder="Blank means none" maxlength="63" autocomplete="off"></div></div>
<div class="row"><button id="net-check" aria-describedby="net-check-result">Test connection</button></div><div id="net-check-result" class="muted" aria-live="polite"></div></details>

<details class="card" id="problem-box" data-remember><summary>Report a problem</summary>
<p class="muted"><b>Save diagnostics</b> makes one ZIP file with the latest game and launcher logs, your SST version and basic PC info (system, memory, graphics card). Home folders, emails, room codes, IP addresses and session keys are removed. Saves and game files are never included. Nothing is uploaded; send the ZIP yourself.</p>
<label for="diag-folder">Where to save the ZIP</label><div class="row"><input id="diag-folder" placeholder="Blank: your Desktop or Downloads folder" autocomplete="off"><button id="browse-diag" aria-label="Browse for where to save the ZIP">Browse…</button><button id="diagnostics">Save diagnostics</button></div><p id="diag-result" class="muted" aria-live="polite"></p></details>

<details class="card" id="restore-box" data-remember><summary>Restore a save backup</summary>
<p class="muted">SST copies your save before co-op progress is first written into it. Pick a backup to put those save files back. The launcher first backs up your current save, copies only save files (never unsaved-world.bin or the outage carry), checks every copy and deletes nothing. Close the game first.</p>
<div class="row"><button id="backups-load">Show backups</button></div>
<table id="backups" hidden><thead><tr><th scope="col">Time</th><th scope="col">Size</th><th scope="col">Files</th><th scope="col">Action</th></tr></thead><tbody></tbody></table><p id="backups-note" class="muted"></p><p id="restore-result" class="muted" aria-live="polite"></p></details>

<details class="card" id="settings" data-remember data-errors="settings-error"><summary>Game folder &amp; settings</summary>
<p class="muted">Choose these once. To keep an older SST save, choose its existing folder (the one with skyrecomp.ini and save/ inside) as the save and settings folder.</p>
<label for="game_dir">Prepared game folder</label><div class="row"><input id="game_dir" placeholder="Folder with exefs/ and romfs.bin inside" aria-describedby="game-dir-problem"><button id="browse-game" aria-label="Browse for the prepared game folder">Browse…</button></div><p id="game-dir-problem" class="reason" hidden></p>
<label for="data_dir">Save and settings folder</label><div class="row"><input id="data_dir"><button id="browse-data" aria-label="Browse for the save and settings folder">Browse…</button></div>
<label for="setup_jobs">First-time setup speed</label><select id="setup_jobs" aria-describedby="jobs-help"><option value="1">Low memory: 1 compiler (default)</option><option value="2">Faster: 2 compilers</option><option value="4">Faster: 4 compilers</option><option value="8">8 compilers (advanced)</option></select><p class="muted" id="jobs-help">More compilers use more processor power and memory. Good starting points: 8 GB memory → 1, 16 GB → 2, 32 GB or more → 4. With 32 GB or more, at least 8 processor threads and plenty of free memory, you can try 8. Lower it if your PC runs out of memory. Save before opening game setup. Changes apply the next time SST starts; finished parts are reused on normal launches.</p>
<label for="feed">Update address</label><input id="feed" spellcheck="false" aria-describedby="feed-help"><p class="muted" id="feed-help">Where the launcher looks for SST updates. Leave it as it is unless the SST team tells you otherwise.</p>
<label for="room_service">Room server address</label><input id="room_service" placeholder="https://SST-service.workers.dev" spellcheck="false" aria-describedby="room-service-help"><p class="muted" id="room-service-help">Needed for room codes (Host &amp; Play and Join &amp; Play).</p>
<div class="row"><button id="save">Save settings</button><button data-action="check" aria-describedby="settings-reason">Check for updates</button><button data-action="update" aria-describedby="settings-reason">Update only</button><button data-action="setup" aria-describedby="settings-reason">Open game setup</button><button data-action="rollback" aria-describedby="settings-reason">Go back to previous version</button></div>
<p id="settings-reason" class="reason" hidden></p><p id="settings-error" class="error" role="alert" hidden></p>
<p class="muted">Going back changes the SST version only. It never restores or deletes your saves. Friends should use the same SST version and co-op protocol.</p></details>
</main>
<footer><span>This is an experimental co-op build. Boss and miniboss sync stays off.</span><button id="quit">Close launcher</button></footer>
<script>
const token=new URLSearchParams(location.hash.slice(1)).get('token')||'';let populated=false;const $=x=>document.getElementById(x);
const FIELDS=['game_dir','data_dir','feed','setup_jobs','room_service'];const fields=()=>Object.fromEntries(FIELDS.map(k=>[k,$(k).value]));
const BUSY='Please wait: an update or another launcher task is still running (see the status at the top).',RUNNING='Game is running. Close the game to use this.';
async function api(path,body){const r=await fetch('/api/'+path,{method:body?'POST':'GET',headers:{'Authorization':'Bearer '+token,...(body?{'Content-Type':'application/json'}:{})},body:body?JSON.stringify(body):undefined});const d=await r.json();if(!r.ok)throw Error(d.error||'Request failed');return d}
function error(e){$('message').textContent=e.message;$('message').className='error'}
function say(id,text){const el=$(id);el.textContent=text||'';el.hidden=!text}
const errorBox=el=>{const s=el.closest('[data-errors]');return s?s.dataset.errors:''};
function fail(el,e){const id=errorBox(el);if(id)say(id,e.message);else error(e)}
function clearFor(el){const id=errorBox(el);if(id)say(id,'')}
function setOff(b,reason){b.disabled=!!reason;if(reason)b.title=reason;else b.removeAttribute('title')}
// Fold-out sections remember their state in the launcher settings (the port changes on every start,
// so browser storage is only a fallback). known[] holds the last state set or saved, so applying a
// remembered state is not saved back (toggle events arrive later, after the change).
const known={},folds=[...document.querySelectorAll('details[data-remember]')];
function setFold(d,v){known[d.id]=v;d.open=v}
for(const d of folds){let v=null;try{v=localStorage.getItem('sst.open.'+d.id)}catch(e){}if(v!==null)setFold(d,v==='1');d.addEventListener('toggle',()=>{if(known[d.id]===d.open)return;known[d.id]=d.open;try{localStorage.setItem('sst.open.'+d.id,d.open?'1':'0')}catch(e){}api('ui',{section:d.id,open:d.open}).catch(()=>{})})}
// Update, play and room actions finish in the background; their failure arrives as the status error
// and is also shown beside the button that started it.
let lastBox='',mirrored=false,roomOpen=false;function started(b){if(lastBox)say(lastBox,'');lastBox=errorBox(b);mirrored=false}
async function refresh(){try{const d=await api('status');
$('version').textContent=d.active?'SST '+d.active.id:'SST not installed yet';$('protocol').textContent=d.active?'Co-op protocol '+d.active.protocol:'Testing build';$('launcher').textContent='Launcher '+d.launcher_version;
$('message').textContent=d.message;$('message').className=d.error?'error':'';$('progress').value=d.progress;
const why=d.running?RUNNING:d.busy?BUSY:'';
document.querySelectorAll('[data-action]').forEach(b=>setOff(b,why));say('play-reason',why);say('settings-reason',why);
const online=d.online||{},onlineWhy=d.busy?BUSY:d.running?'Game is running. Close the game, then host or join a room before starting it.':d.config.room_service?'':'Online rooms are not set up yet. Add a room server address under Game folder & settings.';
document.querySelectorAll('[data-online]').forEach(b=>setOff(b,b.dataset.online==='leave'?(d.busy?BUSY:''):onlineWhy));say('online-reason',onlineWhy);
$('online-status').textContent=online.state==='error'?online.message:online.code?('Room code '+online.code+' · '+(online.message||online.state)):(d.config.room_service?'Ready to host or join a room.':'Online rooms are not set up yet.');
roomOpen=!!online.code;renderRecent(d,onlineWhy);say('game-dir-problem',d.game_dir_problem||'');$('game_dir').setAttribute('aria-invalid',d.game_dir_problem?'true':'false');
if(lastBox&&!d.busy){if(d.error){say(lastBox,d.error);mirrored=true}else if(mirrored){say(lastBox,'');mirrored=false}}
if(!populated){for(const k of FIELDS)$(k).value=d.config[k]||'';populated=true;const saved=d.ui_open||{};for(const f of folds)if(typeof saved[f.id]==='boolean')setFold(f,saved[f.id]);if(!d.config.game_dir||d.game_dir_problem)setFold($('settings'),true)}}catch(e){error(e)}}
document.querySelectorAll('[data-action]').forEach(b=>b.addEventListener('click',async()=>{started(b);try{await api('config',fields());await api('action',{action:b.dataset.action});setTimeout(refresh,100)}catch(e){fail(b,e)}}));
$('save').addEventListener('click',async()=>{const b=$('save');clearFor(b);try{await api('config',fields());$('message').textContent='Settings saved.';$('message').className=''}catch(e){fail(b,e)}});
for(const [id,key]of[['browse-game','game_dir'],['browse-data','data_dir']])$(id).addEventListener('click',async()=>{const b=$(id);clearFor(b);try{const d=await api('browse',{});if(d.path){$(key).value=d.path;await api('config',{[key]:d.path})}}catch(e){fail(b,e)}});
const code=$('room-code');
async function onlineAction(b){started(b);code.removeAttribute('aria-invalid');try{if(b.dataset.online!=='leave')await api('config',fields());await api('online',{action:b.dataset.online,code:code.value.trim().toUpperCase()});setTimeout(refresh,100)}catch(e){fail(b,e);if(b.dataset.online==='join'){code.setAttribute('aria-invalid','true');code.focus()}}}
document.querySelectorAll('[data-online]').forEach(b=>b.addEventListener('click',()=>onlineAction(b)));
code.addEventListener('input',()=>code.removeAttribute('aria-invalid'));
code.addEventListener('keydown',e=>{const j=document.querySelector('[data-online="join"]');if(e.key==='Enter'&&!j.disabled){e.preventDefault();j.click()}});
for(const id of['direct-address','direct-room','direct-team'])$(id).addEventListener('keydown',e=>{if(e.key==='Enter'&&!$('net-check').disabled){e.preventDefault();$('net-check').click()}});
let recentShown='';const ago=s=>s<90?'just now':s<5400?Math.round(s/60)+' min ago':s<172800?Math.round(s/3600)+' hours ago':Math.round(s/86400)+' days ago';
function renderRecent(d,offWhy){const list=d.recent||[];const key=JSON.stringify(list.map(e=>[e.id,Math.floor(e.age/60),e.expired]))+offWhy;if(key===recentShown)return;recentShown=key;const body=$('recent').tBodies[0];body.replaceChildren();$('recent').hidden=!list.length;$('recent-clear').hidden=!list.length;$('recent-empty').hidden=!!list.length;
for(const e of list){const tr=document.createElement('tr'),l=document.createElement('td'),a=document.createElement('td'),c=document.createElement('td');l.textContent=e.kind==='room'?'Room code '+e.code:e.label;a.textContent=e.kind==='room'?'Joined '+ago(e.age)+(e.expired?' · expired (room codes last 6 hours)':' · room codes last 6 hours'):'Connection tested '+ago(e.age);const go=document.createElement('button');
if(e.kind==='room'){go.textContent='Join again';setOff(go,e.expired?'This room code has expired. Ask the host for a new one.':offWhy);go.addEventListener('click',()=>{code.value=e.code;document.querySelector('[data-online="join"]').click()})}
else{go.textContent='Use again';go.addEventListener('click',()=>{$('direct-box').open=true;$('direct-address').value=e.address;$('direct-room').focus();$('net-check-result').className='muted';$('net-check-result').textContent='Address filled in. Enter the room name and team name, then click Test connection.'})}
const f=document.createElement('button');f.textContent='Forget';f.setAttribute('aria-label','Forget '+e.label);f.addEventListener('click',async()=>{say('recent-error','');try{await api('recent',{action:'forget',id:e.id});recentShown='';refresh()}catch(x){say('recent-error',x.message)}});c.append(go,' ',f);tr.append(l,a,c);body.append(tr)}}
$('recent-clear').addEventListener('click',async()=>{if(!confirm('Forget all recent sessions?'))return;say('recent-error','');try{await api('recent',{action:'clear'});recentShown='';refresh()}catch(e){say('recent-error',e.message)}});
$('net-check').addEventListener('click',async()=>{const b=$('net-check'),out=$('net-check-result');b.disabled=true;out.className='muted';out.textContent='Testing the connection (up to 25 seconds)…';try{const r=await api('network-check',{address:$('direct-address').value.trim(),room:$('direct-room').value,team:$('direct-team').value});out.replaceChildren();out.className=r.ok?'':'error';const head=document.createElement('p');head.textContent=(r.ok?'Connection OK: ':'Could not connect: ')+r.address+'.';out.append(head);
if(r.hint){const h=document.createElement('p');h.textContent='Tip: '+r.hint;out.append(h)}if(r.note){const n=document.createElement('p');n.textContent='Note: '+r.note;out.append(n)}const more=document.createElement('details'),sum=document.createElement('summary'),pre=document.createElement('pre');sum.textContent='Test details';pre.className='check';pre.textContent=r.lines.join('\n');more.append(sum,pre);more.open=!r.ok;out.append(more);recentShown='';refresh()}catch(e){out.className='error';out.textContent=e.message}finally{b.disabled=false}});
const size=n=>n<1048576?(n/1024).toFixed(1)+' KB':(n/1048576).toFixed(2)+' MB';
$('diagnostics').addEventListener('click',async()=>{const b=$('diagnostics'),out=$('diag-result');b.disabled=true;out.className='muted';out.textContent='Saving diagnostics…';try{const d=await api('diagnostics',{folder:$('diag-folder').value.trim()});out.className='';out.textContent='Saved '+d.path+' ('+size(d.size)+'). Attach this file to your bug report.'}catch(e){out.className='error';out.textContent=e.message}finally{b.disabled=false}});
$('browse-diag').addEventListener('click',async()=>{const out=$('diag-result');try{const d=await api('browse',{});if(d.path)$('diag-folder').value=d.path}catch(e){out.className='error';out.textContent=e.message}});
const restoreOut=$('restore-result'),bytes=n=>n.toLocaleString()+' bytes';
async function loadBackups(){const body=$('backups').tBodies[0];try{const d=await api('backups');body.replaceChildren();$('backups').hidden=!d.backups.length;$('backups-note').textContent=d.backups.length?'Backups are in '+d.backup_folder+'. Restoring writes into '+d.save_folder+'.':'No backups yet in '+d.backup_folder+'.';
for(const b of d.backups.slice().reverse()){const tr=document.createElement('tr'),t=document.createElement('td');t.textContent=b.time;if(b.baseline){const s=document.createElement('span');s.className='badge';s.textContent='before co-op';t.append(s)}const z=document.createElement('td');z.textContent=size(b.size);const f=document.createElement('td');f.textContent=b.problem||b.files.join(', ');const c=document.createElement('td'),btn=document.createElement('button');btn.textContent='Restore';btn.setAttribute('aria-label','Restore the backup from '+b.time);setOff(btn,b.usable?'':(b.problem||'This backup cannot be restored.'));btn.addEventListener('click',()=>restore(b.name));c.append(btn);tr.append(t,z,f,c);body.append(tr)}}catch(e){$('backups-note').textContent='';restoreOut.className='error';restoreOut.textContent=e.message}}
async function restore(name){try{const p=await api('restore-preview',{backup:name});const words={replace:'replace',add:'add',unchanged:'keep (identical)'};const lines=p.files.map(f=>'  '+f.name+': '+words[f.action]+(f.action==='replace'?' ('+bytes(f.old_size)+' -> '+bytes(f.new_size)+')':''));if(!p.files.some(f=>f.action!=='unchanged')){restoreOut.className='muted';restoreOut.textContent='Your save already matches the backup from '+p.time+'.';return}
const text='Restore the backup from '+p.time+' into\n'+p.save_folder+'?\n\n'+lines.join('\n')+(p.kept.length?'\n\nKept as they are (not in the backup): '+p.kept.join(', '):'')+(p.skipped.length?'\nNot copied (not a save): '+p.skipped.join(', '):'')+'\n\nYour current save is backed up first. Joining a co-op session again shares the team progress into the restored save.';if(!confirm(text))return;restoreOut.className='muted';restoreOut.textContent='Restoring…';
const r=await api('restore',{backup:name,confirm:true});const done=r.files.filter(f=>f.action!=='unchanged').map(f=>f.name+(f.action==='replace'?' replaced ('+bytes(f.old_size)+', sha256 '+f.old_sha256.slice(0,12)+'… -> '+bytes(f.new_size)+', sha256 '+f.new_sha256.slice(0,12)+'…)':' added ('+bytes(f.new_size)+')'));restoreOut.className='';restoreOut.textContent='Restored the backup from '+r.time+'. '+done.join('; ')+'.'+(r.kept.length?' Kept: '+r.kept.join(', ')+'.':'')+(r.safety_backup?' Your previous save is in '+r.safety_backup+'.':'');loadBackups()}catch(e){restoreOut.className='error';restoreOut.textContent=e.message}}
$('backups-load').addEventListener('click',()=>{restoreOut.textContent='';loadBackups()});
$('quit').addEventListener('click',async()=>{if(roomOpen&&!confirm('Closing the launcher closes your online room, and teammates lose the connection. Close it anyway?'))return;try{await api('quit',{})}catch(e){error(e);return}const h=document.createElement('h1'),p=document.createElement('p');h.textContent='Launcher closed.';p.textContent='You can close this tab.';document.body.replaceChildren(h,p)});
refresh();setInterval(refresh,1200);
</script></html>'''

def main():
    p=argparse.ArgumentParser();p.add_argument('--app-dir',type=Path,default=Path(__file__).resolve().parent);p.add_argument('--no-browser',action='store_true');p.add_argument('--port',type=int,default=0);p.add_argument('--cli',choices=['status','check','update','update-play','play','setup','rollback']);p.add_argument('--choose-folder',action='store_true');p.add_argument('--wait-game',action='store_true');p.add_argument('--save-diagnostics',nargs='?',const='',metavar='FOLDER',help='write a redacted bug-report ZIP (default: Desktop or Downloads)');args=p.parse_args()
    if args.choose_folder:print(json.dumps({'path':choose_folder()}));return
    app=Launcher(args.app_dir)
    if args.save_diagnostics is not None:print(json.dumps(app.save_diagnostics(args.save_diagnostics),indent=2));return
    if args.cli:
        if args.cli!='status':app.run(args.cli)
        if args.wait_game and app.game:app.game.wait()
        print(finite_dumps(app.snapshot(),indent=2));return
    if not args.no_browser and Path(__file__).resolve().parent==app.root.resolve():
        try:
            if not app.running_processes():
                source=location(app.config['feed'],str(app.root/'launcher-config.json'))
                candidate=fetch_json(source,app.ca,timeout=4)
                if isinstance(candidate,dict) and candidate.get('app')==APP_ID and candidate.get('schema')==1 and upgrade_launcher(app.root,candidate,source,app.ca):
                    os.execv(sys.executable,[sys.executable,'-I',str(app.root/'sst_launcher.py'),'--app-dir',str(app.root)])
        # A launcher self-update is optional: no channel problem may stop offline play.
        except Exception:pass
    try:
        previous=read_json(app.root/'launcher-session.json',{})
        old_url=previous.get('url','');old=urllib.parse.urlparse(old_url)
        if old.scheme=='http' and old.hostname=='127.0.0.1' and old.port:
            token=urllib.parse.parse_qs(old.fragment).get('token',[''])[0]
            req=urllib.request.Request(f'http://127.0.0.1:{old.port}/api/status',headers={'Authorization':'Bearer '+token})
            with urllib.request.urlopen(req,timeout=.5) as response:existing=json.load(response)
            if existing.get('app')==APP_ID and existing.get('launcher_version',0)<LAUNCHER_VERSION:
                quit_req=urllib.request.Request(f'http://127.0.0.1:{old.port}/api/quit',data=b'{}',headers={'Authorization':'Bearer '+token,'Content-Type':'application/json'})
                with urllib.request.urlopen(quit_req,timeout=2) as response:response.read()
            elif existing.get('app')==APP_ID:
                print(old_url,flush=True)
                if not args.no_browser:webbrowser.open(old_url)
                return
    except (OSError,ValueError,TypeError,AttributeError,UpdateError):pass  # a damaged session record only means no window to reuse
    server=Server(('127.0.0.1',args.port),app);url=f'http://127.0.0.1:{server.server_port}/#token={server.token}'
    atomic_json(app.root/'launcher-session.json',{'url':url,'pid':os.getpid()});print(url,flush=True)
    if not args.no_browser:webbrowser.open(url)
    try:server.serve_forever()
    finally:
        try:app.close_online(shutdown=True)
        finally:server.server_close()

def report_fatal(exc, argv, log_folder, stream=None):
    """Last stop for an error at start-up: a plain sentence in a dialog (or on stderr), never a traceback."""
    text=user_message(exc) or type(exc).__name__
    with contextlib.suppress(Exception):(Path(log_folder)/'launcher-error.log').write_text(text+'\n',encoding='utf-8')
    if os.name=='nt' and '--cli' not in argv and '--no-browser' not in argv:
        with contextlib.suppress(Exception):ctypes.windll.user32.MessageBoxW(None,text,'Skyward Sword Together Launcher',0x10);return text
    stream=sys.stderr if stream is None else stream
    with contextlib.suppress(Exception):  # pythonw has no stderr; a cp1252 pipe cannot print every path
        encoding=getattr(stream,'encoding',None) or 'utf-8'
        stream.write(text.encode(encoding,'backslashreplace').decode(encoding)+'\n');stream.flush()
    return text

if __name__=='__main__':
    try:main()
    except Exception as exc:
        report_fatal(exc,sys.argv,Path(__file__).resolve().parent)
        sys.exit(1)
