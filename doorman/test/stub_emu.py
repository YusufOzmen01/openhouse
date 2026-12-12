#!/usr/bin/env python3
"""Runs every dongle board's install image (the boot stub and its packed payload, doorman/dongle-fw/build/*.hex) in
Unicorn against a modelled flash (writes only clear bits, erase and write need NVMC's enables), as the board's
bootloader starts it, and checks the stub (src/stub.c, src/lz_unpack.h, src/inflate.h):
  - first install: bank A unpacked byte for byte, its header right, started at bank A's reset handler;
  - a newer bank B (an update): started there, bank A and the payload left alone;
  - installed again over both banks (the bootloader wrote the image again): the payload wins;
  - a damaged payload (a bit flipped, cut short): nothing unpacked is ever started, a valid bank still is;
  - nothing written outside bank A (or bank B: never), the pairing page and the bootloader untouched.
The Valve radios' layout has its own: valve_stub_emu.py. usage: python3 doorman/test/stub_emu.py [board ...]
(after make -C doorman/dongle-fw; needs pip install unicorn)"""
import pathlib
import re
import struct
import sys
import zlib

from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_WRITE, UC_HOOK_CODE, UC_HOOK_BLOCK
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_PC

D = pathlib.Path(__file__).resolve().parents[1] / 'dongle-fw'
B = D / 'build'
LAYOUTS = {   # bank A, bank B, bank size, stub base, flash size
    'std': (0x10000, 0x70000, 0x60000, 0x1000, 0x100000),
    '833_uf2': (0x10000, 0x30000, 0x20000, 0x1000, 0x80000),
    '833_sd': (0x32000, 0x48000, 0x16000, 0x27000, 0x80000),
    'sd': (0x30000, 0x8E000, 0x5E000, 0x27000, 0x100000),
}
MAGIC = 0x4B42484F
NVMC = 0x4001E000
fails = 0


def check(ok, what):
    global fails
    if not ok:
        print('  FAIL ' + what)
    fails += not ok


def hexload(path, size):
    flash = bytearray(b'\xff' * size)
    base = 0
    for line in open(path):
        n, a, t = int(line[1:3], 16), int(line[3:7], 16), int(line[7:9], 16)
        d = bytes.fromhex(line[9:9 + 2 * n])
        if t == 4: base = int.from_bytes(d, 'big') << 16
        elif t == 2: base = int.from_bytes(d, 'big') << 4
        elif t == 0:
            flash[base + a:base + a + n] = d
    return flash


