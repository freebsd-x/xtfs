#!/usr/bin/env python3
"""A model of XTFS's commits (xtfs.md, "Commits"): does a power cut at any point leave the
old state or the new one? Blocks are Python values; one that was being written when the power
went is garbage (its checksum fails). Written blocks reach the disk in any order until a flush.
  model.py [seconds]      the rules as written, then each left out in turn (which has to fail)"""
import random, sys, time

PER, MAPS = 32, 4                       # blocks a bitmap block covers, bitmap blocks
N = PER * MAPS
SB, MAP = (0, 1), lambda i, s: 2 + s * MAPS + i
FIRST = 2 + 2 * MAPS

class Disk:
    def __init__(s): s.safe, s.wet = {}, []
    def write(s, b, v): s.wet.append((b, v))
    def read(s, b):
        for w, v in reversed(s.wet):
            if w == b: return v
        return s.safe.get(b)
    def flush(s):
        s.safe.update(s.wet); s.wet = []
    def cut(s, r):
        """The power goes: some of what wasn't flushed is there, some torn, in any order."""
        w = s.wet; s.wet = []; how = r.random()
        r.shuffle(w)
        for b, v in w:
            x = r.random()
            if x < how: s.safe[b] = v
            elif x < how + 0.1: s.safe[b] = None

class Broken(Exception): pass

