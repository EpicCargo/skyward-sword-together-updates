#!/usr/bin/env python3
"""Extract every player-visible co-op string and check it against the player docs; no compiler or game.

Sources: in-game notices and join hints (client/src/sst_notice.c), teammate status words
(sst_teammate.c), name-tag fallback (sst_overlay.c), teleport refusals (sst_teleport.c), host
refusals, ERROR texts and hosting messages (sst_host.c/.h, sst_world.h), connection errors
(sst_net.c), the Multiplayer tab (engine/runtime/ui/multiplayer_tab.mm, restored by
scripts/restore-engine.py), relay ERROR texts (server/relay.js) and the room error and close-reason
texts (launcher/sst_online_transport.py).

Checks, each reported under a named finding:
  doc.label.*     every bold or quoted setting/button name in docs/playing.md is a Multiplayer tab or
                  launcher label with the same wording (near misses are named), and every tab
                  checkbox is named in docs/playing.md;
  doc.text.*      every message docs/playing.md and the docs/hosting.md message tables quote exists
                  in code (NAME, REASON, N ... stand for format arguments; a trailing "..." is a prefix);
  len.*           texts fit their place (notices <= 90 characters, refusals <= 60, ...);
  end.*           texts end consistently (notices and tooltips with a full stop, refusals, labels and
                  teleport lines without one, because they are embedded in other sentences);
  term.*          the same thing has the same name everywhere (cutscene, teammate, co-op link, ...);
  spell.*         common misspellings, doubled words, doubled spaces, missing space after punctuation;
                  aspell or hunspell is used as well when installed (else a "skipped" line).

Every extraction is mandatory: a source that yields fewer strings than expected is an extraction
error (exit 2), so a refactor cannot silently turn the check off. Findings exit 1.
"""
import argparse
import ast
import difflib
import functools
import html
import re
import shutil
import subprocess
import sys
from collections import Counter, namedtuple
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FILES = {
    'notice': 'client/src/sst_notice.c',
    'teammate': 'client/src/sst_teammate.c',
    'overlay': 'client/src/sst_overlay.c',
    'teleport': 'client/src/sst_teleport.c',
    'host': 'client/src/sst_host.c',
    'host_h': 'client/src/sst_host.h',
    'world_h': 'client/src/sst_world.h',
    'net': 'client/src/sst_net.c',
    'udp_h': 'client/src/sst_udp.h',
    'world_c': 'client/src/sst_world.c',
    'dev': 'client/src/sst_dev_tools.c',
    'world_engine': 'engine/runtime/hle/sst_world.c',
    'tab': 'engine/runtime/ui/multiplayer_tab.mm',
    'relay': 'server/relay.js',
    'transport': 'launcher/sst_online_transport.py',
    'launcher': 'launcher/sst_launcher.py',
    'playing': 'docs/playing.md',
    'hosting': 'docs/hosting.md',
}

S = namedtuple('S', 'group text src line')

# Fewest strings each group must yield; fewer means a pattern stopped matching.
MINIMUM = {'notice': 15, 'hint': 5, 'teammate': 10, 'overlay': 1, 'teleport': 20, 'refusal': 20,
           'host_message': 2, 'net': 8, 'room_error': 15, 'checkbox': 12, 'button': 6, 'tooltip': 10, 'column': 8, 'field': 4,
           'status': 40, 'relay': 12, 'room': 30,
           'diag_hint': 12, 'udp_state': 7, 'catchup': 10, 'world_status': 30}

# Longest template (format specifiers count as written) per group; None: no limit.
MAX_LEN = {'notice': 90, 'hint': 60, 'teammate': 40, 'overlay': 20, 'teleport': 90, 'refusal': 64,
           'relay': 60, 'net': 64, 'checkbox': 60, 'button': 30, 'column': 20, 'field': 24, 'tooltip': 240,
           'host_message': 160, 'room': 170, 'room_error': 170, 'status': None,
           'diag_hint': 200, 'udp_state': 140, 'catchup': 40, 'world_status': 120}

# Named exceptions to MAX_LEN: (group, start of text) -> why it may be longer.
LONG_OK = {('net', '%.*s (this game: protocol'): 'wraps the host\'s mismatch text with the local protocol and the fix'}
# Refusal and connection reasons are embedded in "Co-op join rejected: %s." (24 more characters).

