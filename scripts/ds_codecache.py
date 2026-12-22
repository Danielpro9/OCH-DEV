#!/usr/bin/env python3
"""Plain DS code cache: most game code lives in the ROM, not in RAM.

The DS has 4 MB of RAM and the game's code alone is ~1.6 MB. This tool splits
the linked ARM9 program in two:

  resident  code that is always in RAM: the libraries, the hand-written
            assembler, interrupt handlers and everything they call, functions
            too small to be worth a stub, whatever ds_codecache_resident.txt
            names, and what a profiling run saw running while the game is
            played (ds_codecache_profile.txt).
  cold      every other function. Its bytes go to a blob appended to the .nds;
            at run time DsiCodeCache.cpp copies the module that holds a function
            into a RAM arena the first time it is called and drops modules that
            have not been used lately when the arena is full.

Every reference to a cold function from outside its module goes through an
8-byte ARM stub in RAM (g_ccStubs): "mov ip, pc; b miss" while the function is
not loaded, "ldr pc, [pc, #-4]; .word <copy>" while it is. Calls, vtables and
function pointers all hold the stub's address, which never changes.

The link is done twice (see Makefile.game):

  plan   reads the first link (normal layout, --emit-relocs) and writes the
         linker script fragment that moves the cold sections into .cold, an
         output section linked at an address no resident code uses.
  build  reads the second link: points every reference to a cold function at
         its stub, cuts .cold into modules, writes the blob (code, the
         relocations each module needs when it is loaded somewhere else, its
         exception index entries) and an ELF for ndstool without .cold.
  append puts the blob after the ROM and records its offset in the ARM9
         binary (g_ccRomOffset).

The profile comes from a build with DSI_CC_PROFILE (and CC_PROFILE=1
CC_MODULE_BYTES=0: every function its own module) played by the emulator
autopilot (DSI_EMU_TEST): the debugger dumps which modules ran in which phase,
and `profile` merges that into ds_codecache_profile.txt.

    ds_codecache.py plan    A.elf A.map resident.txt out_cold.ld
    ds_codecache.py build   B.elf B.map out.elf out.bin [report.txt]
    ds_codecache.py append  rom.nds blob.bin B.elf
    ds_codecache.py profile report.txt use.bin profile.txt [intervals.bin min_share]
"""
import bisect
import collections
import fnmatch
import os
import re
import struct
import sys
import zlib

# ---------------------------------------------------------------- ELF reading

class Section:
    __slots__ = ('idx', 'name', 'type', 'flags', 'addr', 'off', 'size', 'link', 'info', 'align', 'entsize')


