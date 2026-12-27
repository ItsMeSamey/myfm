#!/usr/bin/env python3
"""Verify the exact generated MyFM outgoing drag icon and transfer receipt.

This reads only isolated fixture logs and generated-byte metadata. It does
not inspect a screen, compositor memory or a user file. SHM format, size and
damage do not imply actual rendered alpha pixels.
"""
import argparse, hashlib, json, os, re, stat
from pathlib import Path

MAX_LOG = 8 * 1024 * 1024
EVENT = re.compile(r'(?:(->)\s+)?\b((?:wl|wp)_[a-z0-9_]+)[#@](\d+)\.([a-z_]+)\((.*)\)\s*$')
REF = lambda kind: rf'{kind}[#@](\d+)'
INT = r'(-?\d+)'

def read_owned(path, maximum):
    st = path.lstat()
    assert stat.S_ISREG(st.st_mode) and st.st_nlink == 1 and 0 < st.st_size <= maximum, path.name
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    with os.fdopen(fd, 'rb') as stream:
        opened = os.fstat(stream.fileno())
        assert (opened.st_dev, opened.st_ino, opened.st_size) == (st.st_dev, st.st_ino, st.st_size)
        actual = stream.read(maximum + 1)
        after = os.fstat(stream.fileno())
        assert (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns) == (
            opened.st_dev, opened.st_ino, opened.st_size, opened.st_mtime_ns)
    assert len(actual) == st.st_size, path.name
    return actual

def rows(raw):
    for i, line in enumerate(raw.decode('utf-8', 'replace').splitlines(), 1):
        m = EVENT.search(line)
        if m:
            yield i, bool(m[1]), m[2], int(m[3]), m[4], m[5]

def match(pattern, args):
    return re.fullmatch(pattern, args)

def ints(args, n):
    value = match(', '.join([INT] * n), args)
    return tuple(map(int, value.groups())) if value else None