# (groups, rule, description): how a text of the group must end.
FULL_STOP = re.compile(r'(?:\.|\.\.\.|\?)$')
ENDINGS = {
    'notice': (lambda t: bool(FULL_STOP.search(t)), 'end with "." or "..."'),
    'tooltip': (lambda t: t.startswith('%') or t.endswith('.'), 'end with "."'),
    'room': (lambda t: t.endswith('.'), 'end with "."'),
    'host_message': (lambda t: t.endswith('.'), 'end with "."'),
    'hint': (lambda t: t.endswith('? ') or t.endswith('. '), 'end with ". " or "? " (the notice continues)'),
    # Embedded in "Co-op join rejected: %s." / "Co-op link lost: %s.": no stop of their own.
    'refusal': (lambda t: not t.endswith('.'), 'not end with "."'),
    'relay': (lambda t: not t.endswith('.'), 'not end with "."'),
    'net': (lambda t: not t.endswith('.') or t.endswith('SST build.'), 'not end with "."'),
    'teleport': (lambda t: not t.endswith('.'), 'not end with "."'),
    'teammate': (lambda t: not t.endswith('.'), 'not end with "."'),
    'catchup': (lambda t: not t.endswith('.'), 'not end with "."'),
    'diag_hint': (lambda t: t.endswith('.'), 'end with "."'),
    'udp_state': (lambda t: bool(FULL_STOP.search(t)), 'end with "." or "..."'),
    'checkbox': (lambda t: not t.endswith('.'), 'not end with "."'),
    'button': (lambda t: not t.endswith('.'), 'not end with "."'),
    'column': (lambda t: not t.endswith('.'), 'not end with "."'),
}

# One name for one thing: (pattern, preferred wording). Applied to every extracted string and to the
# prose of docs/playing.md (code spans, links and source comments excluded).
TERMS = [
    (r'(?i)\bcut[- ]scenes?\b', 'cutscene'),
    (r'(?i)\bteam[- ]mates?\b', 'teammate'),
    (r'(?i)\bcoop\b', 'co-op'),
    (r'(?i)\bco-op connection\b', 'co-op link'),
    (r'(?i)\bboss encounters?\b', 'boss fight'),
    (r'(?i)\bmini-boss', 'miniboss'),
    (r'(?i)\bre-connect', 'reconnect'),
    (r'\bSilent realm\b|\bsilent Realm\b', 'Silent Realm'),
    (r'\b[Aa]dventure pouch\b', 'Adventure Pouch'),
    (r'\bUpdate and Play\b(?!\.exe)', 'Update & Play'),
    (r'(?i)\bremote players?\b', 'teammates'),
    (r'(?i)\bport-forward', 'port forward'),
    (r'(?i)\bon-line\b', 'online'),
    (r'(?i)\b(?:online )?room service\b', 'room server'),  # the launcher's "Room server address"
]
DOC_TERM_SKIP = {'boss fight'}  # the docs may say "boss encounter" when describing the game flag

MISSPELLINGS = {
    'recieve', 'recieved', 'seperate', 'occured', 'teh', 'untill', 'wich', 'accross', 'sucess', 'succesful',
    'definately', 'reconect', 'conection', 'dissapear', 'dissapears', 'enviroment', 'begining', 'occurence',
    'neccessary', 'necesary', 'transfered', 'wierd', 'acheive', 'adress', 'paramter', 'temporarly', 'comming',
    'independant', 'persistant', 'relevent', 'similiar', 'thier', 'truely', 'visable', 'avaliable', 'availible',
    'connnect', 'disconect', 'continous', 'immediatly', 'inventroy', 'progess', 'progres', 'playres', 'teamate',
    'teamates', 'cutscence', 'timout', 'retreive', 'refered', 'shoud', 'wont', 'cant', 'dont', 'doesnt', 'isnt',
    'arent', 'didnt', 'alot', 'noone', 'loosing', 'pased', 'excercise', 'garantee', 'reponse', 'responce',
}
# Words aspell/hunspell do not know that are fine here.
VOCABULARY = set('''
SST SkyRecomp Skyloft Bokoblin Bokoblins Beedle Beedle's Cawlin Cawlin's Karane Kina Owlan Parrow Batreaux
Batreaux's Hylia Eldin Mitts Clawshots Scattershot Slingshot Fireshield Gratitude Bazaar Pumm Mallara
TCP UDP VPN IPv4 KiB ms Tailscale ERROR SST_HIDE_PEERS_IN_EVENTS SST_ENEMY_ANIM SST_ENEMY_RATE SST_HOST_BIND
resync Resync miniboss rejoin rejoins rejoined teammate teammates co-op Co-op wardrobes npc NPC
'''.split())

