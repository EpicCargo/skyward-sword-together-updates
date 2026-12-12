#!/usr/bin/env python3
"""Cross-check the co-op wire protocol wherever it is written down; no compiler, game or network.

The protocol lives in several places that must agree: the client (client/src/sst_net.h/.c and the
prop, pickup, enemy-animation, skeleton and UDP codecs), the built-in host (sst_host.c), the Node
relay (server/relay.js), the launcher (launcher/sst_online.py) and docs/protocol.md. This script
extracts the protocol number, message type ids, names and directions, fixed body sizes, codec limits,
ERROR texts and the timing/size literals the doc repeats (UDP pacing, owner election, props, pickups)
from each of them, plus the room transport limits and error codes shared by server/rooms/worker.mjs,
launcher/sst_online_transport.py and server/rooms/README.md, and fails with a per-fact listing of
every disagreeing source.

Every extraction is mandatory: a pattern that stops matching is reported as an extraction error
(exit 2), never skipped, so a refactor cannot silently turn the check off. Mismatches exit 1.

Body sizes are written as `K` (exact), `K+Ns` (K fixed bytes, including each string's u8 length
prefix, plus the bytes of N length-prefixed strings), `A|B` (either) or `A..B` (inclusive range).
Bodies are the bytes after the type as the client sends them; a forwarded copy prepends the
sender's u16 id, which the client-receive extraction removes.
"""
import argparse
import ast
import re
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FILES = {
    'net_h': 'client/src/sst_net.h',
    'net_c': 'client/src/sst_net.c',
    'host_c': 'client/src/sst_host.c',
    'host_h': 'client/src/sst_host.h',
    'udp_h': 'client/src/sst_udp.h',
    'props_h': 'client/src/sst_props.h',
    'props_c': 'client/src/sst_props.c',
    'pickup_h': 'client/src/sst_pickup.h',
    'pickup_c': 'client/src/sst_pickup.c',
    'anim_h': 'client/src/sst_enemy_anim.h',
    'anim_c': 'client/src/sst_enemy_anim.c',
    'rig_h': 'client/src/sst_rig.h',
    'rig_c': 'client/src/sst_rig.c',
    'motion_h': 'client/src/sst_enemy_motion.h',
    'motion_c': 'client/src/sst_enemy_motion.c',
    'relay': 'server/relay.js',
    'rooms': 'server/rooms/worker.mjs',
    'rooms_doc': 'server/rooms/README.md',
    'launcher': 'launcher/sst_online.py',
    'transport': 'launcher/sst_online_transport.py',
    'doc': 'docs/protocol.md',
    'skel_doc': 'docs/streamed-skeletons.md',
}
# Small numbers the docs spell out in words.
WORDS = {'one': 1, 'two': 2, 'three': 3, 'four': 4, 'five': 5, 'six': 6, 'seven': 7, 'eight': 8}

# Canonical message names are the relay's; other spellings map onto them.
ALIASES = {'JOIN': 'PLAYER_JOIN', 'LEAVE': 'PLAYER_LEAVE', 'HOST_ERROR': 'ERROR', 'ENEMY_ANIM': 'ANIM'}
# Messages table rows whose body lives in a section of its own (checked there) or is a variable list.
DOC_ROWS_ELSEWHERE = {'WELCOME', 'POSE', 'ENEMY', 'MOTION', 'ANIM', 'PROP', 'PICKUP', 'PROPS_ALL', 'PROP_EVENT'}
# Types whose client-to-host body has a fixed layout (or a small set of them).
FIXED_BODIES = ('HELLO', 'PING', 'SCENE', 'POSE', 'FLAG', 'WORLD_REQUEST', 'RESYNC', 'CHEST',
                'ENEMY', 'MOTION', 'ANIM', 'SKEL', 'UDP_READY', 'UDP_SCENE')
TYPE_BYTES = {'u8': 1, 'i8': 1, 'u16': 2, 'i16': 2, 'u32': 4, 'i32': 4, 'f32': 4, 'u64': 8}
STAGE_MAX = 7  # length-prefixed stage identifiers carry 1..7 bytes in every bounded codec


class ExtractError(Exception):
    pass


class Size:
    """K fixed bytes plus `strings` length-prefixed strings (their length bytes are inside K)."""

    def __init__(self, fixed, strings=0):
        self.fixed, self.strings = fixed, strings

    def __add__(self, other):
        return Size(self.fixed + other.fixed, self.strings + other.strings)

    def __mul__(self, k):
        return Size(self.fixed * k, self.strings * k)

    def __str__(self):
        return f'{self.fixed}+{self.strings}s' if self.strings else str(self.fixed)


def exact(*sizes):
    return '|'.join(sorted({str(s) for s in sizes}, key=lambda v: (len(v), v)))


class Source:
    def __init__(self, root, key):
        self.rel = FILES[key]
        path = root / self.rel
        try:
            self.text = path.read_text(encoding='utf-8')
        except OSError as error:
            raise ExtractError(f'cannot read {self.rel}: {error}') from error

    def where(self, offset):
        return f'{self.rel}:{self.text.count(chr(10), 0, offset) + 1}'

    def search(self, pattern, what, flags=0, start=0, end=None):
        m = re.compile(pattern, flags).search(self.text, start, len(self.text) if end is None else end)
        if not m:
            raise ExtractError(f'cannot find {what} in {self.rel} (pattern {pattern!r})')
        return m


# ---- small expression evaluator (C/JS integer constants; no eval)
def evaluate(expr, names=None, what='expression'):
    names = names or {}
    text = re.sub(r'//.*', '', expr)
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    text = re.sub(r'\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b', r'\1', text).strip()
    text = text.replace('>>>', '>>')
    try:
        tree = ast.parse(text, mode='eval')
    except SyntaxError as error:
        raise ExtractError(f'cannot evaluate {what}: {expr!r}') from error

    def walk(node):
        if isinstance(node, ast.Expression):
            return walk(node.body)
        if isinstance(node, ast.Constant) and isinstance(node.value, int):
            return node.value
        if isinstance(node, ast.Name):
            if node.id not in names:
                raise ExtractError(f'unknown name {node.id} in {what}: {expr!r}')
            return names[node.id]
        if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.USub, ast.UAdd, ast.Invert)):
            v = walk(node.operand)
            return -v if isinstance(node.op, ast.USub) else ~v if isinstance(node.op, ast.Invert) else v
        if isinstance(node, ast.BinOp):
            a, b = walk(node.left), walk(node.right)
            ops = {ast.Add: a + b, ast.Sub: a - b, ast.Mult: a * b, ast.LShift: a << b if b >= 0 else 0,
                   ast.RShift: a >> b if b >= 0 else 0, ast.BitOr: a | b, ast.BitAnd: a & b}
            if isinstance(node.op, (ast.Div, ast.FloorDiv)):
                if not b:
                    raise ExtractError(f'division by zero in {what}')
                return a // b
            if type(node.op) in ops:
                return ops[type(node.op)]
        raise ExtractError(f'unsupported construct in {what}: {expr!r}')
    return walk(tree)


def c_defines(src):
    """Integer-valued #defines of a C file, evaluated in order."""
    out = {}
    for m in re.finditer(r'^[ \t]*#define[ \t]+(\w+)[ \t]+([^\n]+)$', src.text, re.M):
        try:
            out[m.group(1)] = evaluate(m.group(2), out, m.group(1))
        except ExtractError:
            pass  # not an integer constant (strings, floats, function-like macros)
    return out


def c_enum(src, anchor, names, what):
    """Name -> value for the enum block containing `anchor`, with C auto-increment."""
    for m in re.finditer(r'\benum\s*\w*\s*\{(.*?)\}', src.text, re.S):
        if re.search(r'\b' + re.escape(anchor) + r'\b', m.group(1)):
            body = re.sub(r'//[^\n]*|/\*.*?\*/', '', m.group(1), flags=re.S)
            values, nxt = {}, 0
            for item in (part.strip() for part in body.split(',')):
                if not item:
                    continue
                name, _, expr = item.partition('=')
                name = name.strip()
                if not re.fullmatch(r'\w+', name):
                    raise ExtractError(f'cannot parse enum member {item!r} of {what} in {src.rel}')
                nxt = evaluate(expr, {**names, **values}, f'{what} {name}') if expr.strip() else nxt
                values[name] = nxt
                nxt += 1
            return values, m.start(1)
    raise ExtractError(f'cannot find the enum holding {anchor} ({what}) in {src.rel}')


def js_object(src, name):
    """Entries of `const NAME = { KEY: value, ... };` with integer or string values."""
    m = src.search(r'\bconst\s+' + name + r'\s*=\s*\{(.*?)\};', f'the relay table {name}', re.S)
    out = {}
    for e in re.finditer(r'(\w+)\s*:\s*([^,]+?)\s*(?=,|$)', m.group(1)):
        out[e.group(1)] = evaluate(e.group(2), {}, f'{name}.{e.group(1)}')
    if not out:
        raise ExtractError(f'the relay table {name} is empty in {src.rel}')
    return out, m.start(1)