class Elf:
    def __init__(self, path):
        self.path = path
        self.data = d = bytearray(open(path, 'rb').read())
        if d[:4] != b'\x7fELF' or d[4] != 1 or d[5] != 1:
            raise SystemExit('%s: not a little-endian ELF32 file' % path)
        (self.e_type, self.e_machine, _, self.e_entry, self.e_phoff, self.e_shoff, self.e_flags,
         _, _, self.e_phnum, _, self.e_shnum, self.e_shstrndx) = struct.unpack_from('<HHIIIIIHHHHHH', d, 16)
        self.sections = []
        for i in range(self.e_shnum):
            s = Section()
            (s.name, s.type, s.flags, s.addr, s.off, s.size, s.link, s.info, s.align, s.entsize) = \
                struct.unpack_from('<IIIIIIIIII', d, self.e_shoff + i * 40)
            s.idx = i
            self.sections.append(s)
        shstr = self.sections[self.e_shstrndx]
        for s in self.sections:
            s.name = self.cstr(shstr.off + s.name)
        self.by_name = {s.name: s for s in self.sections}
        self.alloc = sorted((s for s in self.sections if s.flags & 2 and s.type != 8 and s.size),
                            key=lambda s: s.addr)

    def cstr(self, off):
        return bytes(self.data[off:self.data.index(0, off)]).decode('latin1')

    def symbols(self):
        st = self.by_name['.symtab']
        so = self.sections[st.link].off
        out = []
        for i in range(st.size // 16):
            nm, val, size, info, other, shndx = struct.unpack_from('<IIIBBH', self.data, st.off + i * 16)
            out.append((self.cstr(so + nm), val, size, info & 15, info >> 4, shndx))
        return out

    def rels(self, sec):
        return [struct.unpack_from('<II', self.data, sec.off + i * 8) for i in range(sec.size // 8)]

    def file_off(self, addr):
        for s in self.alloc:
            if s.addr <= addr < s.addr + s.size:
                return s.off + addr - s.addr
        raise KeyError('no file bytes at %08x' % addr)

    def u16(self, a):
        return struct.unpack_from('<H', self.data, self.file_off(a))[0]

    def u32(self, a):
        return struct.unpack_from('<I', self.data, self.file_off(a))[0]

    def w16(self, a, v):
        struct.pack_into('<H', self.data, self.file_off(a), v & 0xffff)

    def w32(self, a, v):
        struct.pack_into('<I', self.data, self.file_off(a), v & 0xffffffff)


def sx(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v

# ------------------------------------------------------------- instructions

R_ARM_ABS32, R_ARM_THM_CALL, R_ARM_CALL, R_ARM_JUMP24 = 2, 10, 28, 29
R_ARM_TARGET1, R_ARM_TARGET2, R_ARM_PREL31 = 38, 41, 42


def thumb_bl_decode(hi, lo, pc):
    """Target of a Thumb BL/BLX pair at pc, and whether it is BLX."""
    assert (hi & 0xf800) == 0xf000 and (lo & 0xe800) == 0xe800, 'not a BL/BLX pair at %08x' % pc
    off = sx(((hi & 0x7ff) << 12) | ((lo & 0x7ff) << 1), 23)
    blx = (lo & 0xf800) == 0xe800
    t = pc + 4 + off
    return (t & ~3 if blx else t), blx


def thumb_bl_encode(pc, target, blx):
    base = (pc + 4) & ~3 if blx else pc + 4
    off = target - base
    if blx:
        assert off % 4 == 0
    assert -(1 << 22) <= off < (1 << 22), 'Thumb BL out of range at %08x -> %08x' % (pc, target)
    hi = 0xf000 | ((off >> 12) & 0x7ff)
    lo = (0xe800 if blx else 0xf800) | ((off >> 1) & 0x7ff)
    return hi, lo


def arm_branch_decode(ins, pc):
    if (ins >> 25) == 0x7d:                       # BLX imm: always to Thumb
        return pc + 8 + (sx(ins & 0xffffff, 24) << 2) + (((ins >> 24) & 1) << 1), 'blx'
    assert ((ins >> 25) & 7) == 5, 'not a branch at %08x: %08x' % (pc, ins)
    return pc + 8 + (sx(ins & 0xffffff, 24) << 2), ('bl' if ins & (1 << 24) else 'b')


def arm_branch_encode(pc, target, ins):
    """B/BL with the condition and link bit of ins (BLX imm becomes BL)."""
    if (ins >> 25) == 0x7d:
        ins = 0xeb000000
    off = target - (pc + 8)
    assert off % 4 == 0 and -(1 << 25) <= off < (1 << 25)
    return (ins & 0xff000000) | ((off >> 2) & 0xffffff)

# ------------------------------------------------------------------ map file

def map_input_sections(path, outputs):
    """Input sections of the named output sections: (output, name, addr, size, file)."""
    res = []
    cur = None
    lines = open(path, encoding='latin1').read().split('\n')
    i, n = 0, len(lines)
    while i < n:
        line = lines[i]
        if line and not line[0].isspace():
            parts = line.split()
            cur = parts[0] if parts and parts[0] in outputs else None
            i += 1
            continue
        if cur and line.startswith(' ') and len(line) > 1 and line[1] != ' ' and line[1] != '*':
            parts = line.split()
            if len(parts) == 1 and i + 1 < n:
                nxt = lines[i + 1].split()
                if len(nxt) >= 3 and nxt[0].startswith('0x') and nxt[1].startswith('0x'):
                    res.append((cur, parts[0], int(nxt[0], 16), int(nxt[1], 16), ' '.join(nxt[2:])))
                    i += 2
                    continue
            elif len(parts) >= 4 and parts[1].startswith('0x') and parts[2].startswith('0x'):
                res.append((cur, parts[0], int(parts[1], 16), int(parts[2], 16), ' '.join(parts[3:])))
        i += 1
    return res

# -------------------------------------------------------------------- program

VENEER_SUFFIXES = ('_from_arm', '_from_thumb', '_veneer')


class Program:
    """The linked image as input sections ("units") and the references between them."""

    def __init__(self, elf_path, map_path):
        self.e = e = Elf(elf_path)
        units = [u for u in map_input_sections(map_path, ('.text', '.cold')) if u[3] > 0]
        units.sort(key=lambda u: u[2])
        self.units = units
        self.ustart = [u[2] for u in units]
        self.funcs = collections.defaultdict(list)    # unit -> [(addr|thumb, name)]
        self.fn_at = {}                               # address (no thumb bit) -> (value, name)
        self.veneers = {}                             # veneer address -> target (with thumb bit)
        for name, val, size, typ, bind, shndx in e.symbols():
            if typ == 2:
                u = self.unit_at(val & ~1)
                if u is None:
                    continue
                if name.endswith(VENEER_SUFFIXES) and e.u32(val & ~1) == 0xe51ff004:
                    self.veneers[val & ~1] = e.u32((val & ~1) + 4)
                    continue
                self.funcs[u].append((val, name))
                self.fn_at.setdefault(val & ~1, (val, name))
        # Every reference from allocated sections into .text/.cold.
        self.refs = []      # (site, rtype, target address without thumb bit, value as linked)
        self.odd = []
        for rs in e.sections:
            if rs.type != 9 or not (e.sections[rs.info].flags & 2):
                continue
            into = e.sections[rs.info].name
            for off, info in e.rels(rs):
                t = info & 0xff
                if t == R_ARM_TARGET1:
                    t = R_ARM_ABS32              # .init_array entries: absolute on this target
                if t == R_ARM_ABS32:
                    v = e.u32(off)
                    tgt = v & ~1
                elif t == R_ARM_THM_CALL:
                    hi, lo = e.u16(off), e.u16(off + 2)
                    if (hi & 0xf800) != 0xf000 or (lo & 0xe800) != 0xe800:
                        continue                 # a call to an undefined weak symbol, made a no-op
                    tgt, _ = thumb_bl_decode(hi, lo, off)
                    v = tgt
                elif t in (R_ARM_CALL, R_ARM_JUMP24):
                    ins = e.u32(off)
                    if (ins >> 25) != 0x7d and ((ins >> 25) & 7) != 5:
                        continue
                    tgt, _ = arm_branch_decode(ins, off)
                    v = tgt
                elif t == R_ARM_PREL31 and into == 'ARM.exidx':
                    continue
                else:
                    # Anything else must not name code (a word the tool would not redirect).
                    if t not in (0, R_ARM_TARGET2) and self.unit_at(e.u32(off) & ~1) is not None \
                            and into not in ('ARM.exidx',) and not into.startswith('.ARM.extab'):
                        self.odd.append((off, t, into))
                    continue
                # Kept when it names code here, or when it is a branch out of code
                # here (to ITCM, to the boot or menu sections...): a module that
                # moves has to correct it.
                if self.unit_at(tgt) is None and tgt not in self.veneers and \
                        (t == R_ARM_ABS32 or self.unit_at(off) is None):
                    continue
                self.refs.append((off, t, tgt, v, into))

    def unit_at(self, a):
        i = bisect.bisect_right(self.ustart, a) - 1
        if i >= 0 and a < self.ustart[i] + self.units[i][3]:
            return i
        return None

    def through_veneer(self, a):
        """The final target (with thumb bit) of a branch to a, following one veneer."""
        if a in self.veneers:
            return self.veneers[a]
        v = self.fn_at.get(a)
        return v[0] if v else a

# ----------------------------------------------------------------------- plan

def load_rules(path):
    rules = {'resident': [], 'irq_roots': [], 'loader_roots': []}
    key = 'resident'
    for line in open(path, encoding='utf-8'):
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        if line.startswith('[') and line.endswith(']'):
            key = line[1:-1]
            rules.setdefault(key, [])
            continue
        rules[key].append(line)
    return rules


MIN_COLD_BYTES = 32

_LTO_SUFFIX = re.compile(r'\.(lto_priv|constprop|isra|part|cold|localalias)\.\d+')


def normalize(secname):
    """A section name without GCC's clone numbers, which move between builds."""
    return _LTO_SUFFIX.sub(r'.\1', secname)


def load_profile(rules_path):
    """The profile next to the rules (ds_codecache_profile.txt): for each section
    a profiling run saw called, the phases it ran in (bit 0 start-up and menus,
    bit 1 world creation, bit 2 play). Ignored by the profiling build itself
    (CC_PROFILE=1)."""
    if os.environ.get('CC_PROFILE') == '1':
        return {}
    path = os.path.join(os.path.dirname(rules_path), 'ds_codecache_profile.txt')
    if not os.path.exists(path):
        return {}
    prof = {}
    for line in open(path, encoding='utf-8'):
        line = line.split('#', 1)[0].strip()
        if line:
            bits, name = line.split(None, 1)
            prof[name] = int(bits, 0)
    return prof


def plan(elf_path, map_path, rules_path, out_path):
    p = Program(elf_path, map_path)
    rules = load_rules(rules_path)
    U = p.units
    cand = set(i for i, u in enumerate(U)
               if u[0] == '.text' and u[1].startswith('.text.') and '.ltrans' in u[4] and u[3] >= MIN_COLD_BYTES)
    # Unit graph: every reference, and the calls alone.
    out = collections.defaultdict(set)
    calls = collections.defaultdict(set)
    interior = set()
    for site, t, tgt, v, into in p.refs:
        su = p.unit_at(site)
        final = p.through_veneer(tgt) & ~1
        tu = p.unit_at(final)
        if tu is None or tu == su:
            continue
        if final not in p.fn_at:
            interior.add(tu)
        out[su].add(tu)
        if t != R_ARM_ABS32:
            calls[su].add(tu)
    names = collections.defaultdict(list)
    for u, fl in p.funcs.items():
        for v, n in fl:
            names[n].append(u)

    def units_matching(pattern):
        hit = set()
        if any(c in pattern for c in '*?['):
            for n, us in names.items():
                if fnmatch.fnmatchcase(n, pattern):
                    hit.update(us)
        else:
            hit.update(names.get(pattern, ()))
        return hit

    def closure(roots, edges=out):
        seen, stack = set(), list(roots)
        while stack:
            x = stack.pop()
            if x in seen:
                continue
            seen.add(x)
            stack.extend(edges.get(x, ()))
        return seen

    keep = {}
    for i in interior & cand:
        keep[i] = 'address inside it is taken'
    prof = load_profile(rules_path)
    for i in cand:
        if prof.get(normalize(U[i][1]), 0) & 4:
            keep.setdefault(i, 'runs during play (profile)')
    for pat in rules['resident']:
        for i in units_matching(pat) & cand:
            keep.setdefault(i, 'listed resident')
    for key, why in (('irq_roots', 'runs in an interrupt'), ('loader_roots', 'loads the cold code')):
        roots = set()
        for pat in rules.get(key, ()):
            hit = units_matching(pat)
            if not hit:
                print('ds_codecache: warning: %s root %s not found' % (key, pat), file=sys.stderr)
            roots |= hit
        for i in closure(roots) & cand:
            keep.setdefault(i, why)
    # The global constructors run before main(), before the card can be read.
    ctors = set(p.unit_at(tgt) for site, t, tgt, v, into in p.refs if into in ('.init_array', '.preinit_array'))
    ctors.discard(None)
    for i in closure(ctors, calls) & cand:
        keep.setdefault(i, 'runs before main()')
    # What the libraries call (the C library functions LTO compiled with the game:
    # libnds may call them from an interrupt or while a module is being read).
    # main() is where the program starts (libnds's threads.c calls it), not a
    # library service: the walk stops there.
    libs = set(i for i, u in enumerate(U) if u[0] == '.text' and '.ltrans' not in u[4])
    stops = units_matching('main')
    lib_calls = {k: set(v) - stops for k, v in calls.items()}
    for i in closure(libs, lib_calls) & cand:
        keep.setdefault(i, 'called by the libraries')
    # A name the linker script cannot tell apart from a resident one stays resident.
    by_secname = collections.defaultdict(list)
    for i, u in enumerate(U):
        by_secname[u[1]].append(i)
    # Functions that run together sit together, so a module read for one brings
    # its companions and not code that never runs: what play needs now and then,
    # start-up and menus, world creation, then the rest (each in link order).
    def group(i):
        bits = prof.get(normalize(U[i][1]), 0)
        return 0 if bits & 8 else 1 if bits & 1 else 2 if bits & 2 else 3

    cold = []
    for i in sorted(cand, key=lambda i: (group(i), U[i][2])):
        if i in keep:
            continue
        if any(j not in cand or j in keep for j in by_secname[U[i][1]]):
            continue
        cold.append(i)
    seen = set()
    with open(out_path, 'w') as f:
        f.write('/* Generated by scripts/ds_codecache.py plan: the cold sections, in link order. */\n')
        for i in cold:
            nm = U[i][1]
            if nm in seen:
                continue
            seen.add(nm)
            f.write('        *.ltrans*.o(%s)\n' % nm)
    cold_bytes = sum(U[i][3] for i in cold)
    text_bytes = sum(u[3] for u in U)
    why = collections.Counter()
    for i, w in keep.items():
        why[w] += U[i][3]
    print('ds_codecache plan: %d of %d KB of code cold (%d sections); kept resident: %s' % (
        cold_bytes // 1024, text_bytes // 1024, len(cold),
        ', '.join('%s %d KB' % (w, b // 1024) for w, b in why.most_common())))

# ---------------------------------------------------------------------- build

MODULE_TARGET = int(os.environ.get('CC_MODULE_BYTES', '4096'))
MODULE_RECORD = 20
VERSION = 1
KIND_THUMB_BL, KIND_ARM_BRANCH, KIND_ABS_IN = 0, 1, 2
STUB_RESIDENT = 0x80000000
MAGIC = 0x3143434f   # 'OCC1'


def build(elf_path, map_path, out_elf, out_bin, report_path=None):
    p = Program(elf_path, map_path)
    e = p.e
    cold = e.by_name.get('.cold')
    if cold is None or cold.size == 0:
        raise SystemExit('ds_codecache: no .cold section in %s' % elf_path)
    C0, C1 = cold.addr, cold.addr + cold.size
    symtab = e.symbols()
    syms = {n: v for n, v, sz, typ, bind, shn in symtab}
    stubs_base = syms['g_ccStubs']
    max_stubs = [sz for n, v, sz, typ, bind, shn in symtab if n == 'g_ccStubs'][0] // 8
    U = p.units

    # Modules: runs of consecutive cold units from the same LTO partition, up to
    # MODULE_TARGET bytes (a bigger function is a module of its own).
    modules = []
    for i, u in enumerate(U):
        if u[0] != '.cold':
            continue
        if modules:
            m = modules[-1]
            last = U[m[1]]
            if u[2] + u[3] - U[m[0]][2] <= MODULE_TARGET:
                m[1] = i
                continue
        modules.append([i, i])
    # They cover .cold with no gaps: alignment padding belongs to the module before it.
    mod_lo = [U[a][2] for a, b in modules]
    mod_lo[0] = C0
    mod_hi = mod_lo[1:] + [C1]
    nmod = len(modules)

    def module_of(a):
        if not (C0 <= a < C1):
            return None
        return bisect.bisect_right(mod_lo, a) - 1

    # Each module's image is word-aligned in link space (it may repeat up to two
    # bytes of its neighbours): the runtime loads it at a word-aligned address,
    # so it moves by a multiple of 4 and Thumb literal loads and BLX still line up.
    img_lo = [a & ~3 for a in mod_lo]
    img_hi = [(a + 3) & ~3 for a in mod_hi]

    def fn_value(fa, site):
        if fa not in p.fn_at:
            raise SystemExit('ds_codecache: %08x refers inside the cold function at %08x' % (site, fa))
        return p.fn_at[fa][0]

    # Pass 1: what each reference becomes.
    #   ('abs', site, key)        ABS32 -> stub address
    #   ('call', site, rtype, key) branch -> stub
    # and the relocations each module needs when it is loaded somewhere else.
    edits = []
    fixups = collections.defaultdict(set)
    keys = set()
    for site, rtype, tgt, v, into in p.refs:
        if into == 'ARM.exidx' or into.startswith('.ARM.extab'):
            continue
        sm = module_of(site)
        via_veneer = tgt in p.veneers
        final = p.through_veneer(tgt)
        fa = final & ~1
        tm = module_of(fa)
        if rtype == R_ARM_ABS32:
            if tm is None:
                continue
            if sm == tm and fa not in p.fn_at:
                fixups[sm].add((site - img_lo[sm], KIND_ABS_IN))     # e.g. a switch table
                continue
            key = ('m', fn_value(fa, site))
            keys.add(key)
            edits.append(('abs', site, rtype, key))
            continue
        kind = KIND_THUMB_BL if rtype == R_ARM_THM_CALL else KIND_ARM_BRANCH
        if tm is not None and tm == sm and not via_veneer:
            continue                         # inside one module: it moves with it
        if tm is None and not via_veneer:
            if sm is not None:
                fixups[sm].add((site - img_lo[sm], kind))           # out to resident code
            continue
        if tm is not None:
            key = ('m', fn_value(fa, site))
        elif sm is None:
            continue                         # resident code through a resident veneer
        else:
            key = ('r', final)               # cold code through a veneer to resident code
        keys.add(key)
        edits.append(('call', site, rtype, key))
        if sm is not None:
            fixups[sm].add((site - img_lo[sm], kind))
    veneer_edits = []
    for va, tv in p.veneers.items():
        if module_of(va) is None and module_of(tv & ~1) is not None:
            key = ('m', fn_value(tv & ~1, va))
            keys.add(key)
            veneer_edits.append((va, key))

    # Stub numbers: each module's stubs together (the runtime unhooks a module's
    # stubs when it drops it), then the resident-target ones.
    def order(key):
        kind, value = key
        if kind == 'm':
            return (0, module_of(value & ~1), value)
        return (1, 0, value)
    stub_list = sorted(keys, key=order)
    if len(stub_list) > max_stubs:
        raise SystemExit('ds_codecache: %d stubs needed, g_ccStubs holds %d (raise DSI_CC_MAX_STUBS)' % (
            len(stub_list), max_stubs))
    index = {k: n for n, k in enumerate(stub_list)}
    stub_first = [0] * nmod
    stub_count = [0] * nmod
    for n, (kind, value) in enumerate(stub_list):
        if kind == 'm':
            m = module_of(value & ~1)
            if stub_count[m] == 0:
                stub_first[m] = n
            stub_count[m] += 1

    # Pass 2: patch.
    for what, site, rtype, key in edits:
        dest = stubs_base + 8 * index[key]
        if what == 'abs':
            e.w32(site, dest)
        elif rtype == R_ARM_THM_CALL:
            hi, lo = thumb_bl_encode(site, dest, True)
            e.w16(site, hi)
            e.w16(site + 2, lo)
        else:
            e.w32(site, arm_branch_encode(site, dest, e.u32(site)))
    for va, key in veneer_edits:
        e.w32(va + 4, stubs_base + 8 * index[key])

    # Exception index entries of each module (the linker's cantunwind ones too).
    ex = e.by_name['ARM.exidx']
    eh = collections.defaultdict(list)
    for k in range(ex.size // 8):
        a = ex.addr + k * 8
        w0, w1 = struct.unpack_from('<II', e.data, ex.off + k * 8)
        fa = (a + sx(w0 & 0x7fffffff, 31)) & 0xffffffff
        m = module_of(fa)
        if m is None:
            continue
        if w1 == 1 or w1 & 0x80000000:
            word = w1                                               # cantunwind / inline
        else:
            word = (a + 4 + sx(w1 & 0x7fffffff, 31)) & 0xffffffff    # the extab entry
            assert word & 0x80000000 == 0 and word != 1
        eh[m].append((fa - img_lo[m], word))
    for m in eh:
        eh[m].sort()
        if eh[m][0][0] != 0:
            eh[m].insert(0, (0, 1))

    # The blob.
    header_size = 64
    mod_table = header_size
    stub_table = mod_table + nmod * MODULE_RECORD
    data_off = (stub_table + len(stub_list) * 4 + 511) & ~511
    blob = bytearray(data_off)
    biggest = 0
    for m in range(nmod):
        lo, hi = img_lo[m], img_hi[m]
        code = bytes(e.data[e.file_off(lo):e.file_off(lo) + (hi - lo)])
        fx = sorted(fixups.get(m, ()))
        ehm = eh.get(m, [])
        start = len(blob)
        blob += code
        for off, kind in fx:
            blob += struct.pack('<I', (off << 2) | kind)
        for off, word in ehm:
            blob += struct.pack('<II', off, word)
        struct.pack_into('<IIIHHHH', blob, mod_table + m * MODULE_RECORD,
                         lo - C0, start, hi - lo, len(fx), len(ehm), stub_first[m], stub_count[m])
        biggest = max(biggest, (hi - lo) + 4 * len(fx) + 8 * len(ehm))
    # A stub map word is module << offset_bits | offset | thumb.
    offset_bits = max(12, max(img_hi[m] - img_lo[m] for m in range(nmod)).bit_length())
    if nmod >= 1 << (31 - offset_bits):
        raise SystemExit('ds_codecache: %d modules of up to %d bytes do not fit the stub map' % (
            nmod, 1 << offset_bits))
    for n, (kind, value) in enumerate(stub_list):
        if kind == 'r':
            word = STUB_RESIDENT | (value & 0x7fffffff)
        else:
            m = module_of(value & ~1)
            off = (value & ~1) - img_lo[m]
            assert off < (1 << offset_bits)
            word = (m << offset_bits) | off | (value & 1)
        struct.pack_into('<I', blob, stub_table + n * 4, word)
    build_id = zlib.crc32(bytes(blob[header_size:])) or 1
    struct.pack_into('<IIIIIIIIIIII', blob, 0, MAGIC, VERSION, build_id, nmod, len(stub_list), C0,
                     mod_table, stub_table, data_off, len(blob), biggest, offset_bits)
    open(out_bin, 'wb').write(blob)

    # The stubs as the program starts: a dynamic one goes to the miss handler,
    # one for resident code jumps there (g_ccStubs is initialised data).
    miss = syms['__cc_miss']
    for n, (kind, value) in enumerate(stub_list):
        at = stubs_base + 8 * n
        if kind == 'r':
            e.w32(at, 0xe51ff004)                    # ldr pc, [pc, #-4]
            e.w32(at + 4, value)
        else:
            e.w32(at, 0xe1a0c00f)                    # mov ip, pc
            e.w32(at + 4, 0xea000000 | (((miss - (at + 12)) >> 2) & 0xffffff))   # b __cc_miss
    # The runtime's view of it.
    e.w32(syms['g_ccBuildId'], build_id)
    e.w32(syms['g_ccStubCount'], len(stub_list))
    # .cold leaves the loadable image: its segment becomes PT_NULL and the
    # section loses SHF_ALLOC, so ndstool never sees it.
    for k in range(e.e_phnum):
        o = e.e_phoff + k * 32
        p_type, p_off, p_vaddr = struct.unpack_from('<III', e.data, o)
        if p_type == 1 and p_vaddr == C0:
            struct.pack_into('<I', e.data, o, 0)
    struct.pack_into('<I', e.data, e.e_shoff + cold.idx * 40 + 8, cold.flags & ~2)
    open(out_elf, 'wb').write(e.data)

    msg = ('ds_codecache build: %d KB of cold code in %d modules (largest %d B), %d stubs (%d KB, room for %d), '
           '%d references to stubs' % ((C1 - C0) // 1024, nmod, biggest, len(stub_list),
                                       len(stub_list) * 8 // 1024, max_stubs, len(edits) + len(veneer_edits)))
    print(msg)
    if report_path:
        with open(report_path, 'w') as f:
            f.write(msg + '\n')
            for m in range(nmod):
                a, b = modules[m]
                f.write('module %d %08x %d: %s\n' % (m, mod_lo[m], mod_hi[m] - mod_lo[m],
                        ' '.join(U[i][1] for i in range(a, b + 1))))
            for n, (kind, value) in enumerate(stub_list):
                f.write('stub %d %08x %s\n' % (n, stubs_base + 8 * n, p.fn_at.get(value & ~1, (0, '?'))[1]))

# --------------------------------------------------------------------- append

def append(rom_path, blob_path, elf_path):
    rom = bytearray(open(rom_path, 'rb').read())
    blob = open(blob_path, 'rb').read()
    e = Elf(elf_path)
    syms = {n: v for n, v, sz, typ, bind, shn in e.symbols()}
    arm9_off, arm9_entry, arm9_ram, arm9_size = struct.unpack_from('<IIII', rom, 0x20)
    a = syms['g_ccRomOffset']
    if not (arm9_ram <= a < arm9_ram + arm9_size):
        raise SystemExit('ds_codecache: g_ccRomOffset is not in the ARM9 binary')
    start = (len(rom) + 511) & ~511
    rom += b'\0' * (start - len(rom))
    rom += blob
    struct.pack_into('<I', rom, arm9_off + a - arm9_ram, start)
    used = len(rom)
    struct.pack_into('<I', rom, 0x80, used)
    cap = 0
    while (128 * 1024) << cap < used:
        cap += 1
    rom[0x14] = cap
    crc = 0xffff
    for b in rom[:0x15e]:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xa001 if crc & 1 else crc >> 1
    struct.pack_into('<H', rom, 0x15e, crc)
    open(rom_path, 'wb').write(rom)
    print('ds_codecache append: %d KB blob at 0x%x of %s' % (len(blob) // 1024, start, os.path.basename(rom_path)))


def profile(report_path, use_path, out_path, iv_path=None, min_share='0'):
    """Merges a profiling run (the debugger's dump of g_ccUse, one byte of phase
    bits per module, and of g_ccIntervals) into out_path: phase bits per section.
    With iv_path, play (bit 2) counts only for modules that ran in at least
    min_share of the play intervals (and two of them); the others are marked
    bit 3 (now and then). iv_path '-' marks all of a run's play as now and then."""
    use = open(use_path, 'rb').read()
    iv = None
    if iv_path == '-':
        iv = ()                        # no intervals: play counts as now and then
    elif iv_path:
        raw = open(iv_path, 'rb').read()
        iv = struct.unpack('<%dH' % (len(raw) // 2), raw)
    share = float(min_share)
    total = max(iv) if iv else 0
    prof = {}
    if os.path.exists(out_path):
        for l in open(out_path):
            l = l.split('#', 1)[0].strip()
            if l:
                b, n = l.split(None, 1)
                prof[n] = int(b, 0)
    added = 0
    for line in open(report_path):
        if not line.startswith('module '):
            continue
        parts = line.split()
        m = int(parts[1])
        if m >= len(use) or not use[m]:
            continue
        bits = use[m] & 7
        if bits & 4 and iv is not None and (not iv or iv[m] < max(2, share * total)):
            bits = (bits & ~4) | 8
        for x in parts[4:]:
            x = normalize(x)
            if x not in prof:
                added += 1
            prof[x] = prof.get(x, 0) | bits
    # Play beats "now and then" from another run.
    for x in prof:
        if prof[x] & 4:
            prof[x] &= ~8
    with open(out_path, 'w') as f:
        f.write('# Plain DS code cache profile (scripts/ds_codecache.py profile): the phases\n')
        f.write('# each section ran in: 1 start-up and menus, 2 world creation, 4 play (stays\n')
        f.write('# in RAM), 8 play now and then. Clone numbers are dropped from the names.\n')
        for x in sorted(prof):
            f.write('%d %s\n' % (prof[x], x))
    print('ds_codecache profile: %d sections (%d new); play %d, now and then %d' % (
        len(prof), added, sum(1 for b in prof.values() if b & 4), sum(1 for b in prof.values() if b & 8)))


if __name__ == '__main__':
    a = sys.argv[1:]
    if a and a[0] == 'plan' and len(a) == 5:
        plan(*a[1:])
    elif a and a[0] == 'build' and len(a) in (5, 6):
        build(*a[1:])
    elif a and a[0] == 'append' and len(a) == 4:
        append(*a[1:])
    elif a and a[0] == 'profile' and len(a) in (4, 5, 6):
        profile(*a[1:])
    else:
        print(__doc__)
        sys.exit(2)