C_LIT = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
C_ESC = {'n': '\n', 't': '\t', '"': '"', '\\': '\\', "'": "'", '0': '\0'}


class ExtractionError(Exception):
    pass


def c_unescape(s):
    out, i = [], 0
    while i < len(s):
        if s[i] == '\\' and i + 1 < len(s):
            nxt = s[i + 1]
            if nxt == 'x':
                m = re.match(r'[0-9a-fA-F]{1,2}', s[i + 2:])
                out.append(chr(int(m[0], 16)))
                i += 2 + len(m[0])
                continue
            out.append(C_ESC.get(nxt, nxt))
            i += 2
            continue
        out.append(s[i])
        i += 1
    return ''.join(out)


def c_string_at(src, pos):
    """The C string starting at src[pos] (after whitespace), adjacent literals joined; None if none."""
    parts = []
    while True:
        m = re.compile(r'\s*(?:\\\n\s*)?').match(src, pos)
        pos = m.end()
        lit = C_LIT.match(src, pos)
        if not lit:
            break
        parts.append(c_unescape(lit[1]))
        pos = lit.end()
    return (''.join(parts), pos) if parts else (None, pos)


def line_of(src, pos):
    return src.count('\n', 0, pos) + 1


def strings_after(src, pattern, group, rel, skip=lambda t: False):
    """Each C string that directly follows a match of pattern."""
    out = []
    for m in re.finditer(pattern, src):
        text, _ = c_string_at(src, m.end())
        if text is not None and not skip(text):
            out.append(S(group, text, rel, line_of(src, m.start())))
    return out


def no_words(t):
    """A pure format or id: nothing a player reads."""
    return t.startswith('##') or not re.search(r'[A-Za-z]{2}', re.sub(r'%[-+ #0-9.*]*[a-zA-Z]', '', t))


def extract_notice(src, rel):
    out = strings_after(src, r'say\(s,\s*SST_NOTICE_\w+,\s*[^,]+,\s*now,', 'notice', rel)
    out += strings_after(src, r'push\(s,\s*SST_NOTICE_\w+,\s*0,\s*now\)->text,\s*SST_NOTICE_TEXT,', 'notice', rel)
    out += strings_after(src, r'case SST_FAIL_\w+:\s*return', 'hint', rel)
    out += strings_after(src, r'peer_name\([^)]*\)\s*\{\s*return [^?]+\?[^:]+:', 'overlay', rel)
    return out


def extract_teammate(src, rel):
    return strings_after(src, r'case SST_TEAMMATE_\w+:\s*return', 'teammate', rel)


def extract_overlay(src, rel):
    return strings_after(src, r'sst_overlay_sanitize_name\(label,\s*sizeof label,', 'overlay', rel)


def extract_teleport(src, rel):
    out = strings_after(src, r'case SST_TELEPORT_REASON_\w+:\s*return', 'teleport', rel)
    fallback = re.search(r'return\s+"(Teleport unavailable)";', src)
    if fallback:
        out.append(S('teleport', fallback[1], rel, line_of(src, fallback.start())))
    return out


def extract_host(src, rel):
    out = strings_after(src, r'\bfail\(p,', 'refusal', rel)
    for m in re.finditer(r'snprintf\(why,\s*(?:sizeof why|cap),', src):
        text, _ = c_string_at(src, m.end())
        if text is None or no_words(text):
            continue
        group = 'refusal' if text.startswith(('Update the mod', 'Invalid SST_HOST_BIND', 'Not enough')) else 'host_message'
        if text.startswith('Could not initialize'):
            group = 'refusal'
        out.append(S(group, text, rel, line_of(src, m.start())))
    # Optional suffixes of "Could not host on port %u: %s%s".
    for m in re.finditer(r'code==E\w+\s*\?', src):
        text, _ = c_string_at(src, m.end())
        if text:
            out.append(S('host_suffix', text, rel, line_of(src, m.start())))
    return out


