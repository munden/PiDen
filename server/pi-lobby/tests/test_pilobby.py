#!/usr/bin/env python3
"""Scripted test client for pilobby (protocol v2). Starts the server it is given, drives every message including
abuse, and stops the server. Usage:
    test_pilobby.py [--server ./pilobby] [--valgrind] [--port 27107]
Build the server for sanitizers with:  cc -g -fsanitize=address,undefined -o pilobby-asan pilobby.c
Exit status 0 only if all checks pass and the server shut down cleanly (no sanitizer/valgrind report)."""
import argparse, socket, struct, subprocess, sys, time, os, signal

PROTO = 2
C = dict(HELLO=1, LIST=2, CREATE=3, JOIN=4, LEAVE=5, SETTINGS=6, READY=7, START=8, BCAST=9, END=10, PING=11, TO=12, TOHOST=13)
S = {64: 'WELCOME', 65: 'ERROR', 66: 'LOBBIES', 67: 'LOBBY', 68: 'START', 69: 'RELAY', 70: 'DROP', 71: 'PONG', 72: 'ENDED'}
fails = 0
checks = 0

def check(cond, what):
    print("ok  " if cond else "FAIL", what, flush=True)
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print("FAIL:", what)

def pad(b, n): return b[:n].ljust(n, b'\0')

class Cli:
    def __init__(self, port, name=b'tester', build=0x1234, game=b'goldeneye', hello=True, proto=PROTO):
        self.s = socket.create_connection(('127.0.0.1', port), timeout=3)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = b''
        if hello: self.hello(name, build, game, proto)
    def hello(self, name, build, game, proto=PROTO):
        self.send(C['HELLO'], bytes([proto]) + struct.pack('<I', build) + pad(name, 16) + pad(game, 16))
    def send(self, t, payload=b''):
        self.s.sendall(struct.pack('<HB', len(payload) + 1, t) + payload)
    def raw(self, b): self.s.sendall(b)
    def recv(self, timeout=2.0):
        """next message as (name, payload) or None on timeout; ('EOF', b'') when closed"""
        end = time.time() + timeout
        while True:
            if len(self.buf) >= 2:
                n = struct.unpack('<H', self.buf[:2])[0]
                if len(self.buf) >= n + 2:
                    t = self.buf[2]; p = self.buf[3:n + 2]; self.buf = self.buf[n + 2:]
                    return (S.get(t, t), p)
            left = end - time.time()
            if left <= 0: return None
            self.s.settimeout(left)
            try: d = self.s.recv(65536)
            except socket.timeout: return None
            except ConnectionError: return ('EOF', b'')
            if not d: return ('EOF', b'')
            self.buf += d
    def expect(self, name, timeout=2.0):
        while True:
            m = self.recv(timeout)
            if m is not None and os.environ.get('TDEBUG'): print('  got', m[0], len(m[1]), 'want', name, flush=True)
            if m is not None and m[0] == 'EOF' and name != 'EOF': return None
            if m is None:
                if os.environ.get('TDEBUG'): print('  (timeout waiting for %s)' % name, flush=True)
                return None
            if m[0] == name: return m[1]
    def drain(self, t=0.2):
        out = []
        while True:
            m = self.recv(t)
            if m is None: return out
            out.append(m)
    def close(self): self.s.close()

def parse_lobby(p):
    id_, you, host, mx, st, n = struct.unpack('<IBBBBB', p[:9]); o = 9; mem = []
    for _ in range(n):
        slot, rdy = p[o], p[o + 1]; nm = p[o + 2:o + 18].rstrip(b'\0'); o += 18; mem.append((slot, rdy, nm))
    sl = p[o]; return dict(id=id_, you=you, host=host, max=mx, state=st, members=mem, settings=p[o + 1:o + 1 + sl])

def err_code(p): return p[0]