class Chip:
    def __init__(self, flash, writable):
        self.flash = flash
        self.writable = writable
        self.bad = []

    def run(self, stub, banks, size, steps=400_000_000):
        uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        uc.mem_map(0, len(self.flash)); uc.mem_write(0, bytes(self.flash))
        uc.mem_map(0x20000000, 0x40000); uc.mem_map(0x40000000, 0x20000); uc.mem_map(0xE000E000, 0x1000)
        uc.mem_map(0x10000000, 0x1000)
        uc.mem_write(NVMC + 0x400, b'\1\0\0\0')
        st = {'cfg': 0, 'res': None, 'fix': []}

        def wr(u, acc, addr, size, value, _):
            if addr < len(self.flash):
                if not any(lo <= addr < hi for lo, hi in self.writable): self.bad.append(f'write at {addr:#x}')
                old = int.from_bytes(self.flash[addr:addr + size], 'little')
                if st['cfg'] != 1: self.bad.append(f'write without WEN at {addr:#x}'); new = old
                else:
                    if old & value != value: self.bad.append(f'write over unerased bits at {addr:#x}')
                    new = old & value
                self.flash[addr:addr + size] = new.to_bytes(size, 'little'); st['fix'].append((addr, size))
            elif addr == NVMC + 0x504: st['cfg'] = value
            elif addr == NVMC + 0x508:
                if st['cfg'] != 2: self.bad.append(f'erase without EEN at {value:#x}')
                elif not any(lo <= value < hi for lo, hi in self.writable): self.bad.append(f'erase at {value:#x}')
                else: self.flash[value:value + 0x1000] = b'\xff' * 0x1000; st['fix'].append((value, 0x1000))

        stub_end = min(banks)

        def code(u, addr, isize, _):
            while st['fix']:
                a, n = st['fix'].pop(); u.mem_write(a, bytes(self.flash[a:a + n]))
            for bk in banks:
                if bk + 0x1000 <= addr < bk + size:
                    st['res'] = ('jump', bk, addr); u.emu_stop(); return
            if not (stub <= addr < stub_end):
                st['res'] = ('wild', addr); u.emu_stop()
        uc.hook_add(UC_HOOK_MEM_WRITE, wr); uc.hook_add(UC_HOOK_BLOCK, code)   # per block: fast enough for every board
        sp, pc = struct.unpack_from('<II', self.flash, stub)
        uc.reg_write(UC_ARM_REG_SP, sp)
        try:
            uc.emu_start(pc | 1, 0xFFFFFFFF, count=steps)
        except UcError as e:
            pc = uc.reg_read(UC_ARM_REG_PC)
            if b'\x20\xbf' in (bytes(uc.mem_read(pc, 2)), bytes(uc.mem_read(pc - 2, 2))):   # WFE (Unicorn has none): "nothing to run"
                return ('idle', hex(pc))
            return ('error', str(e), hex(pc))
        return st['res'] or ('idle', hex(uc.reg_read(UC_ARM_REG_PC)))