def extract_define(src, rel, name, group):
    m = re.search(r'#define\s+' + name + r'\s', src)
    if not m:
        raise ExtractionError(f'{rel}: #define {name} not found')
    text, _ = c_string_at(src, m.end())
    return [S(group, text, rel, line_of(src, m.start()))]


def extract_net(src, rel):
    out = strings_after(src, r'set_error\((?:SST_FAIL_\w+|connect_failure\(\w+\)|kind),', 'net', rel, no_words)
    out += strings_after(src, r'snprintf\(last_error,\s*sizeof last_error,', 'net', rel, no_words)
    # "relay stopped answering"-style reasons start lowercase; OS-text reasons start with a call name.
    return [s for s in out if not re.match(r'(socket|poll|send|recv|connect): ', s.text) or 'connect %s' in s.text]


def extract_returns(src, rel, case_prefix, group):
    return strings_after(src, r'case ' + case_prefix + r'\w+:\s*(?:case \w+:\s*)?return', group, rel, no_words)


def extract_diag_hint(src, rel):
    out = extract_returns(src, rel, 'SST_FAIL_', 'diag_hint')
    body = re.search(r'const char \*sst_net_diag_hint\(.*?\n\}', src, re.S)
    if body:
        for m in re.finditer(r'(?:return|\?|:)\s*(?="[A-Z])', body[0]):
            text, _ = c_string_at(body[0], m.end())
            if text:
                out.append(S('diag_hint', text, rel, line_of(src, body.start() + m.start())))
    return out


def extract_world_engine(src, rel):
    return strings_after(src, r'\bnotify\(', 'world_status', rel, no_words)


def extract_dev(src, rel):
    return strings_after(src, r'snprintf\(status\.message,\s*sizeof status\.message,', 'teleport', rel, no_words) + \
        [S('teleport', m[1], rel, line_of(src, m.start())) for m in re.finditer(r'success\?"([^"]+)":"([^"]+)"', src)] + \
        [S('teleport', m[2], rel, line_of(src, m.start())) for m in re.finditer(r'success\?"([^"]+)":"([^"]+)"', src)]


TAB_CALLS = {'Checkbox': 'checkbox', 'Button': 'button', 'SmallButton': 'button', 'SetTooltip': 'tooltip',
             'TableSetupColumn': 'column', 'Text': 'status', 'TextWrapped': 'status', 'TextDisabled': 'status',
             'TextUnformatted': 'status', 'InputInt': 'field'}


def extract_tab(src, rel):
    out = []
    for m in re.finditer(r'ImGui::(\w+)\(', src):
        group = TAB_CALLS.get(m[1])
        if not group:
            continue
        text, _ = c_string_at(src, m.end())
        if text is None or no_words(text):
            continue
        out.append(S(group, text, rel, line_of(src, m.start())))
    for m in re.finditer(r'\bfield\(\s*"([^"]*)",\s*"##\w+",[^,]+,[^,]+,\s*"([^"]*)"', src):
        out.append(S('field', m[1], rel, line_of(src, m.start())))
        out.append(S('field', m[2], rel, line_of(src, m.start())))
    names = re.search(r'names\[\]\s*=\s*\{([^}]*)\}', src)
    if names:
        for lit in C_LIT.finditer(names[1]):
            out.append(S('status', c_unescape(lit[1]), rel, line_of(src, names.start())))
    return out


def js_template(s):
    return re.sub(r'\$\{[^}]*\}', '%s', s)


def extract_relay(src, rel):
    out = []
    fatal = re.search(r'const FATAL = \{(.*?)\};', src, re.S)
    if fatal:
        for m in re.finditer(r"\]:\s*'([^']*)'", fatal[1]):
            out.append(S('relay', m[1], rel, line_of(src, fatal.start())))
    for pat in (r"new Fatal\('([^']*)'\)", r"T\.ERROR,\s*strBuf\('([^']*)'\)", r"T\.ERROR,\s*strBuf\(`([^`]*)`\)",
                r"refuse\(sock,\s*`([^`]*)`\)",
                r"FATAL\[type\]\s*\|\|\s*'([^']*)'"):
        for m in re.finditer(pat, src):
            out.append(S('relay', js_template(m[1]), rel, line_of(src, m.start())))
    return out