def balanced(text, open_at):
    """Index just past the brace block starting at text[open_at] == '{'."""
    depth = 0
    for i in range(open_at, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if not depth:
                return i + 1
    raise ExtractError('unbalanced braces')


def function_body(src, pattern, what):
    m = src.search(pattern + r'[^{;]*\{', what)
    return src.text[m.end() - 1:balanced(src.text, m.end() - 1)], m.start()


def case_blocks(src, switch_anchor, label, what):
    """label-name -> (block text, offset) for the switch that follows `switch_anchor`."""
    m = src.search(switch_anchor, what)
    brace = src.text.index('{', src.text.index('switch', m.start()))
    end = balanced(src.text, brace)
    body = src.text[brace:end]
    labels = list(re.finditer(label, body))
    if not labels:
        raise ExtractError(f'no case labels in {what} ({src.rel})')
    out = {}
    for i, lm in enumerate(labels):
        stop = labels[i + 1].start() if i + 1 < len(labels) else len(body)
        out[lm.group(1)] = (body[lm.end():stop], brace + lm.start())
    return out


# ---- counting reader/writer calls
C_CALLS = {'get8': 1, 'get16': 2, 'get32': 4, 'getf': 4, 'get64': 8, 'put8': 1, 'put16': 2, 'put32': 4,
           'putf': 4, 'put64': 8, 'w8': 1, 'w16': 2, 'w32': 4, 'wf': 4}


def count_c(text, inline, what):
    """Bytes read/written by get*/put* calls; single-statement `for` loops multiply the next call.
    A loop bounded by a variable copies string bytes: it turns its preceding length byte into a
    string. `inline` maps helper names to their already-counted Size."""
    total, pending, found = Size(0), None, False
    calls = '|'.join(sorted(list(C_CALLS) + ['getstr', 'putstr'] + list(inline), key=len, reverse=True))
    token = re.compile(r'for\s*\(\s*(?:size_t|unsigned|int)\s+\w+\s*=\s*0\s*;\s*\w+\s*<\s*(\w+)\s*;[^)]*\)'
                       r'|\bmemcpy\s*\(\s*\w+\s*,\s*[^,]*stage[^,]*,\s*n\s*\)|\b(' + calls + r')\s*\(')
    for m in token.finditer(text):
        if m.group(0).startswith('for'):
            pending = m.group(1)
            continue
        found = True
        if m.group(0).startswith('memcpy'):
            pending, size = 'n', None
        else:
            call = m.group(2)
            size = (Size(1, 1) if call in ('getstr', 'putstr') else inline[call] if call in inline
                    else Size(C_CALLS[call]))
        if pending is None:
            total = total + size
        elif pending.isdigit():
            total = total + size * int(pending)
        else:  # copies a variable-length stage: the u8 length already counted becomes a string
            total = total + Size(0, 1)
        pending = None
    if not found:
        raise ExtractError(f'no reader/writer calls found for {what}')
    return total


def count_js_reader(text, what):
    """Bytes consumed by the relay's Reader calls (r.hstr/str/u8/u16/u32/bytes(N))."""
    total = Size(0)
    found = False
    for m in re.finditer(r'\br\.(hstr|str|u8|u16|u32|bytes)\((\d*)\)', text):
        found = True
        kind = m.group(1)
        total = total + (Size(1, 1) if kind in ('hstr', 'str') else Size(int(m.group(2))) if kind == 'bytes'
                         else Size({'u8': 1, 'u16': 2, 'u32': 4}[kind]))
    if not found:
        raise ExtractError(f'no Reader calls found for {what}')
    return total


def doc_fields(text, what):
    """Size of a documented field list: `u16 id, str name` or one field per code-block line.
    Parenthesized remarks are ignored; a bare name repeats the previous type (`f32 x, y, z`)."""
    total, current, found = Size(0), None, False
    for line in text.splitlines():
        line = re.sub(r'\([^)]*\)', '', line)
        line = re.sub(r'=.*', '', line).strip()
        if not line or line.startswith('...'):
            continue
        for piece in (p.strip() for p in line.split(',')):
            if not piece:
                continue
            m = re.fullmatch(r'(u8|i8|u16|i16|u32|i32|u64|f32|str)(?:\[(\d+)\])?\s+\w+', piece)
            if m:
                current = Size(1, 1) if m.group(1) == 'str' else Size(TYPE_BYTES[m.group(1)])
                total = total + current * int(m.group(2) or 1)
                found = True
            elif re.fullmatch(r'\w+', piece) and current is not None:
                total = total + current
            else:
                raise ExtractError(f'cannot parse documented field {piece!r} in {what}')
    if not found:
        raise ExtractError(f'no documented fields in {what}')
    return total


# ---- the fact table
class Facts:
    def __init__(self):
        self.values = defaultdict(list)  # fact -> [(value, where)]

    def add(self, fact, value, where):
        self.values[fact].append((str(value), where))

    def mismatches(self):
        out = []
        for fact in sorted(self.values):
            entries = self.values[fact]
            if len({v for v, _ in entries}) > 1:
                out.append((fact, entries))
            elif len(entries) < 2:  # nothing to compare against: an extraction went missing
                out.append((fact, entries + [('(no second source)', 'check-protocol.py')]))
        return out


def size_after_stage(fixed_after):
    """Host/relay check `bytes after the stage string == N`: the stage is 1 length byte + text."""
    return Size(1 + fixed_after, 1)


def extract(root):
    s = {key: Source(root, key) for key in FILES}
    facts = Facts()
    add = facts.add
    net_h, net_c, host, relay, doc = s['net_h'], s['net_c'], s['host_c'], s['relay'], s['doc']

    # ---- protocol number
    m = net_h.search(r'^#define SST_PROTO (\d+)$', 'SST_PROTO', re.M)
    add('proto', m.group(1), net_h.where(m.start()))
    m = relay.search(r'^const PROTO = (\d+);', 'PROTO', re.M)
    add('proto', m.group(1), relay.where(m.start()))
    m = s['launcher'].search(r'^SST_PROTO = (\d+)\b', 'SST_PROTO', re.M)
    add('proto', m.group(1), s['launcher'].where(m.start()))
    m = doc.search(r'^# Wire protocol \(version (\d+)\)', 'the title version', re.M)
    add('proto', m.group(1), doc.where(m.start()))
    m = doc.search(r'All four players must use protocol (\d+)', 'the UDP protocol requirement')
    add('proto', m.group(1), doc.where(m.start()))

    # ---- shared constants
    defines = {key: c_defines(s[key]) for key in
               ('net_h', 'net_c', 'host_h', 'host_c', 'udp_h', 'props_h', 'pickup_h', 'anim_h', 'rig_h', 'motion_h')}

    def define(key, name):
        table = defines[key]
        if name not in table:
            raise ExtractError(f'cannot find #define {name} in {FILES[key]}')
        m = s[key].search(r'#define[ \t]+' + name + r'\b', name)
        return table[name], s[key].where(m.start())

    relay_compared = set()

    def relay_entry(table, offset, key, name):
        relay_compared.add((name, key))
        if key not in table:
            raise ExtractError(f'cannot find {name}.{key} in {relay.rel}')
        m = relay.search(r'\b' + key + r'\s*:', f'{name}.{key}', start=offset)
        return table[key], relay.where(m.start())

    T, t_at = js_object(relay, 'T')
    UDP, udp_at = js_object(relay, 'UDP')
    PROP, prop_at = js_object(relay, 'PROP')
    PICKUP, pickup_at = js_object(relay, 'PICKUP')
    for fact, c_key, c_name, table, at, tname, rkey in (
            ('udp.header', 'udp_h', 'SST_UDP_HEADER', UDP, udp_at, 'UDP', 'HEADER'),
            ('udp.max', 'udp_h', 'SST_UDP_MAX', UDP, udp_at, 'UDP', 'MAX'),
            ('udp.timeout_ms', 'udp_h', 'SST_UDP_TIMEOUT', UDP, udp_at, 'UDP', 'TIMEOUT'),
            ('udp.pose_reserve', 'udp_h', 'SST_UDP_POSE_RESERVE', UDP, udp_at, 'UDP', 'POSE_RESERVE'),
            ('udp.motion_spill_ms', 'udp_h', 'SST_UDP_MOTION_SPILL_MS', UDP, udp_at, 'UDP', 'MOTION_SPILL_MS'),
            ('udp.pose_spill_ms', 'udp_h', 'SST_UDP_POSE_SPILL_MS', UDP, udp_at, 'UDP', 'POSE_SPILL_MS'),
            ('prop.wire_max', 'props_h', 'SST_PROP_WIRE_MAX', PROP, prop_at, 'PROP', 'WIRE_MAX'),
            ('prop.event_wire_max', 'props_h', 'SST_PROP_EVENT_WIRE_MAX', PROP, prop_at, 'PROP', 'EVENT_WIRE_MAX'),
            ('prop.profile', 'props_h', 'SST_PROP_PROFILE', PROP, prop_at, 'PROP', 'PROFILE'),
            ('prop.big_profile', 'props_h', 'SST_PROP_BIG_PROFILE', PROP, prop_at, 'PROP', 'BIG'),
            ('prop.barrel_profile', 'props_h', 'SST_PROP_BARREL_PROFILE', PROP, prop_at, 'PROP', 'BARREL'),
            ('prop.fresh_ms', 'props_h', 'SST_PROP_FRESH_MS', PROP, prop_at, 'PROP', 'FRESH_MS'),
            ('prop.contest_ms', 'props_h', 'SST_PROP_CONTEST_MS', PROP, prop_at, 'PROP', 'CONTEST_MS'),
            ('prop.revoke_ms', 'props_h', 'SST_PROP_REVOKE_MS', PROP, prop_at, 'PROP', 'REVOKE_MS'),
            ('prop.holds', 'props_h', 'SST_PROP_HOLDS', PROP, prop_at, 'PROP', 'HOLDS'),
            ('pickup.wire_max', 'pickup_h', 'SST_PICKUP_WIRE_MAX', PICKUP, pickup_at, 'PICKUP', 'WIRE_MAX'),
            ('pickup.areas', 'pickup_h', 'SST_PICKUP_AREAS', PICKUP, pickup_at, 'PICKUP', 'AREAS'),
            ('pickup.per_area', 'pickup_h', 'SST_PICKUPS_PER_AREA', PICKUP, pickup_at, 'PICKUP', 'PER_AREA'),
            ('pickup.records', 'pickup_h', 'SST_PICKUP_RECORDS', PICKUP, pickup_at, 'PICKUP', 'RECORDS'),
            ('pickup.drop_params', 'pickup_h', 'SST_PICKUP_DROP_PARAMS', PICKUP, pickup_at, 'PICKUP', 'DROP_PARAMS'),
            ('frame.max', 'net_c', 'MAX_FRAME', None, None, None, None),
            ('host.tx_max', 'host_c', 'TX_MAX', None, None, None, None),
            ('coop.players', 'host_h', 'SST_COOP_PLAYERS', None, None, None, None)):
        v, w = define(c_key, c_name)
        add(fact, hex(v) if 'profile' in fact or 'params' in fact else v, w)
        if table is not None:
            v, w = relay_entry(table, at, rkey, tname)
            add(fact, hex(v) if 'profile' in fact or 'params' in fact else v, w)
    for fact, pattern in (('frame.max', r'^const MAX_FRAME = ([^;]+);'), ('host.tx_max', r'^const TX_MAX = ([^;]+);'),
                          ('coop.players', r'^const COOP_PLAYERS = ([^;]+);')):
        m = relay.search(pattern, fact, re.M)
        add(fact, evaluate(m.group(1), {}, fact), relay.where(m.start()))
    m = doc.search(r'counts type \+ body, 1 \.\. (\d+)\)', 'the TCP frame limit')
    add('frame.max', m.group(1), doc.where(m.start()))
    v, w = define('host_c', 'FRAME_MAX')
    add('host.frame_max', v, w)
    m = doc.search(r'The (\d+)-byte frame limit', 'the built-in host frame limit')
    add('host.frame_max', m.group(1), doc.where(m.start()))
    host_frame_max = v

    # Prop phases (C enum vs relay PROP vs docs).
    phases, at = c_enum(s['props_h'], 'SST_PROP_CARRY', {}, 'SstPropPhase')
    for name in ('CARRY', 'PLACE', 'THROW', 'BREAK', 'DROP', 'REVOKE'):
        if 'SST_PROP_' + name not in phases:
            raise ExtractError(f'SstPropPhase lacks SST_PROP_{name} in {s["props_h"].rel}')
        add(f'prop.phase.{name}', phases['SST_PROP_' + name], s['props_h'].where(at))
        v, w = relay_entry(PROP, prop_at, name, 'PROP')
        add(f'prop.phase.{name}', v, w)
    m = doc.search(r'phase byte set to ((?:\d \w+,? (?:or )?)+)', 'the 0x36 phase list')
    for p in re.finditer(r'(\d) (THROW|BREAK|DROP|REVOKE|PLACE)', m.group(1)):
        add(f'prop.phase.{p.group(2)}', p.group(1), doc.where(m.start()))
    m = doc.search(r'phase u8 \((\d) carry, ?(\d) place\)', 'the 0x32 phase list')
    add('prop.phase.CARRY', m.group(1), doc.where(m.start()))
    add('prop.phase.PLACE', m.group(2), doc.where(m.start()))

    # UDP datagram magic and header.
    m = s['udp_h'].search(r'memcpy\(out,"(\w{4})",4\)', 'the UDP magic')
    add('udp.magic', m.group(1), s['udp_h'].where(m.start()))
    m = relay.search(r"const MAGIC = Buffer\.from\('(\w{4})'\)", 'the UDP magic')
    add('udp.magic', m.group(1), relay.where(m.start()))
    m = doc.search(r'u8\[4\] magic = "(\w{4})"', 'the UDP magic')
    add('udp.magic', m.group(1), doc.where(m.start()))
    block = doc.search(r'```\n(u8\[4\] magic.*?)```', 'the UDP datagram layout', re.S)
    add('udp.header', doc_fields(block.group(1), 'the UDP datagram layout'), doc.where(block.start()))
    m = doc.search(r'Each datagram is at most (\d+) bytes', 'the UDP datagram limit')
    add('udp.max', m.group(1), doc.where(m.start()))
    m = host.search(r'now-p->udp_probe_at<(\d+)\)', 'the UDP probe spacing')
    add('udp.probe_gap_ms', m.group(1), host.where(m.start()))
    v, w = relay_entry(UDP, udp_at, 'PROBE_GAP_MS', 'UDP')
    add('udp.probe_gap_ms', v, w)
    m = doc.search(r'at most one per (\d+) ms\) sets', 'the UDP probe spacing')
    add('udp.probe_gap_ms', m.group(1), doc.where(m.start()))
    # Every key of the relay's protocol tables must be compared above, or this check would
    # silently ignore a constant added on one side only.
    relay_compared.update({('UDP', 'OFFER'), ('UDP', 'READY'), ('UDP', 'SCENE')})  # message types
    for tname, table in (('UDP', UDP), ('PROP', PROP), ('PICKUP', PICKUP)):
        for key in table:
            if (tname, key) not in relay_compared:
                raise ExtractError(f'{relay.rel} {tname}.{key} has no C/doc counterpart in check-protocol.py')

    # ---- message types
    anim_type, w = define('anim_h', 'SST_ANIM_TYPE')
    udp_types, udp_enum_at = c_enum(s['udp_h'], 'SST_UDP_OFFER', {}, 'the UDP message enum')
    udp_named = {'UDP_' + k[len('SST_UDP_'):]: v for k, v in udp_types.items()}
    client, client_at = c_enum(net_c, 'T_HELLO', {'SST_ANIM_TYPE': anim_type}, 'the client message enum')
    client = {k[2:]: v for k, v in client.items() if k.startswith('T_')}
    hosted, host_at = c_enum(host, 'HELLO', {'SST_ANIM_TYPE': anim_type}, 'the host message enum')
    hosted = {ALIASES.get(k, k): v for k, v in hosted.items()}
    relay_types = dict(T)
    for k, v in UDP.items():
        if k in ('OFFER', 'READY', 'SCENE'):
            relay_types['UDP_' + k] = v
    documented = {}
    table = doc.search(r'^\| Type \| Name \|.*?\n((?:\|.*\n)+)', 'the Messages table', re.M)
    rows = {}
    for row in re.finditer(r'^\| (0x[0-9a-fA-F]+) \| (\w+) \|([^\n]*)$', table.group(1), re.M):
        name = ALIASES.get(row.group(2), row.group(2))
        if name in documented:
            raise ExtractError(f'{name} is listed twice in the Messages table of {doc.rel}')
        documented[name] = int(row.group(1), 16)
        rows[name] = (row.group(3), table.start(1) + row.start())
    # The client and host share sst_udp.h for the UDP_* control types; their own enums hold the rest.
    tables = (('client', client, net_c, client_at, False),
              ('host', hosted, host, host_at, False),
              ('udp', udp_named, s['udp_h'], udp_enum_at, True),
              ('relay', relay_types, relay, t_at, None),
              ('docs', documented, doc, table.start(), None))
    names = sorted(set().union(*(t for _, t, _, _, _ in tables)))
    for name in names:
        for label, t, src, at, udp_only in tables:
            if udp_only is not None and udp_only != name.startswith('UDP_'):
                continue
            add(f'type.{name}', f'0x{t[name]:02x}' if name in t else 'absent', src.where(at))
    for label, t, src, at, _ in (('client', {**client, **udp_named}, net_c, client_at, 0),
                                 ('host', {**hosted, **udp_named}, host, host_at, 0)) + tables[3:]:
        seen, clashes = {}, []
        for name, value in t.items():
            if value in seen:
                clashes.append(f'{seen[value]}={name}=0x{value:02x}')
            seen[value] = name
        add(f'type.unique-ids.{label}', ' '.join(clashes) or 'unique', src.where(at))
        add(f'type.unique-ids.{label}', 'unique', 'required: one name per type id')

    # ---- fixed body sizes: built-in host parser
    host_cases = case_blocks(host, r'static void receive_frame\(', r'\bcase (\w+):', 'the host dispatch switch')
    host_names = {'SST_UDP_READY': 'UDP_READY', 'SST_UDP_SCENE': 'UDP_SCENE'}

    def host_size(text, what):
        m = re.search(r'\bn\s*-\s*off\s*!=\s*(\d+)', text)
        if m:
            return str(size_after_stage(int(m.group(1))))
        m = re.search(r'\bn\s*>=\s*(\d+)\s*&&\s*n\s*<=\s*(\w+)', text)
        if m:
            return f'{m.group(1)}..{evaluate(m.group(2), {**defines["rig_h"]}, what)}'
        sizes = re.findall(r'\bn\s*[!=]=\s*(\d+)', text)
        if sizes:
            return exact(*map(int, sizes))
        if re.search(r'\bif\s*\(\s*n\s*\)', text):
            return '0'
        raise ExtractError(f'cannot find the body length check of {what} in {host.rel}')

    for label, (text, at) in host_cases.items():
        name = host_names.get(label, ALIASES.get(label, label))
        if name in FIXED_BODIES and name not in ('ANIM', 'HELLO'):
            add(f'body.{name}', host_size(text, f'case {label}'), host.where(at))
    for name in ('PING', 'SCENE', 'POSE', 'FLAG', 'WORLD_REQUEST', 'CHEST', 'RESYNC', 'ENEMY', 'MOTION', 'SKEL',
                 'UDP_READY', 'UDP_SCENE'):
        if f'body.{name}' not in facts.values or not any(w.startswith(host.rel) for _, w in facts.values[f'body.{name}']):
            raise ExtractError(f'the host dispatch switch in {host.rel} has no case for {name}')
    text, at = function_body(host, r'static void udp_context\(', 'udp_context')
    m = re.search(r'uint8_t b\[(\d+)\]', text)
    if not m:
        raise ExtractError(f'cannot find the UDP_SCENE reply buffer in {host.rel} udp_context')
    add('body.UDP_SCENE.reply', m.group(1), host.where(at))
    m = host.search(r'queue\(p,\s*SST_UDP_OFFER,\s*[^,]+,\s*(\d+)\)', 'the UDP_OFFER send')
    add('body.UDP_OFFER', m.group(1), host.where(m.start()))
    # Fatal ERROR reasons the relay reproduces (relay_parity_test compares them byte for byte).
    host_errors = {}
    for label, (text, at) in host_cases.items():
        m = re.search(r'fail\(p,\s*"([^"]+)"\)', text)
        call = re.match(r'\s*(\w+)\(h,\s*p,\s*b,\s*n\);', text)
        if not m and call:  # the case delegates to a handler, e.g. pickup_request
            helper, at = function_body(host, r'static \w+ ' + call.group(1) + r'\(', call.group(1))
            m = re.search(r'fail\(p,\s*"([^"]+)"\)', helper)
        if m:
            host_errors[ALIASES.get(label, label)] = (m.group(1), host.where(at))
    m = host.search(r'fail\(p,\s*"(Invalid join request)"\)', 'the HELLO failure')
    host_errors['HELLO'] = (m.group(1), host.where(m.start()))

    # ---- relay parser
    # `case UDP.SCENE:` and `case T.SCENE:` share a label name; keep them apart by their prefix.
    relay_cases = {}
    m = relay.search(r'function onFrame\(', 'onFrame')
    brace = relay.text.index('{', relay.text.index('switch', m.start()))
    body = relay.text[brace:balanced(relay.text, brace)]
    labels = list(re.finditer(r'\bcase (T|UDP)\.(\w+):', body))
    for i, lm in enumerate(labels):
        stop = labels[i + 1].start() if i + 1 < len(labels) else len(body)
        name = lm.group(2) if lm.group(1) == 'T' else 'UDP_' + lm.group(2)
        relay_cases[name] = (body[lm.end():stop], brace + lm.start())

    def relay_size(text, what):
        m = re.search(r'body\.length\s*-\s*r\.o\s*!==\s*(\d+)', text)
        if m:
            head = count_js_reader(text[:m.start()], what)
            return str(head + Size(int(m.group(1))))
        m = re.search(r'r\.o\s*!==\s*body\.length', text)
        if m:
            return str(count_js_reader(text[:m.start()], what))
        m = re.search(r'body\.length\s*!==\s*1\s*\+\s*n\s*\+\s*(\d+)\s*\+\s*(\d+)', text)
        if m:
            return str(Size(1 + int(m.group(1)) + int(m.group(2)), 1))
        m = re.search(r'body\.length\s*<\s*(\d+)\s*\|\|\s*body\.length\s*>\s*(\d+)', text)
        if m:
            return f'{m.group(1)}..{m.group(2)}'
        sizes = re.findall(r'body\.length\s*[!=]==\s*(\d+)', text)
        if sizes:
            return exact(*map(int, sizes))
        if re.search(r'if\s*\(\s*body\.length\s*\)', text):
            return '0'
        raise ExtractError(f'cannot find the body length check of {what} in {relay.rel}')

    for name in ('PING', 'SCENE', 'FLAG', 'WORLD_REQUEST', 'CHEST', 'RESYNC', 'ENEMY', 'ANIM', 'SKEL',
                 'UDP_READY', 'UDP_SCENE'):
        if name not in relay_cases:
            raise ExtractError(f'the relay onFrame switch in {relay.rel} has no case for {name}')
        text, at = relay_cases[name]
        add(f'body.{name}', relay_size(text, f'case {name}'), relay.where(at))
    for name, fn in (('POSE', 'onPose'), ('MOTION', 'onMotion')):
        text, at = function_body(relay, r'function ' + fn + r'\(', fn)
        add(f'body.{name}', relay_size(text, fn), relay.where(at))
    text, at = function_body(relay, r'function udpPoseValid\(', 'udpPoseValid')
    add('body.POSE', relay_size(text.replace('pose.length', 'body.length'), 'udpPoseValid'), relay.where(at))
    m = relay.search(r'payload\.length\s*!==\s*payload\[0\]\s*\+\s*(\d+)', 'the UDP MOTION length check')
    add('body.MOTION', Size(int(m.group(1)), 1), relay.where(m.start()))
    m = relay.search(r'function udpContext\(o\)\s*\{\s*return frame\(UDP\.SCENE,([^;]*)\);', 'udpContext')
    reply = Size(0)
    for f in re.finditer(r'\bu(16|32)\(', m.group(1)):
        reply = reply + Size(int(f.group(1)) // 8)
    add('body.UDP_SCENE.reply', reply, relay.where(m.start()))
    m = relay.search(r'token\s*=\s*crypto\.randomBytes\((\d+)\)', 'the UDP_OFFER token')
    add('body.UDP_OFFER', m.group(1), relay.where(m.start()))
    m = relay.search(r'const FATAL = \{(.*?)\};', 'the FATAL reasons', re.S)
    relay_errors = {e.group(1): e.group(2) for e in re.finditer(r"\[T\.(\w+)\]:\s*'([^']*)'", m.group(1))}
    if not relay_errors:
        raise ExtractError(f'the FATAL table in {relay.rel} is empty')
    for name, reason in relay_errors.items():
        add(f'error.{name}', reason, relay.where(m.start()))
        if name not in host_errors:
            raise ExtractError(f'relay FATAL lists {name}, but the host case for it never calls fail() ({host.rel})')
        add(f'error.{name}', *host_errors[name])

    # ---- client: sender encoders and receive parsers
    def inline_c(src, name):
        text, _ = function_body(src, r'static void ' + name + r'\(', name)
        return count_c(text, {}, name)
    inline = {'put_pose': inline_c(net_c, 'put_pose'), 'get_pose': inline_c(net_c, 'get_pose'),
              'put_scene': inline_c(net_c, 'put_scene')}
    start_re = re.compile(r'Buf\s+\w+\s*=\s*\{[^}]*\}\s*;|\b\w+\.n\s*=\s*0\s*;')
    for name in ('HELLO', 'PING', 'SCENE', 'POSE', 'FLAG', 'WORLD_REQUEST', 'RESYNC', 'CHEST', 'ENEMY', 'MOTION',
                 'UDP_READY', 'UDP_SCENE'):
        ident = ('SST_' + name) if name.startswith('UDP_') else 'T_' + name
        sizes = set()
        for site in re.finditer(r'\bqueue_(?:frame|live)\(\s*' + ident + r'\b', net_c.text):
            starts = [b for b in start_re.finditer(net_c.text, max(0, site.start() - 4000), site.start())]
            if not starts:
                raise ExtractError(f'cannot find the buffer for the {name} send at {net_c.where(site.start())}')
            span = net_c.text[starts[-1].end():site.start()]
            try:
                sizes.add(str(count_c(span, inline, f'the {name} send')))
            except ExtractError:
                sizes.add('0')
            first = site.start()
        if not sizes:
            raise ExtractError(f'cannot find a {ident} send in {net_c.rel}')
        add(f'body.{name}', '|'.join(sorted(sizes, key=lambda v: (len(v), v))), net_c.where(first))
    client_cases = case_blocks(net_c, r'static void on_frame_locked\(', r'\bcase (\w+):', 'the client receive switch')
    received = {'T_SCENE': ('SCENE', 2), 'T_POSE': ('POSE', 2), 'T_FLAG': ('FLAG', 2), 'T_CHEST': ('CHEST', 2),
                'T_ENEMY': ('ENEMY', 2), 'T_MOTION': ('MOTION', 2), 'T_PLAYER_JOIN': ('PLAYER_JOIN', 0),
                'T_PLAYER_LEAVE': ('PLAYER_LEAVE', 0), 'T_ERROR': ('ERROR', 0), 'SST_UDP_SCENE': ('UDP_SCENE.reply', 0)}
    for label, (name, sender) in received.items():
        if label not in client_cases:
            raise ExtractError(f'the client receive switch in {net_c.rel} has no case {label}')
        text, at = client_cases[label]
        m = re.search(r'r\.o\s*[!=]=\s*n\b', text)
        if not m:
            raise ExtractError(f'case {label} in {net_c.rel} lacks its exact-length check (r.o != n or r.o == n)')
        size = count_c(text[:m.start()], inline, f'case {label}') + Size(-sender)
        add(f'body.{name}', size, net_c.where(at))
    for label, name, sender in (('T_PONG', 'PONG', 0), ('T_WORLD_DONE', 'WORLD_DONE', 0), ('T_RESYNC', 'RESYNC', 2),
                                ('SST_UDP_OFFER', 'UDP_OFFER', 0)):
        text, at = client_cases[label] if label in client_cases else (None, None)
        if text is None:
            raise ExtractError(f'the client receive switch in {net_c.rel} has no case {label}')
        sizes = re.findall(r'\bn\s*==\s*(\d+)', text)
        if not sizes:
            raise ExtractError(f'case {label} in {net_c.rel} lacks its length check')
        add(f'body.{name}', exact(*(int(v) - sender for v in sizes)), net_c.where(at))
    text, at = function_body(s['udp_h'], r'static inline bool sst_udp_pose_valid\(', 'sst_udp_pose_valid')
    m = re.search(r'n\s*!=\s*(\d+)', text)
    if not m:
        raise ExtractError(f'cannot find the pose length in sst_udp_pose_valid ({s["udp_h"].rel})')
    add('body.POSE', m.group(1), s['udp_h'].where(at))

    # Codecs: props, pickups, enemy animation, skeleton segments.
    props = s['props_c']
    text, at = function_body(props, r'static void write_body\(', 'write_body')
    add('prop.base', count_c(text, {}, 'write_body'), props.where(at))
    for pattern, what in ((r'need = (\d+) \+ n;', 'sst_prop_encode'), (r'size != (\d+) \+ n\)', 'sst_prop_decode'),
                          (r'need = (\d+) \+ n \+ event_tail', 'sst_prop_event_encode')):
        m = props.search(pattern, what)
        add('prop.base', Size(int(m.group(1)), 1), props.where(m.start()))
    m = props.search(r'event_tail\(SstPropPhase phase\)\s*\{\s*return phase == SST_PROP_THROW \? (\d+) : '
                     r'phase == SST_PROP_REVOKE \? (\d+) : 0;', 'event_tail')
    add('prop.tail.THROW', m.group(1), props.where(m.start()))
    add('prop.tail.REVOKE', m.group(2), props.where(m.start()))
    m = relay.search(r'phase === PROP\.THROW \? (\d+) : phase === PROP\.REVOKE \? (\d+) : 0', 'the 0x36 tail')
    add('prop.tail.THROW', m.group(1), relay.where(m.start()))
    add('prop.tail.REVOKE', m.group(2), relay.where(m.start()))
    m = relay.search(r'b\.length !== (\d+) \+ n \+ tail', 'the prop length check')
    add('prop.base', Size(int(m.group(1)), 1), relay.where(m.start()))
    m = doc.search(r'exact length ?(\d+) ?\+ ?stageLength', 'the 0x32 length')
    add('prop.base', Size(int(m.group(1)), 1), doc.where(m.start()))
    m = doc.search(r'exactly (\d+)\+stageLength\+tail,\s+at most\s+(\d+)\s+bytes', 'the 0x36 length')
    add('prop.base', Size(int(m.group(1)), 1), doc.where(m.start()))
    add('prop.event_wire_max', m.group(2), doc.where(m.start()))
    m = doc.search(r'THROW adds velocity f32x(\d)', 'the THROW tail')
    add('prop.tail.THROW', 4 * int(m.group(1)), doc.where(m.start()))
    m = doc.search(r'REVOKE adds the\s+winning holder ID (u16|u32)', 'the REVOKE tail')
    add('prop.tail.REVOKE', TYPE_BYTES[m.group(1)], doc.where(m.start()))

    pick = s['pickup_c']
    text, at = function_body(pick, r'static void write_pickup\(', 'write_pickup')
    request = count_c(text, {}, 'write_pickup') + Size(1)  # + direction byte
    add('pickup.request', request, pick.where(at))
    # The request and the direction-3 refusal share one layout: two encoders and two decoders.
    for pattern, offset, what in ((r'need=(\d+)\+stage_length\(&p->scene\);', 0, 'the request/refusal encoders'),
                                  (r'size<(\d+) \|\| size>SST_PICKUP_WIRE_MAX\)return false;\s*Reader r=\{[^}]*\};'
                                   r'SstPickup p=', -1, 'the request/refusal decoders')):
        found = list(re.finditer(pattern, pick.text))
        if len(found) != 2:
            raise ExtractError(f'expected 2 matches for {what} in {pick.rel}, found {len(found)}')
        for m in found:
            add('pickup.request', Size(int(m.group(1)) + offset, 1), pick.where(m.start()))
    m = pick.search(r'need=(\d+)\+stage_length\(&c->pickup\.scene\);', 'sst_pickup_commit_encode')
    add('pickup.commit', Size(int(m.group(1)), 1), pick.where(m.start()))
    m = pick.search(r'size<(\d+) \|\| size>SST_PICKUP_WIRE_MAX\)return false;\s*Reader r=\{[^}]*\};SstPickupCommit',
                    'sst_pickup_commit_decode')
    add('pickup.commit', Size(int(m.group(1)) - 1, 1), pick.where(m.start()))
    text, at = function_body(pick, r'size_t sst_pickup_commit_encode\(', 'sst_pickup_commit_encode')
    m = re.search(r'write_pickup\(&w,&c->pickup\);(.*?)return', text, re.S)
    if not m:
        raise ExtractError(f'cannot find the commit tail in {pick.rel}')
    add('pickup.commit', request + count_c(m.group(1), {}, 'the commit tail'), pick.where(at))
    m = relay.search(r'b\.length < (\d+) \|\| b\.length > PICKUP\.WIRE_MAX', 'pickupDecode')
    add('pickup.request', Size(int(m.group(1)) - 1, 1), relay.where(m.start()))
    m = relay.search(r'b\.length !== (\d+) \+ n\) return null', 'pickupDecode exact length')
    add('pickup.request', Size(int(m.group(1)), 1), relay.where(m.start()))
    m = relay.search(r'Buffer\.alloc\((\d+) \+ stage\.length\);\s*let o = 0;\s*b\[o\+\+\] = 3', 'pickupRefusalBody')
    add('pickup.request', Size(int(m.group(1)), 1), relay.where(m.start()))
    m = relay.search(r'Buffer\.alloc\((\d+) \+ stage\.length\);\s*let o = 0;\s*b\[o\+\+\] = snapshot', 'pickupCommitBody')
    add('pickup.commit', Size(int(m.group(1)), 1), relay.where(m.start()))
    section = doc.search(r'### Collected pickups.*?(?=\n### )', 'the pickup section', re.S)
    m = re.search(r'at most ?(\d+) ?bytes here', section.group(0))
    if not m:
        raise ExtractError(f'cannot find the pickup size bound in {doc.rel}')
    add('pickup.commit_max', m.group(1), doc.where(section.start() + m.start()))

    anim = s['anim_c']
    text, at = function_body(anim, r'size_t sst_anim_encode\(', 'sst_anim_encode')
    add('body.ANIM', count_c(text, {}, 'sst_anim_encode'), anim.where(at))
    suffix, w = define('anim_h', 'SST_ANIM_WIRE_SUFFIX')
    for pattern, what in ((r'need = 1 \+ n \+ (\d+) \+ SST_ANIM_WIRE_SUFFIX', 'sst_anim_encode'),
                          (r'n != 1 \+ len \+ (\d+) \+ SST_ANIM_WIRE_SUFFIX', 'sst_anim_decode')):
        m = anim.search(pattern, what)
        add('body.ANIM', Size(1 + int(m.group(1)) + suffix, 1), anim.where(m.start()))
    v, w = define('anim_h', 'SST_ANIM_WIRE_MAX')
    add('anim.wire_max', v, w)

    rig = s['rig_c']
    seg_max, w = define('rig_h', 'SST_RIG_SEGMENT_MAX')
    m = rig.search(r'n < (\d+) \|\| n > SST_RIG_SEGMENT_MAX', 'sst_rig_decode')
    add('body.SKEL', f'{m.group(1)}..{seg_max}', rig.where(m.start()))
    m = s['skel_doc'].search(r'each at most (\d+) bytes', 'the SKEL segment limit')
    skel_doc_max = (int(m.group(1)), s['skel_doc'].where(m.start()))

    # ---- docs: Messages table bodies and the body sections
    def section_block(title, what):
        m = doc.search(r'^### ' + re.escape(title) + r'[^\n]*\n.*?```\n(.*?)```', what, re.M | re.S)
        return doc_fields(m.group(1), what), doc.where(m.start())

    for name, (cells, at) in rows.items():
        columns = cells.split('|')
        if len(columns) < 4:
            raise ExtractError(f'the {name} row of the Messages table in {doc.rel} lacks a column')
        body = columns[1].strip()
        where = doc.where(at)
        if name == 'SKEL':
            m = re.search(r'(\d+)\.\.(\d+) bytes', body)
            if not m:
                raise ExtractError(f'the SKEL row of the Messages table in {doc.rel} lacks its size range')
            add('body.SKEL', f'{m.group(1)}..{m.group(2)}', where)
            continue
        if name in DOC_ROWS_ELSEWHERE:
            continue
        if 'see ' in body:
            raise ExtractError(f'the {name} row of the Messages table in {doc.rel} points elsewhere; list it in '
                               f'DOC_ROWS_ELSEWHERE if its layout is checked from another section')
        if name == 'UDP_SCENE':
            request, _, reply = body.partition('reply:')
            add('body.UDP_SCENE', doc_fields(','.join(re.findall(r'`([^`]*)`', request)), 'UDP_SCENE'), where)
            add('body.UDP_SCENE.reply', doc_fields(','.join(re.findall(r'`([^`]*)`', reply)), 'UDP_SCENE reply'), where)
            continue
        fields = re.findall(r'`([^`]*)`', body)
        options = []
        if re.match(r'(empty|none)\b', body):
            options.append(Size(0))
        if fields:
            options.append(doc_fields(','.join(fields), f'the {name} row'))
        if not options:
            raise ExtractError(f'cannot read the body of {name} in the Messages table of {doc.rel}')
        add(f'body.{name}', exact(*options), where)
    v, where = section_block('POSE body', 'the POSE body')
    add('body.POSE', v, where)
    m = doc.search(r'^### POSE body \((\d+) bytes\)', 'the POSE heading', re.M)
    add('body.POSE', m.group(1), doc.where(m.start()))
    for title, name in (('ENEMY body', 'ENEMY'), ('MOTION body', 'MOTION'), ('ENEMY_ANIM body', 'ANIM')):
        v, where = section_block(title, f'the {name} body')
        add(f'body.{name}', v, where)
    for title, name in (('MOTION body', 'MOTION'), ('ENEMY_ANIM body', 'ANIM')):
        m = doc.search(r'^### ' + title + r'.*?The suffix after stage/room/layer is (\d+) bytes', f'the {name} suffix',
                       re.M | re.S)
        add(f'body.{name}', Size(1 + 2 + int(m.group(1)), 1), doc.where(m.start()))

    extract_more(s, facts, define, {'host_cases': host_cases, 'relay_cases': relay_cases,
                                    'client_cases': client_cases, 'rows': rows, 'host_errors': host_errors,
                                    'relay_errors': relay_errors, 'host_names': host_names})

    # ---- derived limits: every source's maxima must follow from the agreed layouts
    def single(fact):
        values = {v for v, _ in facts.values[fact]}
        return next(iter(values)) if len(values) == 1 else None

    def fixed_of(fact):
        v = single(fact)
        m = re.fullmatch(r'(\d+)\+1s', v or '')
        return int(m.group(1)) if m else None

    base = fixed_of('prop.base')
    if base is not None:
        add('prop.wire_max', base + STAGE_MAX, f'prop.base {base} + {STAGE_MAX}-byte stage')
        tail = single('prop.tail.THROW')
        if tail is not None:
            add('prop.event_wire_max', base + STAGE_MAX + int(tail), f'prop.base + stage + THROW tail {tail}')
    commit = fixed_of('pickup.commit')
    if commit is not None:
        add('pickup.commit_max', commit + STAGE_MAX, f'pickup.commit {commit} + {STAGE_MAX}-byte stage')
        wire_max = single('pickup.wire_max')
        if wire_max is not None and commit + STAGE_MAX > int(wire_max):
            add('pickup.fits_wire_max', 'no', f'pickup.commit + stage > SST_PICKUP_WIRE_MAX {wire_max}')
            add('pickup.fits_wire_max', 'yes', 'required')
    anim_fixed = fixed_of('body.ANIM')
    if anim_fixed is not None:
        add('anim.wire_max', anim_fixed + STAGE_MAX, f'body.ANIM + {STAGE_MAX}-byte stage')
    skel = single('body.SKEL')
    if skel is not None:
        add('skel.max', skel.split('..')[1], 'body.SKEL (sst_rig.c, host, relay)')
        add('skel.max', skel_doc_max[0], skel_doc_max[1])
        # A forwarded segment (type + sender id + body) must fit the host's frame limit.
        if 1 + int(skel.split('..')[1]) > host_frame_max:
            add('skel.fits_host_frame', 'no', f'SKEL max + type byte > FRAME_MAX {host_frame_max}')
            add('skel.fits_host_frame', 'yes', 'required')
    for fact in ('prop.wire_max', 'prop.event_wire_max'):
        v = single(fact)
        if v is not None and 1 + int(v) > host_frame_max:
            add(f'{fact}.fits_host_frame', 'no', f'{fact} + type byte > FRAME_MAX {host_frame_max}')
            add(f'{fact}.fits_host_frame', 'yes', 'required')
    return facts


def extract_more(s, facts, define, ctx):
    """Directions, ERROR texts, timing/limit literals and the room transport (worker, launcher, README)."""
    add = facts.add
    net_h, net_c, host, relay, doc = s['net_h'], s['net_c'], s['host_c'], s['relay'], s['doc']
    rooms, rooms_doc, transport = s['rooms'], s['rooms_doc'], s['transport']

    def one(src, fact, pattern, what, scale=1, offset=0, flags=0):
        """Adds every match of `pattern` (group 1, a number or a spelled-out small number)."""
        found = list(re.finditer(pattern, src.text, flags))
        if not found:
            raise ExtractError(f'cannot find {what} in {src.rel} (pattern {pattern!r})')
        for m in found:
            raw = m.group(1).strip().lower()
            value = WORDS[raw] if raw in WORDS else float(raw) if '.' in raw else int(raw, 0)
            add(fact, int(value * scale) + offset, src.where(m.start()))
        return found

    def c_define(fact, key, name, offset=0):
        v, w = define(key, name)
        add(fact, v + offset, w)
        return v

    # ---- direction of every message in the Messages table, against who sends and parses it
    rows = ctx['rows']
    # HELLO is parsed before the dispatch switch, by the not-yet-joined gate.
    host.search(r'if \(!p->id\) \{\s*if \(type == HELLO\)\s*hello\(', 'the host HELLO gate')
    relay.search(r"if \(!state\.p\) \{\s*if \(type !== T\.HELLO\) throw", 'the relay HELLO gate')
    host_accepts = {ctx['host_names'].get(k, ALIASES.get(k, k)) for k in ctx['host_cases']} | {'HELLO'}
    relay_accepts = set(ctx['relay_cases']) | {'HELLO'}
    client_receives = {('UDP_' + k[8:]) if k.startswith('SST_UDP_') else k[2:] for k in ctx['client_cases']}
    client_sends = {('UDP_' + m.group(1)[8:]) if m.group(1).startswith('SST_UDP_') else m.group(1)[2:]
                    for m in re.finditer(r'\bqueue_(?:frame|live|bytes)\(\s*(T_\w+|SST_UDP_\w+)', net_c.text)}
    host_emits = {ALIASES.get(m.group(1), m.group(1)) for m in
                  re.finditer(r'\b(?:packet|queue)\(\s*[^,()]+\s*,\s*([A-Z_]+)\s*,', host.text)}
    host_emits = {('UDP_' + k[8:]) if k.startswith('SST_UDP_') else k for k in host_emits}
    relay_emits = {(m.group(2) if m.group(1) == 'T' else 'UDP_' + m.group(2)) for m in
                   re.finditer(r'\b(?:frame|forwarded)\(\s*(T|UDP)\.(\w+)', relay.text)}
    yes = lambda b: 'yes' if b else 'no'
    for name, (cells, at) in rows.items():
        columns = cells.split('|')
        arrows, body, where = columns[0].strip(), columns[1], doc.where(at)
        if not re.fullmatch(r'[cs](?:→[cs])+(?: / [cs](?:→[cs])+)?', arrows):
            raise ExtractError(f'cannot read the direction {arrows!r} of {name} in {doc.rel}')
        up, down = 'c→s' in arrows, 's→c' in arrows
        add(f'dir.{name}.up', yes(up), where)
        add(f'dir.{name}.up', yes(name in host_accepts), f'{host.rel}:receive_frame')
        add(f'dir.{name}.up', yes(name in relay_accepts), f'{relay.rel}:onFrame')
        # A legacy row is still parsed for older peers, but this client no longer sends it.
        add(f'dir.{name}.client_sends', yes(up and 'legacy' not in body), where)
        add(f'dir.{name}.client_sends', yes(name in client_sends), f'{net_c.rel}:queue_*')
        add(f'dir.{name}.down', yes(down), where)
        add(f'dir.{name}.down', yes(name in client_receives), f'{net_c.rel}:on_frame_locked')
        if arrows == 's→c':  # originated by the server itself, not forwarded
            add(f'dir.{name}.down', yes(name in host_emits), f'{host.rel}:packet/queue')
            add(f'dir.{name}.down', yes(name in relay_emits), f'{relay.rel}:frame/forwarded')

    # ---- strings, identity and the join replay
    str_max = c_define('str.max', 'net_h', 'SST_STR', -1)
    one(relay, 'str.max', r'hstr\(\) \{ const n = this\.u8\(\); if \(n >= (\d+)\)', 'the relay string cap', offset=-1)
    one(relay, 'str.max', r'utf8Prefix\(r\.hstr\(\), (\d+)\)', 'the relay name cut')
    one(relay, 'str.max', r'utf8Prefix\(teamRaw, (\d+)\)', 'the relay team cut')
    one(relay, 'str.max', r'strBuf\(\w+\.(?:nameBytes|teamBytes), (\d+)\)', 'the relay PLAYER_JOIN string caps')
    # PLAYER_JOIN re-sends the joiner's raw name and team bytes on both backends (never a re-encoded string).
    joins = re.findall(r'frame\(T\.PLAYER_JOIN, u16\(\w+\.id\), strBuf\(\w+\.(\w+), \d+\), strBuf\(\w+\.(\w+), \d+\)\)', relay.text)
    if not joins:
        raise ExtractError(f'cannot find the PLAYER_JOIN sends in {relay.rel}')
    for fields in joins:
        add('join.raw_strings', ','.join(fields), relay.where(relay.text.index('frame(T.PLAYER_JOIN')))
    add('join.raw_strings', 'nameBytes,teamBytes', 'required: sst_host.c str() re-sends the raw bytes')
    one(doc, 'str.max', r'rooms and teams are at most (\d+) bytes', 'the name limit')
    one(relay, 'str.wire_max', r'function strBuf\(s, max = (\d+)\)', 'the relay strBuf default')
    one(doc, 'str.wire_max', r'UTF-8 bytes \(max (\d+)\)', 'the string limit')
    c_define('welcome.max', 'net_h', 'SST_MAX_PLAYERS')
    one(doc, 'welcome.max', r'clients reject a list over (\d+)', 'the WELCOME list cap')
    one(relay, 'welcome.max', r'rejects \(finally\) a WELCOME listing more than (\d+) players', 'the WELCOME cap note')
    history = c_define('host.history', 'host_c', 'HISTORY')
    one(relay, 'host.history', r'history\[nextHistory\+\+ % (\d+)\]', 'the relay rejoin history')
    connections, _ = define('host_c', 'CONNECTIONS')
    add('host.reserved_ids', connections + history, 'CONNECTIONS + HISTORY (sst_host.c)')
    one(host, 'host.reserved_ids', r'at most (\d+) of 65535 IDs', 'the reserved id count')
    one(host, 'join.fresh_pose_ms', r'sst_now_ms\(\) - o->last_pose (?:<|>=) (\d+)', 'the host fresh-pose replay')
    one(relay, 'join.fresh_pose_ms', r'nowMs\(\) - o\.poseTime < (\d+)\)', 'the relay fresh-pose replay')
    one(doc, 'join.fresh_pose_ms', r'\(under (one) second old', 'the fresh-pose replay age', scale=1000)

    # ---- ERROR texts
    forms = {}
    for m in re.finditer(r'"Update the mod: protocol mismatch \((you %u|no protocol sent), host %d\)"', host.text):
        forms[m.group(1)] = host.where(m.start())
    if set(forms) != {'you %u', 'no protocol sent'}:
        raise ExtractError(f'cannot find both protocol-mismatch reasons in {host.rel}')
    add('error.proto.text', 'Update the mod: protocol mismatch (you N, host M)', forms['you %u'])
    add('error.proto.missing', 'no protocol sent', forms['no protocol sent'])
    m = relay.search(r"const sent = proto < 0 \? '([^']*)' : `(you) \$\{proto\}`;\s*"
                     r"sock\.end\(frame\(T\.ERROR, strBuf\(`(Update the mod: protocol mismatch \()\$\{sent\}, "
                     r"(relay) \$\{PROTO\}\)`", 'the relay protocol-mismatch reason')
    add('error.proto.missing', m.group(1), relay.where(m.start()))
    add('error.proto.relay_text', f'{m.group(3)}{m.group(2)} N, {m.group(4)} M)', relay.where(m.start()))
    m = doc.search(r'`(Update the mod: protocol mismatch \(you N, host M\))` \(at most (\d+) bytes; the relay\s+'
                   r'says `(relay M)`; a missing value says `([^`]*)`\)', 'the protocol-mismatch rule')
    add('error.proto.text', m.group(1), doc.where(m.start()))
    add('error.proto.relay_text', m.group(1).replace('host M', m.group(3)), doc.where(m.start()))
    add('error.proto.missing', m.group(4), doc.where(m.start()))
    add('str.max', m.group(2), doc.where(m.start()))
    proto = int(re.search(r'^#define SST_PROTO (\d+)$', net_h.text, re.M).group(1))
    for text in ('Update the mod: protocol mismatch (you 65535, host P)', 'Update the mod: protocol mismatch '
                 '(no protocol sent, host P)', 'Update the mod: protocol mismatch (no protocol sent, relay P)'):
        size = len(text.replace('P', str(proto)).encode())
        if size > str_max:
            add('error.proto.fits_str', f'no ({size} bytes)', f'{text} > SST_STR-1')
            add('error.proto.fits_str', 'yes', 'required: str() would cut the reason')
    # Literal ERROR reasons must fit the host's str() cap, or host and relay would send different bytes.
    for src, pattern in ((host, r'\bfail\(p,\s*"([^"]+)"\)'), (relay, r"\bnew Fatal\('([^']+)'\)"),
                         (relay, r"\[T\.\w+\]:\s*'([^']+)'")):
        for m in re.finditer(pattern, src.text):
            if len(m.group(1).encode()) > str_max:
                add('error.fits_str', f'no: {m.group(1)!r}', src.where(m.start()))
                add('error.fits_str', 'yes', 'required: ERROR reasons are at most SST_STR-1 bytes')
    for fact, label, host_re, relay_re in (
            ('error.unsupported_chest', 'Unsupported chest reward', r'fail\(p, "(Unsupported chest reward)"\)',
             r"new Fatal\('(Unsupported chest reward)'\)"),
            ('error.expected_join', 'Expected join request', r'fail\(p, "(Expected join request)"\)',
             r"new Fatal\('(Expected join request)'\)"),
            ('error.frame_size', 'Invalid packet size', r'fail\(p, "(Invalid packet size)"\)',
             r"new Fatal\('(Invalid packet size)'\)")):
        m = host.search(host_re, label)
        add(fact, m.group(1), host.where(m.start()))
        m = relay.search(relay_re, label)
        add(fact, m.group(1), relay.where(m.start()))
    m = doc.search(r'refused with `(Unsupported chest reward)`', 'the unsupported chest reason')
    add('error.unsupported_chest', m.group(1), doc.where(m.start()))
    m = doc.search(r'gets ERROR `(Invalid packet size)`', 'the frame size reason')
    add('error.frame_size', m.group(1), doc.where(m.start()))
    one(doc, 'host.frame_max', r'accepts client frames of at most (\d+) bytes\s+\(type \+ body\)', 'the host frame limit')
    one(doc, 'frame.max', r'The relay does the\s+same outside 1 \.\. (\d+)\.', 'the relay frame limit')
    # Every other fatal reason, as a set: which backend sends it, against the Rules list.
    host_reasons = {m.group(1) for m in re.finditer(r'\bfail\(p,\s*"([^"]+)"\)', host.text)}
    for m in re.finditer(r'\bfail\(p,\s*(SST_\w+)\)', host.text):
        d = s['host_h'].search(r'#define ' + m.group(1) + r' "([^"]+)"', m.group(1))
        host_reasons.add(d.group(1))
    relay_reasons = ({m.group(1) for m in re.finditer(r"\bnew Fatal\('([^']+)'\)", relay.text)} |
                     set(ctx['relay_errors'].values()))
    m = doc.search(r'Other fatal ERROR reasons \(one ERROR, then close\)\. Host and relay: (.*?)\.\s+'
                   r'Built-in host only: (.*?)\.\n', 'the fatal reason list', re.S)
    both = set(re.findall(r'`([^`]+)`', m.group(1)))
    host_only = set(re.findall(r'`([^`]+)`', m.group(2)))
    where = doc.where(m.start())
    for reason in sorted((host_reasons | relay_reasons | both | host_only) - {r for r in host_reasons if
                                                                              r.startswith('Session full')}):
        key = re.sub(r'\W+', '_', reason.lower()).strip('_')
        add(f'error.reason.host.{key}', yes(reason in host_reasons), f'{host.rel}:fail()')
        add(f'error.reason.host.{key}', yes(reason in both | host_only), where)
        add(f'error.reason.relay.{key}', yes(reason in relay_reasons), f'{relay.rel}:Fatal')
        add(f'error.reason.relay.{key}', yes(reason in both), where)
    # Fatal types: the relay closes on exactly the host's malformed core frames, minus the
    # documented 0x32/0x34 exception.
    m = doc.search(r'the relay ignores a malformed ((?:0x[0-9a-f]{2}/?)+) instead of closing', 'the relay exception')
    ignored = {int(v, 16) for v in m.group(1).split('/')}
    T, _ = js_object(relay, 'T')
    host_fatal = {k for k in ctx['host_errors'] if k not in {n for n, v in T.items() if v in ignored}}
    add('error.fatal_types', ','.join(sorted(host_fatal)), f'{host.rel}:fail()')
    add('error.fatal_types', ','.join(sorted(ctx['relay_errors'])), f'{relay.rel}:FATAL')
    # Session full: the host's count is the co-op size; clients retry on the shared prefix.
    one(host, 'coop.players', r'fail\(p, "Session full \((\d+) players\)"\)', 'the host Session full reason')
    one(doc, 'coop.players', r'`Session full \((\d+) players\)` is transient', 'the Session full rule')
    one(rooms, 'coop.players', r'^const MAX_GUESTS = (\d+);', 'MAX_GUESTS', offset=1, flags=re.M)
    one(transport, 'coop.players', r'^MAX_GUESTS = (\d+)$', 'MAX_GUESTS', offset=1, flags=re.M)
    one(rooms_doc, 'coop.players', r'`max_guests:(\d+)`', 'max_guests', offset=1)
    one(rooms_doc, 'coop.players', r'Up to (\w+) guests connect', 'the guest count', offset=1)
    for src, pattern in ((transport, r'SESSION_FULL_TEXT = b"(Session full \((\d+) players: the host plus (\d+) guests\))"'),
                         (doc, r'`(Session full \((\d+) players: the host plus (\d+) guests\))` \(worker 409 `room_full`\)')):
        m = src.search(pattern, 'the room bridge Session full reason')
        add('error.session_full_bridge', m.group(1), src.where(m.start()))
        add('coop.players', m.group(2), src.where(m.start()))
        add('coop.players', int(m.group(3)) + 1, src.where(m.start()))
    m = doc.search(r'Clients match the `([^`]+)`\s+prefix', 'the Session full prefix')
    add('error.session_full_prefix', m.group(1), doc.where(m.start()))
    sites = list(re.finditer(r'strncmp\([^,]+,\s*"(Session full[^"]*)",\s*(\d+)\)', net_c.text))
    if not sites:
        raise ExtractError(f'cannot find the Session full prefix match in {net_c.rel}')
    for m in sites:
        add('error.session_full_prefix', m.group(1)[:int(m.group(2))], net_c.where(m.start()))
    for src, pattern in ((host, r'"(Session full[^"]*)"'), (relay, r"[`'](Session full[^`']*)[`']"),
                         (transport, r'b"(Session full[^"]*)"')):
        for m in re.finditer(pattern, src.text):
            add('error.session_full_prefix', m.group(1)[:len('Session full')], src.where(m.start()))

    # ---- UDP pacing literals
    one(doc, 'udp.timeout_ms', r'missing valid reply for about ([\d.]+) seconds', 'the UDP fallback time', scale=1000)
    one(doc, 'udp.timeout_ms', r'send time is less than ([\d.]+) seconds old', 'the ACK age', scale=1000)
    c_define('udp.probe_ms', 'udp_h', 'SST_UDP_PROBE_MS')
    one(doc, 'udp.probe_ms', r'Probes run every (\d+) ms', 'the probe interval')
    one(host, 'udp.ack_window', r'p->udp_probe-probe<(\d+)', 'the host ACK window')
    one(relay, 'udp.ack_window', r'behind < (\d+) &&', 'the relay ACK window')
    one(doc, 'udp.ack_window', r'ACKs from the last (\w+) probes', 'the ACK window')
    one(host, 'udp.poll_max', r'for \(int attempt=0;attempt<(\d+);attempt\+\+\)', 'the host datagram budget')
    one(doc, 'udp.poll_max', r'at most (\d+) datagrams per poll', 'the datagram budget')
    one(doc, 'udp.motion_spill_ms', r'at most one MOTION per (\d+) ms over TCP', 'the MOTION spill')
    one(doc, 'udp.pose_spill_ms', r'POSE likewise spills to TCP at most once per (\d+) ms', 'the POSE spill')
    for src, grow, init, credit in (
            (s['udp_h'], r'b->rate=good \? \(b->rate<(\d+) \? b->rate\+(\d+) : (\d+)\) : \(b->rate>(\d+) \? b->rate/2 : (\d+)\)',
             r'if \(!b->rate\) (?:\{ )?b->rate=(\d+);', r'b->credit=(\d+)\*share;'),
            (relay, r'b\.rate = good \? \(b\.rate < (\d+) \? b\.rate \+ (\d+) : (\d+)\) : '
                    r'\(b\.rate > (\d+) \? Math\.floor\(b\.rate / 2\) : (\d+)\)',
             r'if \(!b\.rate\) (?:\{ )?b\.rate = (\d+);', r'b\.credit = (\d+) \* share;')):
        m = src.search(grow, 'the UDP budget feedback')
        below, step, top, above, floor = map(int, m.groups())
        where = src.where(m.start())
        add('udp.rate.step', step, where)
        add('udp.rate.max', top, where)
        add('udp.rate.max', below + step, where + ' (grow limit + step)')
        add('udp.rate.floor', floor, where)
        add('udp.rate.floor', above // 2, where + ' (halving limit / 2)')
        one(src, 'udp.rate.initial', init, 'the initial UDP rate')
        one(src, 'udp.rate.initial_credit', credit, 'the initial UDP credit')
        one(src, 'udp.rate.burst_div', r'\bcap\s*=\s*[^;,]*?/\s*(\d+)', 'the UDP burst cap')
    one(doc, 'udp.rate.initial', r'initially about (\d+) kB/s per peer', 'the initial rate', scale=1000)
    one(doc, 'udp.rate.max', r'per peer, up to (\d+) kB/s', 'the rate ceiling', scale=1000)
    one(doc, 'udp.rate.floor', r'\(floor ([\d.]+) kB/s\)', 'the rate floor', scale=1000)
    one(doc, 'udp.rate.step', r'successful probes grow it by (\d+) B/s', 'the rate step')
    m = doc.search(r'with a quarter-second burst', 'the burst')
    add('udp.rate.burst_div', 4, doc.where(m.start()))
    one(doc, 'udp.rate.floor', r'\(always the case at the ([\d.]+) kB/s floor\)', 'the floor note', scale=1000)

    one(relay, 'str.max', r'payload\[0\] >= (\d+) \|\| payload\.length !== payload\[0\] \+', 'the UDP MOTION stage cap',
        offset=-1)
    # Droppable streams: the receiver backlog at which host and relay stop queueing them.
    tx_max, _ = define('host_c', 'TX_MAX')
    for fact, host_re, relay_re, what in (
            ('skel.drop_backlog', r'type == SKEL && to->tx_n >= (\d+ \* 1024)\)',
             r'o\.sock\.writableLength < (\d+)\) send\(o, forwarded\(T\.SKEL', 'SKEL'),
            ('anim.drop_backlog', r'type == ANIM && to->tx_n >= (\d+ \* 1024)\)',
             r'o\.sock\.writableLength < (\d+)\)\s*send\(o, forwarded\(T\.ANIM', 'ANIM'),
            ('motion.drop_backlog', r'type == MOTION && to->tx_n >= (TX_MAX / 2) &&',
             r'o\.sock\.writableLength < (\d+) \|\| udpLive\(o, now\)', 'MOTION')):
        m = host.search(host_re, f'the host {what} backlog limit')
        add(fact, evaluate(m.group(1), {'TX_MAX': tx_max}, fact), host.where(m.start()))
        m = relay.search(relay_re, f'the relay {what} backlog limit')
        add(fact, m.group(1), relay.where(m.start()))
    one(host, 'resync.gap_ms', r'sst_now_ms\(\) - p->last_request >= (\d+)\)', 'the host RESYNC throttle')
    one(relay, 'resync.gap_ms', r'nowMs\(\) - \(p\.lastRequest \|\| 0\) >= (\d+)\)', 'the relay RESYNC throttle')
    one(doc, 'resync.gap_ms', r'RESYNC requests are throttled to (one) per\s+second per sender', 'the RESYNC throttle',
        scale=1000)

    # Value rules both dispatchers enforce before forwarding (a violation is fatal on both).
    for fact, host_re, relay_re in (
            ('flag.kinds', r'if \(n != 4 \|\| b\[0\] >= (\d+)\)', r'body\.length !== 4 \|\| body\[0\] >= (\d+)\)'),
            ('enemy.mode_max', r'\|\| b\[n - 1\] > (\d+)\)', r'\|\| body\[body\.length - 1\] > (\d+)\)')):
        one(host, fact, host_re, fact)
        one(relay, fact, relay_re, fact)
    one(doc, 'enemy.mode_max', r'u8 mode\s+\(0 = damage event, (\d) = health snapshot', 'the ENEMY modes')

    # ---- enemy movement ownership
    c_define('motion.incumbent_ms', 'motion_h', 'SST_MOTION_INCUMBENT_MS')
    one(relay, 'motion.incumbent_ms', r'^const MOTION_INCUMBENT_MS = (\d+);', 'MOTION_INCUMBENT_MS', flags=re.M)
    one(doc, 'motion.incumbent_ms', r'in the exact area within the last (\d+) ms keeps', 'the incumbent window')
    c_define('motion.fresh_ms', 'motion_h', 'SST_MOTION_FRESH_MS')
    one(relay, 'motion.fresh_ms', r'nowMs\(\) - p\.poseTime <= (\d+) &&\s*\(p\.pose\[34\]', 'motionEligible')
    one(doc, 'motion.fresh_ms', r'Eligible players have a pose under (\d+) ms old', 'the eligibility age')
    c_define('motion.join_ms', 'motion_h', 'SST_MOTION_JOIN_MS')
    one(doc, 'motion.join_ms', r'listens (\d+) ms for the current owner', 'the join window')
    capable, _ = define('motion_h', 'SST_MOTION_CAPABLE')
    m = s['motion_c'].search(r'\(flags & (0x[0-9a-f]+)\) == SST_MOTION_CAPABLE', 'sst_motion_eligible')
    add('motion.flags', f'{int(m.group(1), 16):#04x}=={capable:#04x}', s['motion_c'].where(m.start()))
    m = relay.search(r'\(p\.pose\[34\] & (0x[0-9a-f]+)\) === (0x[0-9a-f]+)', 'motionEligible flags')
    add('motion.flags', f'{int(m.group(1), 16):#04x}=={int(m.group(2), 16):#04x}', relay.where(m.start()))
    m = doc.search(r'pose flags with bit (\d)\s+set and bits (\d)/(\d) clear', 'the eligibility flags')
    bits = [int(v) for v in m.groups()]
    add('motion.flags', f'{sum(1 << b for b in bits):#04x}=={1 << bits[0]:#04x}', doc.where(m.start()))
    # POSE byte offsets the host and relay read directly.
    block = doc.search(r'^### POSE body[^\n]*\n.*?```\n(.*?)```', 'the POSE layout', re.M | re.S)
    offsets, at = {}, 0
    for line in block.group(1).splitlines():
        line = re.sub(r'\([^)]*\)', '', line).strip()
        m = re.fullmatch(r'(u8|i8|u16|i16|u32|i32|f32)\s+(\w+)((?:,\s*\w+)*)', line)
        if not m:
            raise ExtractError(f'cannot parse POSE field {line!r} in {doc.rel}')
        for field in [m.group(2)] + re.findall(r'\w+', m.group(3)):
            offsets[field] = at
            at += TYPE_BYTES[m.group(1)]
    for field, patterns in (('health', ((host, r'rd16\(\w+->pose\s*\+\s*(\d+)\)'), (relay, r'pose\.readUInt16LE\((\d+)\)'))),
                            ('equip_flags', ((host, r'->pose\[(\d+)\]'), (relay, r'\bpose\[(\d+)\]')))):
        add(f'pose.offset.{field}', offsets[field], doc.where(block.start()))
        for src, pattern in patterns:
            one(src, f'pose.offset.{field}', pattern, f'the POSE {field} offset')

    # ---- props and pickups: the numbers the prose repeats
    one(doc, 'prop.holds', r'per team, area and key, in at most (\d+) entries', 'the holder table')
    one(doc, 'prop.contest_ms', r'lower-ID CARRY within (\d+) ms', 'the contest window')
    one(doc, 'prop.fresh_ms', r'carry expires after ?(\d+) ?ms', 'the carry expiry')
    c_define('prop.records', 'props_h', 'SST_PROPS')
    one(doc, 'prop.records', r'identity\.?\s*(\d+) vase records', 'the vase record bound')
    one(doc, 'pickup.areas', r'bounded to ?(\d+) ?areas/', 'the pickup area bound')
    one(doc, 'pickup.per_area', r'areas/(\d+) ?pickups each', 'the per-area bound')
    one(doc, 'pickup.per_area', r'the area already holds (\d+) receipts', 'the refusal bound')
    one(doc, 'pickup.records', r'consumption records are bounded ?(\d+)', 'the consumption bound')
    c_define('pickup.retry_ms', 'pickup_h', 'SST_PICKUP_RETRY_MS')
    one(doc, 'pickup.retry_ms', r'local claims retry every (\d+) ms', 'the claim retry')
    attempts = c_define('pickup.attempts', 'pickup_h', 'SST_PICKUP_CLAIM_ATTEMPTS')
    one(doc, 'pickup.attempts', r'after (\d+) unanswered sends', 'the claim attempts')
    add('pickup.away_ms', attempts * define('pickup_h', 'SST_PICKUP_RETRY_MS')[0], 'SST_PICKUP_CLAIM_ATTEMPTS * RETRY_MS')
    one(doc, 'pickup.away_ms', r'away for that long \((\d+) s\)', 'the away time', scale=1000)
    one(host, 'pickup.pose_fresh_ms', r'now - p->last_pose <= (\d+) &&', 'the host pickup pose age')
    one(relay, 'pickup.pose_fresh_ms', r'now - p\.poseTime <= (\d+) && poseValid', 'the relay pickup pose age')
    one(doc, 'host.frame_max', r'The (\d+)-byte frame limit', 'the frame limit')
    one(doc, 'host.tx_max', r'(\d+) KiB per-peer send queue', 'the send queue bound', scale=1024)
    one(relay, 'stage.max', r'function propStageLength\(s\) \{ return /\^\[A-Za-z0-9_\]\{1,(\d+)\}\$/', 'propStageLength')
    one(relay, 'stage.max', r'function animStageOk\(s\) \{ return /\^\[DF\]\[A-Za-z0-9_\]\{0,(\d+)\}\$/', 'animStageOk',
        offset=1)
    one(relay, 'stage.max', r"!/\^\[DF\]\[\^\]\{0,(\d+)\}\$/\.test\(area\.stage\)", 'the MOTION stage check', offset=1)
    one(relay, 'stage.max', r'if \(n < 1 \|\| n > (\d+) \|\| body\.length !== 1 \+ n', 'the ANIM stage check')
    one(s['anim_h'], 'stage.max', r'#define SST_ANIM_WIRE_MAX \(1 \+ (\d+) \+', 'SST_ANIM_WIRE_MAX')
    one(doc, 'stage.max', r'stage string ?\(1\.\.(\d+) ASCII\)', 'the pickup stage')
    one(doc, 'stage.max', r'length-prefixed stage \(1\.\.(\d+) ASCII identifier bytes\)', 'the prop stage')
    add('stage.max', STAGE_MAX, 'check-protocol.py STAGE_MAX (derived limits)')

    # ---- room transport: worker, launcher bridge and server/rooms/README.md
    one(rooms, 'rooms.max_data', r'^const MAX_DATA = (\d+);', 'MAX_DATA', flags=re.M)
    one(transport, 'rooms.max_data', r'^MAX_DATA = (\d+)$', 'MAX_DATA', flags=re.M)
    one(rooms_doc, 'rooms.max_data', r'`max_data_bytes:(\d+)`', 'max_data_bytes')
    one(rooms_doc, 'rooms.max_data', r'\|0–(\d+) opaque TCP bytes', 'the DATA body')
    one(rooms_doc, 'rooms.max_data', r'with a (\d+)-byte cap', 'the guest cap')
    one(rooms, 'rooms.nonce', r'envelope_bytes: (\d+)', 'envelope_bytes')
    one(rooms, 'rooms.nonce', r'const candidate = random\((\d+)\);', 'the credit nonce')
    one(rooms, 'rooms.nonce', r'frame\.set\(payload, (\d+)\)', 'the nonce prefix')
    one(transport, 'rooms.nonce', r'result\.get\("envelope_bytes"\) != (\d+)', 'envelope_bytes')
    one(transport, 'rooms.nonce', r'self\._credit = \(data\[:(\d+)\], len\(data\) - \d+\)', 'the nonce strip')
    one(rooms_doc, 'rooms.nonce', r'`envelope_bytes:(\d+)`', 'envelope_bytes')
    one(rooms_doc, 'rooms.nonce', r'an additional (\d+)-byte cryptographically random credit nonce', 'the nonce')
    one(rooms, 'rooms.close_reason_max', r'encoder\.encode\(reason\)\.slice\(0, (\d+)\)', 'the close reason cut')
    one(rooms, 'rooms.close_reason_max', r'bytes\.length < 7 \|\| bytes\.length > (\d+)\)', 'the CLOSE size', offset=-7)
    one(transport, 'rooms.close_reason_max', r'if len\(raw\) > (\d+):\s*raise TransportError\("Invalid relay close reason"\)',
        'the close reason cap')
    one(rooms_doc, 'rooms.close_reason_max', r'plus 0–(\d+) UTF-8 bytes of reason', 'the close reason')
    m = rooms.search(r'^const MAX_PENDING = ([^,;]+)[,;]', 'MAX_PENDING', re.M)
    add('rooms.max_pending', evaluate(m.group(1), {}, 'MAX_PENDING'), rooms.where(m.start()))
    m = transport.search(r'^MAX_BUFFER = ([^\n]+)$', 'MAX_BUFFER', re.M)
    add('rooms.max_pending', evaluate(m.group(1), {}, 'MAX_BUFFER'), transport.where(m.start()))
    one(rooms_doc, 'rooms.max_pending', r'A guest socket allows at most (\d+) KiB', 'the pending cap', scale=1024)
    one(rooms, 'rooms.max_credits', r'^const MAX_PENDING = [^;]*\bMAX_CREDITS = (\d+);', 'MAX_CREDITS', flags=re.M)
    one(rooms_doc, 'rooms.max_credits', r'allows at most \d+ KiB and (\d+) outstanding frames', 'the credit cap')
    m = rooms.search(r'^const RATE_MESSAGES = (\d+), RATE_BYTES = ([^;]+);', 'the rate limits', re.M)
    rate_messages, rate_bytes = int(m.group(1)), evaluate(m.group(2), {}, 'RATE_BYTES')
    add('rooms.rate_messages', rate_messages, rooms.where(m.start()))
    add('rooms.rate_bytes', rate_bytes, rooms.where(m.start()))
    m = rooms_doc.search(r'at most (\d+) application messages and (\d+) MiB received per one-second window; the host '
                         r'socket, which multiplexes every guest\'s channel, gets (\w+) times that \((\d+) messages, (\d+) MiB\)',
                         'the rate limits')
    where = rooms_doc.where(m.start())
    add('rooms.rate_messages', m.group(1), where)
    add('rooms.rate_bytes', int(m.group(2)) * 1024 * 1024, where)
    guests = define('host_h', 'SST_COOP_PLAYERS')[0] - 1
    add('rooms.host_share', WORDS.get(m.group(3), m.group(3)), where)
    add('rooms.host_share', int(m.group(4)) // int(m.group(1)), where + ' (messages)')
    add('rooms.host_share', int(m.group(5)) // int(m.group(2)), where + ' (MiB)')
    m = rooms.search(r'const share = state\.role === "host" \? MAX_GUESTS : 1;', 'the host rate share')
    add('rooms.host_share', guests, rooms.where(m.start()) + ' (MAX_GUESTS = SST_COOP_PLAYERS - 1)')
    nonce = int(facts.values['rooms.nonce'][0][0])
    max_data = int(facts.values['rooms.max_data'][0][0])
    add('rooms.host_message_max', nonce + 5 + max_data, 'nonce + op/channel + MAX_DATA')
    one(rooms_doc, 'rooms.host_message_max', r'physical Worker → host binary message is (\d+) bytes', 'the host frame')
    add('rooms.guest_message_max', nonce + max_data, 'nonce + MAX_DATA')
    one(rooms_doc, 'rooms.guest_message_max', r'Worker → guest is (\d+) bytes', 'the guest frame')
    for src, pattern in ((rooms, r'^const CODE_ALPHABET = "([A-Z0-9]+)";'), (rooms, r'^const CODE_RE = /\^\[([A-Z0-9]+)\]\{6\}\$/;'),
                         (transport, r'^_CODE = re\.compile\(r"\[([A-Z0-9]+)\]\{6\}'), (rooms_doc, r'Codes use `([A-Z0-9]+)`')):
        m = src.search(pattern, 'the room code alphabet', re.M)
        add('rooms.code_alphabet', m.group(1), src.where(m.start()))
    def close_codes(singles, ranges):
        codes = set()
        for v in singles:
            codes.add(int(v))
        for lo, hi in ranges:
            codes.update(range(int(lo), int(hi) + 1))
        runs, out = sorted(codes), []
        for v in runs:  # collapse consecutive codes into lo..hi
            if out and out[-1][1] == v - 1:
                out[-1][1] = v
            else:
                out.append([v, v])
        return ' '.join(f'{a}..{b}' if a != b else str(a) for a, b in out)
    text, at = function_body(rooms, r'function validClose\(', 'validClose')
    add('rooms.close_codes', close_codes(re.findall(r'code === (\d+)', text),
                                         re.findall(r'code >= (\d+) && code <= (\d+)', text)), rooms.where(at))
    m = transport.search(r'if code not in \(([\d, ]+)\) and not (\d+) <= code <= (\d+):', 'the close code check')
    add('rooms.close_codes', close_codes(re.findall(r'\d+', m.group(1)), [(m.group(2), m.group(3))]),
        transport.where(m.start()))
    # Worker error codes: their HTTP status against the README, and every launcher-mapped code must exist.
    statuses = defaultdict(set)
    for call in re.finditer(r'\bjson\(', rooms.text):
        end = rooms.text.index(')', call.end())
        args = rooms.text[call.end():end]
        codes = re.findall(r'"([a-z]+(?:_[a-z]+)+)"', args)
        numbers = re.findall(r'\b(\d{3})\b', args.split('"')[0])
        if codes and len(codes) == len(numbers):
            for code, number in zip(codes, numbers):
                statuses[code].add(number)
        elif codes:
            raise ExtractError(f'cannot pair the statuses and error codes of {rooms.where(call.start())}')
    if not statuses:
        raise ExtractError(f'no json() error codes in {rooms.rel}')
    m = rooms_doc.search(r'examples include (.*?)\. Public rate checks', 'the README error codes', re.S)
    listed = re.findall(r'`(\w+)` (\d{3})', m.group(1))
    if not listed:
        raise ExtractError(f'no error codes listed in {rooms_doc.rel}')
    for code, number in listed:
        add(f'rooms.error.{code}', '|'.join(sorted(statuses[code])) or 'absent', f'{rooms.rel}:json()')
        add(f'rooms.error.{code}', number, rooms_doc.where(m.start()))
    m = transport.search(r'^ROOM_ERRORS = \{(.*?)^\}', 'ROOM_ERRORS', re.M | re.S)
    mapped = re.findall(r'^    "(\w+)":', m.group(1), re.M)
    if not mapped:
        raise ExtractError(f'ROOM_ERRORS is empty in {transport.rel}')
    for code in mapped:
        add(f'rooms.error_mapped.{code}', 'defined' if code in statuses else 'absent', f'{rooms.rel}:json()')
        add(f'rooms.error_mapped.{code}', 'defined', transport.where(m.start()))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--root', type=Path, default=ROOT, help='source tree to check (default: this one)')
    parser.add_argument('--list', action='store_true', help='print every extracted fact')
    args = parser.parse_args(argv)
    try:
        facts = extract(args.root)
    except ExtractError as error:
        print(f'check-protocol: extraction failed: {error}', file=sys.stderr)
        return 2
    if args.list:
        for fact in sorted(facts.values):
            for value, where in facts.values[fact]:
                print(f'{fact:32} {value:24} {where}')
    bad = facts.mismatches()
    if bad:
        print(f'check-protocol: {len(bad)} protocol mismatch(es):', file=sys.stderr)
        for fact, entries in bad:
            print(f'  {fact}:', file=sys.stderr)
            for value, where in entries:
                print(f'    {value:24} {where}', file=sys.stderr)
        return 1
    files = {w.split(':')[0] for entries in facts.values.values() for _, w in entries} & set(FILES.values())
    print(f'check-protocol: {len(facts.values)} protocol facts agree across {len(files)} files.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