def board(v, layout):
    a, b, size, stub, fsize = LAYOUTS[layout]
    hexf, abin, bbin = B / f'doorman_dongle_{v}.hex', B / f'doorman_dongle_{v}_a.bin', B / f'doorman_dongle_{v}_b.bin'
    img_a, img_b = abin.read_bytes(), bbin.read_bytes()
    install = hexload(hexf, fsize)
    reset_a = struct.unpack_from('<I', img_a, 4)[0] & ~1
    reset_b = struct.unpack_from('<I', img_b, 4)[0] & ~1
    payload_at = [m for m in range(stub, fsize, 4) if install[m:m + 4] in (b'OHLZ', b'OHDF')
                  and struct.unpack_from('<I', install, m + 4)[0] == len(img_a)]
    kind = install[payload_at[0]:payload_at[0] + 4].decode() if payload_at else '?'
    pa = payload_at[0] if payload_at else 0
    print(f'{v} ({layout}): payload {kind} at {pa:#x}', flush=True)
    writable = [(a, a + size)]

    # first install
    c = Chip(bytearray(install), writable)
    r = c.run(stub, (a, b), size)
    hdr = struct.unpack_from('<5I', c.flash, a)
    check(r[:2] == ('jump', a) and r[2] == reset_a, f'{v}: first install starts bank A ({r})')
    check(bytes(c.flash[a + 0x1000:a + 0x1000 + len(img_a)]) == img_a, f'{v}: bank A holds the image byte for byte')
    check(hdr[0] == MAGIC and hdr[2] == len(img_a) and hdr[3] == zlib.crc32(img_a), f'{v}: bank A header {[hex(x) for x in hdr]}')
    check(not c.bad, f'{v}: first install wrote only bank A {c.bad[:3]}')
    after_install = bytes(c.flash)

    # an update to bank B
    f = bytearray(after_install)
    f[b:b + size] = b'\xff' * size
    f[b + 0x1000:b + 0x1000 + len(img_b)] = img_b
    f[b:b + 20] = struct.pack('<5I', MAGIC, hdr[1] + 1, len(img_b), zlib.crc32(img_b), hdr[4])
    c = Chip(f, writable)
    before = bytes(f)
    r = c.run(stub, (a, b), size)
    check(r[:2] == ('jump', b) and r[2] == reset_b, f'{v}: a newer bank B is started ({r})')
    check(bytes(c.flash) == before and not c.bad, f'{v}: nothing written when booting an update {c.bad[:3]}')

    # installed again over both banks (an older bank A, a newer bank B from another chain)
    f = bytearray(after_install)
    f[a + 0x1000:a + 0x1000 + 64] = b'\0' * 64                  # (some other bank A content)
    f[a:a + 20] = struct.pack('<5I', MAGIC, 5, len(img_a), zlib.crc32(bytes(f[a + 0x1000:a + 0x1000 + len(img_a)])), 0x1234)
    f[b:b + size] = b'\xff' * size
    f[b + 0x1000:b + 0x1000 + len(img_b)] = img_b
    f[b:b + 20] = struct.pack('<5I', MAGIC, 9, len(img_b), zlib.crc32(img_b), 0x1234)
    if pa:   # the payload region is the install image's again
        n = struct.unpack_from('<I', install, pa + 12)[0] + 16
        f[pa:pa + n] = install[pa:pa + n]
    c = Chip(f, writable)
    r = c.run(stub, (a, b), size)
    h2 = struct.unpack_from('<5I', c.flash, a)
    in_b = b <= pa < b + size                   # (the payload in bank B's place: the reinstall wiped bank B)
    check(r[:2] == ('jump', a) and bytes(c.flash[a + 0x1000:a + 0x1000 + len(img_a)]) == img_a and h2[1] == (6 if in_b else 10),
          f'{v}: installed again over both banks: the payload wins (seq {h2[1]}, {r})')
    check(not c.bad, f'{v}: reinstall wrote only bank A {c.bad[:3]}')

    # damaged payloads: a bit flipped, cut short; with a valid bank B, and with nothing else
    if pa:
        n = struct.unpack_from('<I', install, pa + 12)[0]
        for what, mut in (('a bit flipped in its stream', lambda p: p.__setitem__(pa + 16 + n // 2, p[pa + 16 + n // 2] ^ 0x10)),
                          ('its stream cut short', lambda p: p.__setitem__(slice(pa + 16 + n - 64, pa + 16 + n), b'\xff' * 64)),
                          ('its header\'s size too big', lambda p: p.__setitem__(slice(pa + 4, pa + 8), struct.pack('<I', size + 4)))):
            f = bytearray(install); mut(f)
            c = Chip(f, writable)
            r = c.run(stub, (a, b), size)
            hb = struct.unpack_from('<I', c.flash, a)[0]
            check(r[0] in ('idle',) and hb != MAGIC and not c.bad, f'{v}: damaged payload ({what}), nothing else: nothing started, no header ({r}) {c.bad[:2]}')
            if in_b:
                continue                                # (no bank B beside a payload that sits there)
            f = bytearray(install); mut(f)
            f[b + 0x1000:b + 0x1000 + len(img_b)] = img_b
            f[b:b + 20] = struct.pack('<5I', MAGIC, 3, len(img_b), zlib.crc32(img_b), 0x1234)
            c = Chip(f, writable)
            r = c.run(stub, (a, b), size)
            check(r[:2] == ('jump', b) and not c.bad, f'{v}: damaged payload ({what}), a valid bank B: bank B started ({r})')


def main():
    mk = (B / 'boards.mk').read_text()
    stubs = dict(re.findall(r'^layout_(\S+) = (\S+)$', mk, re.M))
    want = sys.argv[1:] or sorted(k for k, l in stubs.items() if l in LAYOUTS and (B / f'doorman_dongle_{k}.hex').exists())
    import multiprocessing, os
    with multiprocessing.Pool(os.cpu_count() or 2) as pool:            # (each board on its own core)
        bad = sum(pool.starmap(one, [(v, stubs[v]) for v in want]))
    print(f'stub emu: {len(want)} boards, ' + ('all passed' if not bad else f'{bad} FAILED'))
    sys.exit(1 if bad else 0)


def one(v, layout):
    board(v, layout)
    return fails


if __name__ == '__main__':
    main()