def py_strings(node):
    """The text of a str constant or an f-string (each {...} becomes %s)."""
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value
    if isinstance(node, ast.JoinedStr):
        return ''.join(v.value if isinstance(v, ast.Constant) else '%s' for v in node.values)
    return None


def extract_transport(src, rel):
    tree = ast.parse(src)
    out = []
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name, value = node.targets[0].id, node.value
            text = py_strings(value)
            if text is not None and name.startswith('_') and ' ' in text:
                out.append(S('room', text, rel, node.lineno))
            if isinstance(value, ast.Dict) and name in ('ROOM_ERRORS', 'CLOSE_REASONS', 'HOST_CLOSE_REASONS', 'CLOSE_CODES'):
                for v in value.values:
                    text = py_strings(v)
                    if text is not None:
                        out.append(S('room', text, rel, v.lineno))
    for node in ast.walk(tree):
        if isinstance(node, ast.Call) and getattr(node.func, 'id', None) == 'TransportError' and node.args:
            text = py_strings(node.args[0])
            if text and ' ' in text:
                out.append(S('room_error', text, rel, node.lineno))
        if isinstance(node, ast.FunctionDef) and node.name == 'mismatch_notice':
            for ret in ast.walk(node):
                if isinstance(ret, ast.Return) and ret.value is not None:
                    text = py_strings(ret.value)
                    if text:
                        out.append(S('room', text, rel, ret.lineno))
    return out


def launcher_strings(src):
    """Every string literal in the launcher (labels, buttons, messages), for resolving doc names."""
    found = set()
    for node in ast.walk(ast.parse(src)):
        text = py_strings(node)
        if text:
            found.add(text)
    return found


def launcher_labels(texts):
    """Whole labels in the launcher: each literal, each element text and each quoted string of its page."""
    labels = set()
    for t in texts:
        labels.add(norm(t))
        for m in re.finditer(r'>([^<>]+)<', t):
            labels.add(norm(html.unescape(m[1])))
        for m in re.finditer(r'''(["'`])([^"'`<>\n]{2,80})\1''', t):
            labels.add(norm(html.unescape(m[2])))
    labels.update(re.split(r' \(', l)[0] for l in list(labels))  # "Connect by address (advanced)"
    return labels


def read(root, key):
    path = Path(root) / FILES[key]
    if not path.exists():
        hint = ' (run scripts/restore-engine.py first)' if FILES[key].startswith('engine/') else ''
        raise ExtractionError(f'{FILES[key]} is missing{hint}')
    return path.read_text(encoding='utf-8')


def extract(root):
    out = []
    out += extract_notice(read(root, 'notice'), FILES['notice'])
    out += extract_teammate(read(root, 'teammate'), FILES['teammate'])
    out += extract_overlay(read(root, 'overlay'), FILES['overlay'])
    out += extract_teleport(read(root, 'teleport'), FILES['teleport'])
    out += extract_host(read(root, 'host'), FILES['host'])
    out += extract_define(read(root, 'host_h'), FILES['host_h'], 'SST_HOST_KICK_TEXT', 'refusal')
    out += extract_define(read(root, 'world_h'), FILES['world_h'], 'SST_SAVE_BIND_PAUSED_TEXT', 'status')
    out += extract_net(read(root, 'net'), FILES['net'])
    out += extract_diag_hint(read(root, 'net'), FILES['net'])
    out += extract_define(read(root, 'host_h'), FILES['host_h'], 'SST_HOST_LOCKED_TEXT', 'refusal')
    out += extract_returns(read(root, 'udp_h'), FILES['udp_h'], 'SST_UDP_STATE_', 'udp_state')
    out += extract_returns(read(root, 'world_c'), FILES['world_c'], 'SST_CATCHUP_', 'catchup')
    out += extract_dev(read(root, 'dev'), FILES['dev'])
    out += extract_world_engine(read(root, 'world_engine'), FILES['world_engine'])
    out += extract_tab(read(root, 'tab'), FILES['tab'])
    out += extract_relay(read(root, 'relay'), FILES['relay'])
    out += extract_transport(read(root, 'transport'), FILES['transport'])
    counts = Counter(s.group for s in out)
    short = [f'{g}: {counts[g]} < {n}' for g, n in MINIMUM.items() if counts[g] < n]
    if short:
        raise ExtractionError('too few strings extracted (a pattern stopped matching): ' + ', '.join(short))
    # The same text at several call sites is one string.
    seen, unique = set(), []
    for s in out:
        if (s.group, s.text) not in seen:
            seen.add((s.group, s.text))
            unique.append(s)
    return unique