def source_receipts(raw):
    surfaces, pools, buffers, viewports, sources, presses = {}, {}, {}, {}, {}, {}
    drags = []
    for line, out, kind, ident, method, args in rows(raw):
        if out and kind == 'wl_compositor' and method == 'create_surface':
            m = match('new id ' + REF('wl_surface'), args); assert m
            sid = int(m[1]); assert sid not in surfaces
            surfaces[sid] = dict(id=sid, create=line, viewport=None, scale=1,
                                 pending={}, commits=[], current=None)
        elif out and kind == 'wl_shm' and method == 'create_pool':
            m = match('new id ' + REF('wl_shm_pool') + r', fd \d+, ' + INT, args); assert m
            pid, size = map(int, m.groups()); assert pid not in pools and size > 0
            pools[pid] = size
        elif out and kind == 'wl_shm_pool' and method == 'resize':
            q = ints(args, 1); assert q and ident in pools and q[0] >= pools[ident]
            pools[ident] = q[0]
        elif out and kind == 'wl_shm_pool' and method == 'destroy':
            pools.pop(ident, None)
        elif out and kind == 'wl_shm_pool' and method == 'create_buffer':
            m = match('new id ' + REF('wl_buffer') + ', ' + ', '.join([INT] * 5), args); assert m
            bid, offset, w, h, stride, fmt = map(int, m.groups())
            assert bid not in buffers and ident in pools and min(w, h, stride) > 0 and offset >= 0
            assert offset + stride * h <= pools[ident], (bid, offset, w, h, stride, pools[ident])
            buffers[bid] = dict(id=bid, create=line, width=w, height=h,
                                stride=stride, format=fmt, offset=offset)
        elif out and kind == 'wl_buffer' and method == 'destroy':
            buffers.pop(ident, None)
        elif out and kind == 'wp_viewporter' and method == 'get_viewport':
            m = match('new id ' + REF('wp_viewport') + ', ' + REF('wl_surface'), args); assert m
            vid, sid = map(int, m.groups()); assert sid in surfaces and vid not in viewports
            viewports[vid] = surfaces[sid]
        elif out and kind == 'wp_viewport' and ident in viewports and method == 'set_destination':
            q = ints(args, 2); assert q and (q == (-1, -1) or min(q) > 0)
            viewports[ident]['pending']['viewport'] = None if q == (-1, -1) else q
        elif out and kind == 'wp_viewport' and method == 'destroy':
            v = viewports.pop(ident, None)
            if v is not None:
                v['pending']['viewport'] = None
        elif out and kind == 'wl_surface' and ident in surfaces:
            s = surfaces[ident]; p = s['pending']
            if method == 'attach':
                m = match('(?:' + REF('wl_buffer') + '|(nil)), ' + INT + ', ' + INT, args)
                assert m
                # Copy metadata from the exact buffer generation at attach;
                # a later object with its reused numeric ID is unrelated.
                p['attachment'] = None if m[2] else buffers[int(m[1])].copy()
                p['attach_line'] = line
            elif method == 'set_buffer_scale':
                q = ints(args, 1); assert q and q[0] > 0
                p['scale'] = q[0]
            elif method in ('offset', 'damage', 'damage_buffer'):
                q = ints(args, 2 if method == 'offset' else 4); assert q
                if method == 'offset':
                    p['offset'] = q
                else:
                    p.setdefault('damage', []).append((method, *q))
            elif method == 'commit':
                if 'attachment' in p: s['current'] = p['attachment']
                if 'viewport' in p: s['viewport'] = p['viewport']
                if 'scale' in p: s['scale'] = p['scale']
                s['commits'].append(dict(line=line, buffer=s['current'],
                    viewport=s['viewport'], scale=s['scale'], attachment='attachment' in p,
                    attach_line=p.get('attach_line'), offset=p.get('offset'), damage=p.get('damage', [])))
                s['pending'] = {}
            elif method == 'destroy':
                surfaces.pop(ident)
        elif not out and kind == 'wl_pointer' and method == 'button':
            q = ints(args, 4); assert q
            if q[2] == 272 and q[3] == 1:
                presses[q[0]] = line
        elif out and kind == 'wl_data_device_manager' and method == 'create_data_source':
            m = match('new id ' + REF('wl_data_source'), args); assert m
            sid = int(m[1]); assert sid not in sources
            sources[sid] = dict(id=sid, create=line, offers=[], actions=None, chosen=[], terminal=[])
        elif kind == 'wl_data_source' and ident in sources:
            s = sources[ident]
            if out and method == 'offer':
                s['offers'].append(args)
            elif out and method == 'set_actions':
                q = ints(args, 1); assert q
                s['actions'] = q[0]
            elif not out and method == 'action':
                q = ints(args, 1); assert q
                s['chosen'].append((line, q[0]))
            elif not out and method in ('cancelled', 'dnd_finished'):
                s['terminal'].append((line, method))
            elif out and method == 'destroy':
                sources.pop(ident)
        elif out and kind == 'wl_data_device' and method == 'start_drag':
            m = match(REF('wl_data_source') + ', ' + REF('wl_surface') + ', ' +
                      REF('wl_surface') + ', ' + INT, args); assert m
            source, origin, icon, serial = map(int, m.groups())
            assert source in sources and origin in surfaces and icon in surfaces
            assert icon != origin and serial in presses
            assert surfaces[icon]['create'] > presses[serial] and presses[serial] < line
            drags.append(dict(line=line, serial=serial, press_line=presses[serial],
                              source=sources[source], origin=origin, icon=surfaces[icon]))
    assert len(drags) == 1, ('one actual synthetic drag required', len(drags))
    drag = drags[0]; s = drag['source']; icon = drag['icon']
    assert s['actions'] == 1 and '"text/uri-list"' in s['offers'] and '"application/x-myfm-local-drag"' in s['offers']
    assert len(s['terminal']) == 1 and s['terminal'][0][0] > drag['line'], s['terminal']
    terminal_line = s['terminal'][0][0]
    before = [c for c in icon['commits'] if c['line'] < drag['line']]
    assert before and before[-1]['buffer'] is not None
    # The current committed icon must be present at start_drag and remain
    # present until terminal. An explicit detach while active is not valid.
    live = [before[-1]] + [c for c in icon['commits']
                            if drag['line'] < c['line'] < terminal_line]
    attached = [c for c in before if c['attachment']]
    assert attached and attached[-1]['buffer'] == before[-1]['buffer']
    initial_attachment = attached[-1]
    return dict(initial_attachment=initial_attachment, source_id=s['id'], source_create=s['create'], origin_surface=drag['origin'],
        icon_surface=icon['id'], icon_create=icon['create'], press_serial=drag['serial'],
        press_line=drag['press_line'], start_line=drag['line'], terminal=s['terminal'][0][1],
        terminal_line=terminal_line, chosen=s['chosen'], live=live)

def target_receipts(raw):
    offers, enters, drops = {}, [], []
    for line, out, kind, ident, method, args in rows(raw):
        if not out and kind == 'wl_data_device' and method == 'data_offer':
            m = match('new id ' + REF('wl_data_offer'), args); assert m
            oid = int(m[1]); assert oid not in offers
            offers[oid] = dict(id=oid, create=line, accept=[], actions=[], chosen=[], receive=[], finish=[])
        elif kind == 'wl_data_offer' and ident in offers:
            o = offers[ident]
            if out and method == 'accept':
                m = match(INT + r', (nil|"[^"\n]+")', args); assert m
                o['accept'].append((line, m[2]))
            elif out and method == 'set_actions':
                q = ints(args, 2); assert q
                o['actions'].append((line, *q))
            elif not out and method == 'action':
                q = ints(args, 1); assert q
                o['chosen'].append((line, q[0]))
            elif out and method == 'receive':
                m = match(r'("[^"\n]+"), fd \d+', args); assert m
                o['receive'].append((line, m[1]))
            elif out and method == 'finish':
                o['finish'].append(line)
            elif out and method == 'destroy':
                offers.pop(ident)
        elif not out and kind == 'wl_data_device' and method == 'enter':
            m = match(INT + ', ' + REF('wl_surface') + r', [\d.-]+, [\d.-]+, ' +
                      REF('wl_data_offer'), args); assert m
            serial, sid, oid = map(int, m.groups()); assert oid in offers
            enters.append(dict(line=line, serial=serial, surface=sid, offer=offers[oid]))
        elif not out and kind == 'wl_data_device' and method == 'drop':
            drops.append(line)
    assert len(enters) == 1, ('one receiving enter required in direct crossing', len(enters))
    return dict(enter=enters[0], drops=drops)

