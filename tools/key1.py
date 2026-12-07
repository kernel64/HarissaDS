#!/usr/bin/env python3
"""Encrypts or decrypts the secure area (ROM 4000h-47FFh) of a DS ROM with KEY1 (GBATEK
"DS Encryption by Gamecode/Idcode (KEY1)"), keyed by the table of the user's own ARM7 BIOS
dump (bios7.bin + 30h, 1048h bytes). No key data is in this file.

  python tools/key1.py encrypt BIOS7 IN.nds OUT.nds   decrypted dump -> as a cartridge returns it
  python tools/key1.py decrypt BIOS7 IN.nds OUT.nds   encrypted dump -> decrypted ("encryObj" kept)
  python tools/key1.py status IN.nds                  says which of the two a ROM is

Used to make encrypted test ROMs for the built-in BIOS + bios7.bin case (hds_ds_set_key1_source).
Same algorithm as core/ds/hds_cart.cpp (key1_crypt / key1_apply / key1_init).
"""
import struct
import sys

M = 0xFFFFFFFF


def crypt(kb, p, decrypt):
    y, x = p
    for i in range(16):
        k = 0x11 - i if decrypt else i
        z = kb[k] ^ x
        x = kb[0x12 + ((z >> 24) & 0xFF)]
        x = (kb[0x112 + ((z >> 16) & 0xFF)] + x) & M
        x = kb[0x212 + ((z >> 8) & 0xFF)] ^ x
        x = (kb[0x312 + (z & 0xFF)] + x) & M
        x = y ^ x
        y = z
    return [x ^ kb[1 if decrypt else 0x10], y ^ kb[0 if decrypt else 0x11]]


def bswap(v):
    return struct.unpack('<I', struct.pack('>I', v))[0]


def apply(kb, kc, modulo):
    kc[1], kc[2] = crypt(kb, [kc[1], kc[2]], 0)
    kc[0], kc[1] = crypt(kb, [kc[0], kc[1]], 0)
    for i in range(0, 0x48, 4):
        kb[i // 4] ^= bswap(kc[(i % modulo) // 4])
    sc = [0, 0]
    for i in range(0, 0x1048, 8):
        sc = crypt(kb, sc, 0)
        kb[i // 4] = sc[1]
        kb[i // 4 + 1] = sc[0]


def init(table, idcode, level, modulo):
    kb = list(struct.unpack('<1042I', table))
    kc = [idcode, idcode >> 1, (idcode << 1) & M]
    if level >= 1:
        apply(kb, kc, modulo)
    if level >= 2:
        apply(kb, kc, modulo)
    kc[1] = (kc[1] << 1) & M
    kc[2] >>= 1
    if level >= 3:
        apply(kb, kc, modulo)
    return kb


def blocks(data, kb, decrypt, n):
    out = bytearray(data)
    for o in range(0, n, 8):
        w = list(struct.unpack_from('<2I', out, o))
        struct.pack_into('<2I', out, o, *crypt(kb, w, decrypt))
    return out


def status(rom):
    a = rom[0x4000:0x4800]
    if a[:8] == b'encryObj':
        return 'decrypted (encryObj)'
    w0, w4 = struct.unpack_from('<I', a, 0)[0], struct.unpack_from('<I', a, 0x10)[0]
    if w0 == 0xE7FFDEFF and w4 != 0xE7FFDEFF:
        return 'decrypted (E7FFDEFFh in place of encryObj)'
    if w0 == 0xE7FFDEFF:
        return 'no secure area (homebrew fill)'
    return 'encrypted'


def main():
    if len(sys.argv) == 3 and sys.argv[1] == 'status':
        print(status(open(sys.argv[2], 'rb').read(0x4800)))
        return 0
    if len(sys.argv) != 5 or sys.argv[1] not in ('encrypt', 'decrypt'):
        print(__doc__)
        return 2
    mode, b7, src, dst = sys.argv[1:]
    bios = open(b7, 'rb').read()
    if len(bios) != 0x4000:
        sys.exit('bios7.bin must be 16 KB')
    table = bios[0x30:0x30 + 0x1048]
    rom = bytearray(open(src, 'rb').read())
    idcode = struct.unpack_from('<I', rom, 0x0C)[0]
    area = rom[0x4000:0x4800]
    st = status(rom)
    if mode == 'encrypt':
        if not st.startswith('decrypted'):
            sys.exit('not a decrypted secure area: ' + st)
        area[:8] = b'encryObj'
        area = blocks(area, init(table, idcode, 3, 8), 0, 0x800)
        area = blocks(area, init(table, idcode, 2, 8), 0, 8)
    else:
        if st != 'encrypted':
            sys.exit('not an encrypted secure area: ' + st)
        area = blocks(area, init(table, idcode, 2, 8), 1, 8)
        area = blocks(area, init(table, idcode, 3, 8), 1, 0x800)
        if area[:8] != b'encryObj':
            sys.exit('decryption failed (not this game, or not a DS ARM7 BIOS)')
    rom[0x4000:0x4800] = area
    open(dst, 'wb').write(rom)
    print('%s: %s -> %s' % (dst, st, status(rom)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