# --- docs ---------------------------------------------------------------------------------------

def strip_comments(md):
    return re.sub(r'<!--.*?-->', lambda m: '\n' * m[0].count('\n'), md, flags=re.S)


def norm(t):
    return re.sub(r'\s+', ' ', t).strip()


@functools.lru_cache(maxsize=None)
def template_regex(t):
    """A code template as a regex: format arguments match anything."""
    parts = re.split(r'(%[-+ #0-9.*]*[sdufx])', t)
    return ''.join('.*?' if i % 2 else re.escape(p) for i, p in enumerate(parts))


DOC_PLACEHOLDERS = re.compile(r'\b(?:NAME|REASON|HINT|IP|PORT|N|M)\b')


def doc_matches(doc, templates):
    """True when the doc's quoted text is one of the templates (format arguments match the doc's
    placeholders; a trailing "..." makes the doc text a prefix of a longer one)."""
    doc = norm(doc)
    lead = re.split(r'\bX\b', doc, 1)[0][:12]
    for t in map(norm, templates):
        tlead = t.split('%', 1)[0][:12]
        if not (lead.startswith(tlead) or tlead.startswith(lead)):
            continue  # the literal starts differ: cannot match
        if re.fullmatch(template_regex(t), doc):
            return True
        if doc.endswith('...') and prefix_match(doc[:-3].rstrip(), t):
            return True
    return False