def icon_dimensions(visual, expected_size):
    for c in visual['live']:
        b = c['buffer']; assert b is not None, ('icon detached before terminal', c)
        w, h, stride = b['width'], b['height'], b['stride']
        # The compact card is rectangular, not the old square icon or
        # a view-sized screenshot. Bounds include the pointer margin
        # and ceil rounding at supported fractional DPR up to four.
        assert b['format'] == 0 and 54 <= w <= 1272 and 33 <= h <= 336 and w * 4 <= stride <= 8192, (
            'not a bounded nontrivial ARGB ghost card', b)
        logical = c['viewport'] or (w / c['scale'], h / c['scale'])
        assert 108 <= logical[0] <= 318 and 67 <= logical[1] <= 84 and logical[0] > logical[1] + 25, (
            'not the bounded logical ghost card', logical)
        if expected_size is not None:
            assert logical == tuple(expected_size), (logical, expected_size)
        c['logical_size'] = logical
    # Initial committed visible buffer must be actual ARGB icon pixels at
    # start_drag, not a 1x1 placeholder that only changes later.
    c = visual['initial_attachment']; b = c['buffer']
    assert c['attachment'] and c['attach_line'] < c['line'] and c['line'] < visual['start_line'] and any(
        method == 'damage_buffer' and x == 0 and y == 0 and w == b['width'] and h == b['height']
        for method, x, y, w, h in c['damage']), ('initial icon lacks exact full damage', c)

def transfer_complete(source, target, receipt, tag):
    assert source['terminal'] == 'dnd_finished' and source['chosen'] and source['chosen'][-1][1] == 1
    entry = target['enter']; offer = entry['offer']; drops = target['drops']
    assert len(drops) == 1 and entry['line'] < drops[0], drops
    drop = drops[0]
    accept = [r for r in offer['accept'] if entry['line'] < r[0] < drop]
    act = [r for r in offer['actions'] if entry['line'] < r[0] < drop]
    chosen = [r for r in offer['chosen'] if offer['create'] < r[0] < drop]
    allowed = ('"text/uri-list"', '"application/vnd.portal.filetransfer"')
    assert accept and accept[-1][1] in allowed and act and act[-1][1] & 1 and act[-1][2] == 1
    assert chosen and chosen[-1][1] == 1 and any(r[1] in allowed for r in offer['receive'])
    assert len(offer['finish']) == 1 and drop < offer['finish'][0]
    expected = (tag + ' synthetic exact bytes\n').encode()
    want = dict(exact=True, names=['external % 日本語.txt'],
                sha256=hashlib.sha256(expected).hexdigest(), size=len(expected))
    assert receipt == dict(source=want, destination=want), receipt

def main():
    p = argparse.ArgumentParser()
    p.add_argument('source', type=Path)
    p.add_argument('target', type=Path)
    p.add_argument('receipt', type=Path)
    p.add_argument('--tag', choices=('out-plain', 'out-fm-plain'), required=True)
    p.add_argument('--expected-size', type=int, nargs=2, metavar=('WIDTH', 'HEIGHT'))
    p.add_argument('--baseline', action='store_true',
                   help='precise old 1x1 canceled/absent transfer diagnostic only')
    a = p.parse_args()
    s = source_receipts(read_owned(a.source, MAX_LOG))
    t = target_receipts(read_owned(a.target, MAX_LOG))
    r = json.loads(read_owned(a.receipt, 16384))
    if a.baseline:
        expected = (a.tag + ' synthetic exact bytes\n').encode()
        want = dict(exact=True, names=['external % 日本語.txt'],
                    sha256=hashlib.sha256(expected).hexdigest(), size=len(expected))
        assert s['terminal'] == 'cancelled' and t['drops'] == []
        assert r == dict(source=want, destination=dict(exact=False, names=[], sha256=None, size=None))
        assert all(c['buffer'] is not None and c['buffer']['width'] == c['buffer']['height'] == 1
                   for c in s['live'])
        try:
            icon_dimensions(s, a.expected_size)
        except AssertionError:
            pass
        else:
            raise AssertionError('old 1x1 accepted')
        print(json.dumps(dict(scope='old baseline only', source=s, target=t, bytes=r), sort_keys=True))
        print('MYFM_OLD_GHOST_1X1_WIRE_REJECTED_NO_TRANSFER')
    else:
        icon_dimensions(s, a.expected_size)
        transfer_complete(s, t, r, a.tag)
        print(json.dumps(dict(scope='icon protocol and exact transfer; not compositor pixels',
                              source=s, target=t, bytes=r), sort_keys=True))
        print('MYFM_NATIVE_GHOST_ARGB_BOUNDED_EXACT_TRANSFER_PASS')

if __name__ == '__main__':
    main()