def run(port):
    # --- handshake ---
    a = Cli(port, b'alice')
    w = a.expect('WELCOME'); check(w is not None and w[0] == PROTO, 'WELCOME with proto 2')
    # wrong version
    b = Cli(port, proto=1); m = b.expect('ERROR'); check(m is not None and err_code(m) == 2, 'wrong proto -> ERROR 2')
    check(b.recv()[0] == 'EOF', 'wrong proto closes'); b.close()
    # not hello first
    b = Cli(port, hello=False); b.send(C['LIST']); m = b.expect('ERROR'); check(m is not None and err_code(m) == 1, 'no HELLO -> ERROR 1')
    check(b.recv()[0] == 'EOF', 'no HELLO closes'); b.close()
    # short hello / bad game ids
    b = Cli(port, hello=False); b.send(C['HELLO'], bytes([PROTO]) + b'xx'); m = b.expect('ERROR'); check(m is not None and err_code(m) == 1, 'short HELLO')
    b.close()
    for g in (b'', b'UPPER', b'bad game', b'a/b'):
        b = Cli(port, game=g); m = b.expect('ERROR'); check(m is not None and err_code(m) == 10, 'bad game id %r -> ERROR 10' % g); b.close()
    # silent connection is closed after the HELLO timeout (5 s)
    sil = Cli(port, hello=False)
    # --- lobbies ---
    a.send(C['LIST']); p = a.expect('LOBBIES'); check(p == b'\0', 'empty list')
    a.send(C['CREATE'], bytes([4]) + pad(b'Facility FFA', 24))
    lo = parse_lobby(a.expect('LOBBY')); check(lo['you'] == 0 and lo['host'] == 0 and lo['max'] == 4 and len(lo['members']) == 1, 'create -> LOBBY, host slot 0')
    lid = lo['id']
    a.send(C['SETTINGS'], b'\x01\x02\x03'); lo = parse_lobby(a.expect('LOBBY')); check(lo['settings'] == b'\x01\x02\x03', 'host settings stored')
    a.send(C['SETTINGS'], bytes(129)); m = a.expect('ERROR'); check(m is not None and err_code(m) == 7, 'settings > 128 refused')
    a.send(C['SETTINGS'], bytes(128)); lo = parse_lobby(a.expect('LOBBY')); check(len(lo['settings']) == 128, '128 settings ok')
    a.send(C['SETTINGS'], b'\x01\x02\x03'); a.expect('LOBBY')
    b = Cli(port, b'bob'); b.expect('WELCOME')
    b.send(C['LIST']); p = b.expect('LOBBIES'); check(p[0] == 1 and struct.unpack('<I', p[1:5])[0] == lid and p[1 + 4 + 3:1 + 4 + 3 + 24].rstrip(b'\0') == b'Facility FFA', 'list shows the lobby')
    other_build = Cli(port, b'carl', build=99); other_build.expect('WELCOME'); other_build.send(C['LIST']); check(other_build.expect('LOBBIES') == b'\0', 'other build sees nothing')
    other_build.send(C['JOIN'], struct.pack('<I', lid)); m = other_build.expect('ERROR'); check(m is not None and err_code(m) == 4, 'other build cannot join'); other_build.close()
    other_game = Cli(port, b'dora', game=b'othergame'); other_game.expect('WELCOME'); other_game.send(C['LIST']); check(other_game.expect('LOBBIES') == b'\0', 'other game sees nothing'); other_game.close()
    b.send(C['JOIN'], struct.pack('<I', 9999)); m = b.expect('ERROR'); check(m is not None and err_code(m) == 4, 'join unknown -> ERROR 4')
    b.send(C['JOIN'], b'\1'); m = b.expect('ERROR'); check(m is not None and err_code(m) == 1, 'short JOIN -> ERROR 1')
    b.send(C['JOIN'], struct.pack('<I', lid)); lob = parse_lobby(b.expect('LOBBY')); check(lob['you'] == 1 and len(lob['members']) == 2, 'join')
    a.expect('LOBBY')
    b.send(C['SETTINGS'], b'x'); m = b.expect('ERROR'); check(m is not None and err_code(m) == 7, 'non-host SETTINGS refused')
    b.send(C['START']); m = b.expect('ERROR'); check(m is not None and err_code(m) == 7, 'non-host START refused')
    a.send(C['START']); m = a.expect('ERROR'); check(m is not None and err_code(m) == 7, 'START before ready refused')
    a.send(C['BCAST'], b'early'); check(not [x for x in b.drain(0.2) if x[0] == 'RELAY'], 'BCAST outside a match is ignored')
    b.send(C['READY'], b'\1'); lo = parse_lobby(b.expect('LOBBY')); check(lo['members'][1][1] == 1, 'ready flag shown'); a.expect('LOBBY')
    c = Cli(port, b'carol'); c.expect('WELCOME'); c.send(C['JOIN'], struct.pack('<I', lid)); c.expect('LOBBY'); a.expect('LOBBY'); b.expect('LOBBY')
    c.send(C['READY'], b'\1'); c.expect('LOBBY'); a.expect('LOBBY'); b.expect('LOBBY')
    # create a 2nd lobby, full-lobby check
    d = Cli(port, b'dave'); d.expect('WELCOME'); d.send(C['CREATE'], bytes([2]) + pad(b'duel', 24)); lo2 = parse_lobby(d.expect('LOBBY'))
    e = Cli(port, b'erin'); e.expect('WELCOME'); e.send(C['JOIN'], struct.pack('<I', lo2['id'])); e.expect('LOBBY')
    f = Cli(port, b'fay'); f.expect('WELCOME'); f.send(C['JOIN'], struct.pack('<I', lo2['id'])); m = f.expect('ERROR'); check(m is not None and err_code(m) == 5, 'full lobby -> ERROR 5')
    f.send(C['CREATE'], bytes([9]) + pad(b'clamped', 24)); lo3 = parse_lobby(f.expect('LOBBY')); check(lo3['max'] == 4, 'max_players clamped to 4')
    f.send(C['LEAVE']); time.sleep(0.1)
    d.send(C['LEAVE']); e.expect('LOBBY'); time.sleep(0.1)
    e.send(C['LIST']); p = e.expect('LOBBIES'); check(p[0] >= 1, 'list after leave')
    for x in (d, e, f): x.close()
    # --- match ---
    a.send(C['START']); st = {}
    for nm, cli in (('a', a), ('b', b), ('c', c)):
        p = cli.expect('START'); check(p is not None, 'START to ' + nm)
        seed, players, you, hostp, sl = struct.unpack('<IBBBB', p[:8]); st[nm] = (players, you, hostp, p[8:8 + sl])
    check(st['a'][0] == 3 and st['a'][1] == 0 and st['b'][1] == 1 and st['c'][1] == 2 and st['a'][2] == 0, 'START numbering and host_player')
    check(st['b'][3] == b'\x01\x02\x03', 'START carries the settings')
    for cli in (a, b, c): cli.drain(0.1)
    a.send(C['BCAST'], b'world1')
    for cli in (b, c):
        p = cli.expect('RELAY'); check(p is not None and p[0] == 0 and p[3] == 0 and p[4:] == b'world1', 'BCAST relayed with from/kind')
    a.send(C['BCAST'], b'world2'); p1 = b.expect('RELAY'); check(struct.unpack('<H', p1[1:3])[0] == 2, 'seq increments'); c.drain(0.1)
    check(not [x for x in a.drain(0.2) if x[0] == 'RELAY'], 'sender does not get its own BCAST')
    a.send(C['TO'], bytes([2]) + b'only-c')
    p = c.expect('RELAY'); check(p is not None and p[3] == 1 and p[4:] == b'only-c', 'TO reaches the one player')
    check(not [x for x in b.drain(0.2) if x[0] == 'RELAY'], 'TO does not reach the others')
    b.send(C['TOHOST'], b'input-b'); p = a.expect('RELAY'); check(p is not None and p[0] == 1 and p[3] == 2 and p[4:] == b'input-b', 'TOHOST reaches the host')
    check(not [x for x in c.drain(0.2) if x[0] == 'RELAY'], 'TOHOST does not reach other clients')
    b.send(C['BCAST'], b'cheat'); m = b.expect('ERROR'); check(m is not None and err_code(m) == 7, 'client BCAST refused')
    b.send(C['TO'], bytes([2]) + b'cheat'); m = b.expect('ERROR'); check(m is not None and err_code(m) == 7, 'client TO refused')
    a.send(C['TOHOST'], b'x'); m = a.expect('ERROR'); check(m is not None and err_code(m) == 7, 'host TOHOST refused')
    a.send(C['BCAST'], bytes(1201)); m = a.expect('ERROR'); check(m is not None and err_code(m) == 1, 'relay > 1200 refused')
    a.send(C['BCAST'], bytes(1200)); p = b.expect('RELAY'); check(p is not None and len(p) == 1204, '1200-byte relay passes'); c.drain(0.1)
    a.send(C['BCAST'], b''); m = a.expect('ERROR'); check(m is not None and err_code(m) == 1, 'empty BCAST refused')
    j = Cli(port, b'late'); j.expect('WELCOME'); j.send(C['JOIN'], struct.pack('<I', lid)); m = j.expect('ERROR'); check(m is not None and err_code(m) == 6, 'join during match -> ERROR 6'); j.close()
    # client drops mid-match
    c.close(); p = a.expect('DROP'); check(p == b'\2', 'DROP for the dropped player'); b.expect('DROP')
    # ping
    a.send(C['PING'], struct.pack('<I', 0xCAFEBABE)); p = a.expect('PONG'); check(p == struct.pack('<I', 0xCAFEBABE), 'PONG echoes token')
    # END
    a.drain(0.1); b.drain(0.1)
    b.send(C['END']); a.send(C['END']); check(a.expect('ENDED') is not None and b.expect('ENDED') is not None, 'END -> ENDED'); lo = parse_lobby(a.expect('LOBBY')); check(lo['state'] == 0 and all(m[1] == 0 for m in lo['members']), 'lobby open again, ready cleared')
    b.expect('LOBBY')
    # host leaves mid-match: the match ends
    b.send(C['READY'], b'\1'); a.expect('LOBBY'); b.expect('LOBBY'); a.send(C['START']); a.expect('START'); b.expect('START'); a.drain(0.1); b.drain(0.1)
    a.close(); check(b.expect('ENDED') is not None, 'host leaving ends the match'); lo = parse_lobby(b.expect('LOBBY')); check(lo['host'] == lo['you'] and lo['state'] == 0, 'client becomes host, lobby open')
    # --- abuse ---
    z = Cli(port, b'abuse'); z.expect('WELCOME')
    z.send(99, b'junk'); m = z.expect('ERROR'); check(m is not None and err_code(m) == 1, 'unknown type -> ERROR 1')
    z.send(C['CREATE'], b'\1'); m = z.expect('ERROR'); check(m is not None and err_code(m) == 1, 'short CREATE -> ERROR 1')
    z.send(C['READY']); z.send(C['LEAVE']); z.send(C['END']); z.send(C['START'])
    z.drain(0.2)
    z.send(C['PING'], b'ab')  # too short, ignored
    z.send(C['PING'], b'abcd'); check(z.expect('PONG') == b'abcd', 'connection survives junk')
    z.raw(struct.pack('<HB', 1500, 2) + bytes(1500)); r = z.recv(); check(r is None or r[0] == 'EOF', 'oversize frame closes')
    z.close()
    z = Cli(port, b'zero'); z.expect('WELCOME'); z.raw(b'\0\0'); r = z.recv(); check(r is not None and r[0] == 'EOF', 'zero-length frame closes'); z.close()
    z = Cli(port, b'frag'); z.expect('WELCOME')
    for byte in struct.pack('<HB', 5, C['PING']) + b'abcd': z.raw(bytes([byte])); time.sleep(0.01)
    check(z.expect('PONG') == b'abcd', 'byte-at-a-time framing works')
    z.raw(struct.pack('<HB', 5, C['PING']) + b'abcd' + struct.pack('<HB', 5, C['PING']) + b'wxyz'); check(z.expect('PONG') == b'abcd' and z.expect('PONG') == b'wxyz', 'two messages in one segment')
    z.close()
    z = Cli(port, b'ctl\x01\x02\xffname'); z.send(C['CREATE'], bytes([2]) + pad(b'ti\x00tle\x01', 24)); z.expect('WELCOME')
    lo = parse_lobby(z.expect('LOBBY')); check(all(32 <= ch < 127 for _, _, nm in lo['members'] for ch in nm), 'names reduced to printable ASCII'); z.close()
    # flood: management messages
    z = Cli(port, b'flood'); z.expect('WELCOME')
    for _ in range(80): z.send(C['LIST'])
    ms = z.drain(0.5); check(any(m[0] == 'ERROR' and err_code(m[1]) == 9 for m in ms), 'management flood -> ERROR 9'); check(sum(1 for m in ms if m[0] == 'LOBBIES') <= 45, 'management flood is dropped')
    # flood: relay traffic until closed
    z.send(C['PING'], b'abcd')
    t0 = time.time()
    try:
        while time.time() - t0 < 5:
            z.raw((struct.pack('<HB', 5, C['PING']) + b'abcd') * 100)
            r = z.recv(0.01)
            if r and r[0] == 'EOF': break
    except OSError: pass
    r = z.recv(0.3)
    while r and r[0] != 'EOF': r = z.recv(0.3)
    check(r is not None and r[0] == 'EOF', 'relay flood closes the connection'); z.close()
    # a hog that never reads cannot block others: send lots, never recv
    h1 = Cli(port, b'hogA'); h1.expect('WELCOME'); h1.send(C['CREATE'], bytes([2]) + pad(b'hog', 24)); lh = parse_lobby(h1.expect('LOBBY'))
    h2 = Cli(port, b'hogB'); h2.expect('WELCOME'); h2.send(C['JOIN'], struct.pack('<I', lh['id'])); h2.expect('LOBBY'); h2.send(C['READY'], b'\1'); h1.expect('LOBBY'); h1.expect('LOBBY')
    h1.send(C['START']); h1.expect('START')
    for _ in range(100):
        h1.send(C['BCAST'], bytes(1200)); time.sleep(0.006)       # h2 never reads: its queue fills, it is cut loose
    ok = Cli(port, b'okay'); ok.expect('WELCOME'); ok.send(C['LIST']); check(ok.expect('LOBBIES') is not None, 'server responsive during a non-reading peer'); ok.close()
    h1.close(); h2.close()
    # silent connection: closed after HELLO timeout
    r = sil.recv(7); check(r is not None and r[0] == 'EOF', 'no HELLO within 5 s -> closed'); sil.close()
    # many connections from one address
    many = []
    try:
        for _ in range(12):
            many.append(Cli(port, b'm'))
        time.sleep(0.3)
        eofs = sum(1 for m in many if (m.recv(0.1) or (None,))[0] == 'EOF')
        check(eofs >= 1, 'per-address connection limit')
    finally:
        for m in many: m.close()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--server', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'pilobby'))
    ap.add_argument('--valgrind', action='store_true')
    ap.add_argument('--port', type=int, default=27107)
    a = ap.parse_args()
    cmd = [a.server, '-p', str(a.port)]
    if a.valgrind: cmd = ['valgrind', '--error-exitcode=99', '--leak-check=full', '-q'] + cmd
    srv = subprocess.Popen(cmd, stderr=subprocess.PIPE)
    for _ in range(100):
        try: socket.create_connection(('127.0.0.1', a.port), timeout=0.2).close(); break
        except OSError: time.sleep(0.1)
    try:
        run(a.port)
    finally:
        srv.send_signal(signal.SIGTERM)
        try: rc = srv.wait(30)
        except subprocess.TimeoutExpired: srv.kill(); rc = -9
        err = srv.stderr.read().decode(errors='replace')
    check(rc == 0, 'server exits 0 on SIGTERM (rc=%s)' % rc)
    bad = [l for l in err.splitlines() if any(k in l for k in ('ERROR', 'runtime error', 'Invalid', 'definitely lost', 'AddressSanitizer'))]
    check(not bad, 'no sanitizer / valgrind report: %s' % bad[:3])
    print('%d checks, %d failed' % (checks, fails))
    sys.exit(1 if fails else 0)

if __name__ == '__main__': main()