def prefix_match(head, template):
    """head is the start of template, format arguments matching anything."""
    return bool(head) and any(re.fullmatch(template_regex(template[:cut]), head)
                              for cut in range(len(template), len(head) // 2, -1))


def doc_section(md, heading):
    m = re.search(r'^#+ ' + re.escape(heading) + r'\s*$(.*?)(?=^#+ |\Z)', md, re.M | re.S)
    return m[1] if m else None


def table_first_column(section):
    rows = []
    for line in section.splitlines():
        if line.startswith('|') and not re.match(r'\|\s*-', line):
            cells = [c.strip() for c in line.strip('|').split('|')]
            rows.append(cells[0])
    return rows[1:]


def code_spans(text):
    return re.findall(r'`([^`]+)`', text)


# Bold run-in headings and paths that are not UI labels.
BOLD_ALLOW = {'ESC -> Multiplayer', 'Settings -> Video -> Frame rate -> 60 FPS', 'SST Update and Play.exe'}
# Code spans in docs/playing.md that look like messages but are data, not UI text.
SPAN_ALLOW = {'Knight Academy, Skyloft', 'F001r room 200', 'Start SST.sh', 'C:\\Games\\SST'}


def check_docs(root, strings, findings):
    md = strip_comments(read(root, 'playing'))
    launcher = launcher_strings(read(root, 'launcher'))
    launcher_names = launcher_labels(launcher)
    tab = [s for s in strings if s.src == FILES['tab']]
    labels = [s.text for s in tab if s.group in ('checkbox', 'button', 'column', 'field', 'status')]
    every = [s.text for s in strings]

    def is_label(name):
        # A label as written, or its name part before " (count)" / ": value".
        if name in labels or any(re.split(r' \(|: ', l)[0] == name for l in labels):
            return True
        return any(re.fullmatch(template_regex(l), DOC_PLACEHOLDERS.sub('X', name)) or
                   re.fullmatch(template_regex(l) + r' ?\(.*\)', name) for l in labels if '%' in l)

    def in_launcher(name):
        return any(name.lower() in t.lower() for t in launcher)

    named = set()
    for m in re.finditer(r'\*\*(.+?)\*\*', md, re.S):
        name = norm(m[1])
        named.add(name)
        if name in BOLD_ALLOW or re.search(r'[.:]$', name):
            continue  # run-in heading
        if is_label(name) or name in launcher_names:
            continue
        close = difflib.get_close_matches(name, labels, n=1, cutoff=0.75)
        why = f'closest tab label {close[0]!r}' if close else 'no tab or launcher label'
        findings.append(('doc.label.bold', f'{FILES["playing"]}:{line_of(md, m.start())}: **{name}**: {why}'))
    for m in re.finditer(r'"([^"\n]+(?:\n[^"\n]+)?)"', md):
        quote = norm(m[1])
        named.add(quote)
        if any(quote.lower() in t.lower() for t in every) or in_launcher(quote):
            continue
        close = difflib.get_close_matches(quote, labels + every, n=1, cutoff=0.75)
        why = f'closest {close[0]!r}' if close else 'not in code'
        findings.append(('doc.label.quote', f'{FILES["playing"]}:{line_of(md, m.start())}: "{quote}": {why}'))
    for s in tab:
        if s.group == 'checkbox' and s.text not in named:
            findings.append(('doc.label.undocumented', f'{s.src}:{s.line}: checkbox "{s.text}" is not named in '
                                                     f'{FILES["playing"]}'))

    # Quoted messages.
    notices = [s.text for s in strings if s.group in ('notice', 'hint')]
    teammates = [s.text for s in strings if s.group == 'teammate']
    section = doc_section(md, 'In-game notices')
    if section is None:
        raise ExtractionError(f'{FILES["playing"]}: "In-game notices" section not found')
    rows = table_first_column(section)
    if len(rows) < 10:
        raise ExtractionError(f'{FILES["playing"]}: notices table has {len(rows)} rows')
    quoted = 0
    for row in rows:
        for span in code_spans(row):
            for part in span.split(' / ') if ' / ' in span else [span]:
                quoted += 1
                if not doc_matches(DOC_PLACEHOLDERS.sub('X', part), notices):
                    findings.append(('doc.text.notice', f'{FILES["playing"]}: notice `{part}` matches no notice '
                                                        f'in {FILES["notice"]}'))
    for span in code_spans(section.split('\n|', 1)[1] if '\n|' in section else ''):
        if span.startswith('Check ') and not any(norm(h) == span for h in notices):
            findings.append(('doc.text.notice', f'{FILES["playing"]}: hint `{span}` is not a join hint'))
    teammates_section = doc_section(md, 'Where are my teammates?')
    if teammates_section is None:
        raise ExtractionError(f'{FILES["playing"]}: "Where are my teammates?" section not found')
    status_line = re.search(r'\*\*Status\*\*:(.*?)(?=\n- |\n\n)', teammates_section, re.S)
    if not status_line:
        raise ExtractionError(f'{FILES["playing"]}: Status bullet not found')
    for span in code_spans(status_line[1]):
        if span not in teammates:
            findings.append(('doc.text.status', f'{FILES["playing"]}: status `{span}` is not a teammate status '
                                                f'in {FILES["teammate"]}'))
    # Every other message-like code span in the guide (sentences starting with a capital letter).
    messages = [s.text for s in strings if s.group not in ('tooltip',)]
    for m in re.finditer(r'`([A-Z][^`]*\s[^`]*)`', md):
        span = norm(m[1])
        if span in SPAN_ALLOW or any(span == re.split(r' \(', t)[0] for t in teammates) or section.find(m[0]) >= 0:
            continue
        if not doc_matches(DOC_PLACEHOLDERS.sub('X', span), messages) and not in_launcher(span):
            findings.append(('doc.text.message', f'{FILES["playing"]}:{line_of(md, m.start())}: `{span}` is not a '
                                                 f'message in code'))
    # The hosting guide's message tables.
    hosting = strip_comments(read(root, 'hosting'))
    tables = 0
    for header in ('| Message |', '| Launcher message |'):
        start = hosting.find(header)
        if start < 0:
            raise ExtractionError(f'{FILES["hosting"]}: table "{header}" not found')
        tables += 1
        block = hosting[start:hosting.find('\n\n', start)]
        for row in table_first_column(block):
            for span in code_spans(row):
                quoted += 1
                if not doc_matches(DOC_PLACEHOLDERS.sub('X', span), messages) and not in_launcher(span.removesuffix('...')):
                    findings.append(('doc.text.message', f'{FILES["hosting"]}: `{span}` is not a message in code'))
    return quoted


# --- text rules ---------------------------------------------------------------------------------

def check_text(strings, findings):
    for s in strings:
        where = f'{s.src}:{s.line}: [{s.group}] "{s.text}"'
        limit = MAX_LEN.get(s.group)
        if limit and len(s.text) > limit and not any(s.group == g and s.text.startswith(p) for g, p in LONG_OK):
            findings.append((f'len.{s.group}', f'{where}: {len(s.text)} > {limit} characters'))
        rule = ENDINGS.get(s.group)
        if rule and not rule[0](s.text):
            findings.append((f'end.{s.group}', f'{where}: must {rule[1]}'))
        if s.group in ('status', 'room_error') and '. ' in s.text and not FULL_STOP.search(s.text):
            findings.append(('end.status', f'{where}: a sentence must end with "."'))
        check_terms(s.text, where, findings, set())
        check_spelling(s.text, where, findings)


def check_terms(text, where, findings, skip):
    for pattern, preferred in TERMS:
        if preferred in skip:
            continue
        m = re.search(pattern, text)
        if m:
            findings.append((f'term.{preferred.replace(" ", "_")}', f'{where}: "{m[0]}" -> "{preferred}"'))


def words(text):
    return re.findall(r"[A-Za-z][A-Za-z'-]*[A-Za-z]|[A-Za-z]", re.sub(r'%[-+ #0-9.*]*[a-zA-Z]', ' ', text))


def check_spelling(text, where, findings):
    for w in words(text):
        if w.lower() in MISSPELLINGS:
            findings.append(('spell.word', f'{where}: "{w}"'))
    m = re.search(r'\b(\w+) \1\b', text, re.I)
    if m and not m[1].isdigit():
        findings.append(('spell.doubled', f'{where}: "{m[0]}"'))
    if '  ' in text.strip():
        findings.append(('spell.space', f'{where}: doubled space'))
    m = re.search(r'[a-z][.,;!?][A-Za-z]', text)
    if m and not re.search(r'e\.g\.|i\.e\.|\w\.(?:js|py|exe|bin|md|ini|zip)\b', text):
        findings.append(('spell.space', f'{where}: no space after "{m[0][1]}"'))


def check_doc_prose(root, findings):
    md = strip_comments(read(root, 'playing'))
    prose = re.sub(r'`[^`]*`|\]\([^)]*\)', ' ', md)
    for i, line in enumerate(prose.splitlines(), 1):
        check_terms(line, f'{FILES["playing"]}:{i}', findings, DOC_TERM_SKIP)


def external_spelling(strings):
    """Unknown words per aspell/hunspell, or None when neither is installed."""
    tool = shutil.which('aspell') or shutil.which('hunspell')
    if not tool:
        return None
    args = [tool, 'list', '--lang=en_US'] if tool.endswith('aspell') else [tool, '-l', '-d', 'en_US']
    text = '\n'.join(s.text for s in strings)
    try:
        out = subprocess.run(args, input=text, capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    vocab = {v.lower() for v in VOCABULARY}
    return sorted({w for w in out.split() if w.lower() not in vocab and not w.isupper()})


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--root', default=str(ROOT), help='source tree to check (default: this one)')
    parser.add_argument('--list', action='store_true', help='print every extracted string')
    args = parser.parse_args(argv)
    findings = []
    try:
        strings = extract(args.root)
        quoted = check_docs(args.root, strings, findings)
        check_text(strings, findings)
        check_doc_prose(args.root, findings)
    except ExtractionError as e:
        print(f'check-ui-strings: extraction error: {e}', file=sys.stderr)
        return 2
    if args.list:
        for s in strings:
            print(f'{s.group:12} {s.src}:{s.line}: {s.text}')
    unknown = external_spelling(strings)
    if unknown is None:
        print('check-ui-strings: spelling dictionary skipped (no aspell or hunspell); built-in checks ran')
    elif unknown:
        # Advisory: dictionaries differ between machines, so unknown words never fail the check.
        print('check-ui-strings: words the dictionary does not know (advisory; add real words to VOCABULARY): ' +
              ', '.join(unknown))
    counts = Counter(s.group for s in strings)
    print(f'check-ui-strings: {len(strings)} player-visible strings (' +
          ', '.join(f'{g} {n}' for g, n in sorted(counts.items())) + f'), {quoted} doc quotes')
    if findings:
        by = {}
        for name, text in findings:
            by.setdefault(name, []).append(text)
        print(f'check-ui-strings: {len(findings)} finding(s):', file=sys.stderr)
        for name in sorted(by):
            print(f'  {name}:', file=sys.stderr)
            for text in by[name]:
                print(f'    {text}', file=sys.stderr)
        return 1
    print('check-ui-strings: OK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