class Fs:
    def __init__(s, d, r, off=()):
        s.d, s.r, s.off = d, r, off
        sbs = [v for v in (d.read(b) for b in SB) if v]
        if not sbs: raise Broken("no superblock")
        s.gen, s.root = max(sbs)
        s.tree = s.load(s.root)
        s.maps, s.held, s.slot = [], set(), []
        fix = []
        for i in range(MAPS):
            got = [d.read(MAP(i, k)) for k in (0, 1)]
            ok = [k for k in (0, 1) if got[k] and got[k][0] <= s.gen]
            if not ok: raise Broken("no bitmap")
            cur = max(ok, key=lambda k: got[k][0])
            s.maps.append(set(got[cur][1])); s.slot.append(cur)
            if 1 - cur in ok:
                if got[cur][0] == s.gen: s.held |= got[1 - cur][1] - got[cur][1]
            else: fix.append((MAP(i, 1 - cur), got[cur]))
        if "repair" not in off:
            for b, v in fix: d.write(b, v)
            d.flush()
        s.changed, s.freed = set(), set()
    def load(s, b):
        v = s.d.read(b)
        if not isinstance(v, tuple) or v[0] != "dir": raise Broken("directory %d" % b)
        out = {}
        for name, (kind, what) in v[1].items():
            if kind == "dir": out[name] = ("dir", what, s.load(what))
            else:
                for q, token in what:
                    if s.d.read(q) != token: raise Broken("file %s" % name)
                out[name] = ("file", what)
        return out
    def used(s, b): return b in s.maps[b // PER]
    def alloc(s):
        free = [b for b in range(FIRST, N) if not s.used(b) and b not in s.held and b not in s.freed]
        if not free: return None
        b = s.r.choice(free); s.maps[b // PER].add(b); s.changed.add(b // PER)
        return b
    def free(s, b):
        s.maps[b // PER].discard(b); s.changed.add(b // PER)
        if "wait" not in s.off: s.freed.add(b)
    def room(s): return sum(not s.used(b) and b not in s.held and b not in s.freed for b in range(FIRST, N))
    # What people do.
    def step(s):
        r = s.r; at = s.tree; name = r.choice("abc")
        if r.random() < 0.6:
            if name not in s.tree and s.room() > 25: s.tree[name] = ("dir", None, {})
            if name in s.tree and s.tree[name][0] == "dir": at = s.tree[name][2]
        name = r.choice("wxyz"); old = at.get(name)
        if r.random() < 0.3:
            if old: del at[name]; [s.free(q) for q, _ in old[1]]
            return
        n = r.randint(1, 4)
        if s.room() < n + 20: return
        new = []
        for _ in range(n):
            q, token = s.alloc(), r.getrandbits(60)
            s.d.write(q, token); new.append((q, token))
        at[name] = ("file", tuple(new))
        if old: [s.free(q) for q, _ in old[1]]
    def store(s, tree, old):
        out = {}
        for name, e in tree.items():
            if e[0] == "dir":
                b = s.store(e[2], e[1]); tree[name] = ("dir", b, e[2]); out[name] = ("dir", b)
            else: out[name] = e
        b = s.alloc(); s.d.write(b, ("dir", out))
        if old is not None: s.free(old)
        return b
    def commit(s):
        s.root = s.store(s.tree, s.root); g = s.gen + 1
        for i in s.changed:
            k = 1 - s.slot[i]; s.d.write(MAP(i, k), (g, frozenset(s.maps[i]))); s.slot[i] = k
        if "order" not in s.off: s.d.flush()
        s.d.write(SB[g & 1], (g, s.root)); s.promised = plain(s.tree)
        s.d.flush()
        s.gen, s.held, s.freed, s.changed = g, s.freed, set(), set()

def plain(t): return {n: plain(e[2]) if e[0] == "dir" else tuple(k for _, k in e[1]) for n, e in t.items()}
def walk(fs, t, b, out):
    out.append(b)
    for e in t.values():
        if e[0] == "dir": walk(fs, e[2], e[1], out)
        else: out.extend(q for q, _ in e[1])
    return out

def fresh():
    d = Disk(); d.write(FIRST, ("dir", {}))
    for i in range(MAPS):
        for k in (0, 1): d.write(MAP(i, k), (1, frozenset(b for b in range(i * PER, (i + 1) * PER) if b <= FIRST)))
    d.write(SB[1], (1, FIRST)); d.flush()
    return d

class Cut(Exception): pass

def life(seed, off):
    """One stick, cut again and again. How many cuts, and how many left the old state."""
    r = random.Random(seed); d = fresh(); was = {}; cuts = older = 0
    for _ in range(12):
        fs = Fs(d, r, off)
        if plain(fs.tree) != was: raise Broken("not the state it had")
        now = walk(fs, fs.tree, fs.root, [])
        if len(now) != len(set(now)): raise Broken("a block used twice")
        if set(now) != {b for m in fs.maps for b in m if b >= FIRST}: raise Broken("bitmap not what's used")
        for _ in range(r.randint(0, 4)):
            for _ in range(r.randint(1, 6)): fs.step()
            fs.commit(); was = fs.promised
        for _ in range(r.randint(1, 6)): fs.step()
        left, flush, write = r.randint(0, 40), d.flush, d.write
        def one(f):
            def g(*a):
                nonlocal left
                left -= 1
                if left < 0: raise Cut
                f(*a)
            return g
        d.write, d.flush = one(write), one(flush); done = False
        try: fs.commit(); done = True
        except Cut: pass
        del d.write, d.flush
        d.cut(r); cuts += 1
        sbs = [v for v in (d.read(b) for b in SB) if v]
        # (The new superblock is there, or it isn't: the state has to be the one that goes with it.)
        if max(sbs)[0] == fs.gen + (not done): was = fs.promised
        else: older += 1
    return cuts, older

def rot(seed):
    """No power cut, but the newest superblock goes bad later: the state before is whole."""
    r = random.Random(seed); d = fresh(); fs = Fs(d, r); states = [{}]
    for _ in range(r.randint(2, 8)):
        for _ in range(r.randint(1, 6)): fs.step()
        fs.commit(); states.append(fs.promised)
    for _ in range(r.randint(0, 8)): fs.step()      # (written over what's free by now)
    d.flush(); d.safe[SB[fs.gen & 1]] = None
    if plain(Fs(d, r).tree) != states[-2]: raise Broken("not the state before")

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 20
t = time.time(); lives = cuts = older = 0
while time.time() - t < secs * 0.6:
    c, o = life(lives, ()); rot(lives); lives += 1; cuts += c; older += o
print(f"rules as written: {lives} sticks, {cuts} power cuts, none wrong ({older} left the old state, {cuts - older} the new one); {lives} spoiled superblocks, none wrong")
ok = True
for off, what in (("order", "no flush before the superblock"), ("wait", "freed blocks used again at once"), ("repair", "bitmap blocks of a cut commit left")):
    t = time.time(); n = 0; why = None
    while time.time() - t < secs * 0.13 and not why:
        try: life(n, (off,))
        except Broken as e: why = str(e)
        n += 1
    ok = ok and bool(why)
    print(f"without: {what}: " + (f"goes wrong on stick {n} ({why})" if why else f"NOT FOUND WRONG in {n}"))
sys.exit(not ok)
