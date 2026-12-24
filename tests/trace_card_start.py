"""Runs ffinit.bin from modelled card images, whole and damaged. Offline.

SPDX-License-Identifier: GPL-2.0-only
trace_card_start.py CARD_DIR --include I --lib L"""
import argparse, struct, subprocess, sys, tempfile
from pathlib import Path
ap = argparse.ArgumentParser(); ap.add_argument('card', type=Path); ap.add_argument('--include', required=True); ap.add_argument('--lib', required=True)
a = ap.parse_args(); boot = (a.card/'ffboot.bin').read_bytes(); n = (len(boot)+511)//512
START = {'good', 'dead-host', 'no-high-speed', 'high-speed-fails', 'one-bit', 'error-mid-read', 'flip-on-bus', 'lost-dma-interrupt', 'skipped-block'}
STOP = {'missing', 'no-card', 'short', 'long', 'flip-everywhere', 'flip-on-card', 'rom-read-short'}
def image(kind, spread):
    """MBR, then FAT32 or exFAT with 32 KiB clusters. spread: the file's clusters lie apart."""
    spc, part, fat, heap = 64, 2048, 32, 1024; clusters = 200; per = -(-n//spc)
    chain = [5+i*(2 if spread else 1) for i in range(per)]; assert chain[-1] < clusters+2
    size = part+heap+clusters*spc; im = bytearray(size*512)
    im[446+4] = 0x07 if kind == 'exfat' else 0x0c; struct.pack_into('<II', im, 446+8, part, size-part); im[510:512] = b'\x55\xaa'
    b = part*512
    if kind == 'exfat':
        im[b+3:b+11] = b'EXFAT   '; struct.pack_into('<QQIIIII', im, b+64, part, size-part, fat, 64, heap, clusters, 4); im[b+108:b+111] = bytes([9, 6, 1])
        table = {c: 0 for c in chain} if not spread else None
    else:
        im[b+11:b+13] = struct.pack('<H', 512); im[b+13] = spc; struct.pack_into('<H', im, b+14, fat); im[b+16] = 2
        fatsz = (heap-fat)//2; struct.pack_into('<II', im, b+32, size-part, fatsz); im[b+82:b+90] = b'FAT32   '; table = None
    im[b+510:b+512] = b'\x55\xaa'
    end = 0xffffffff if kind == 'exfat' else 0x0fffffff
    if table is None: table = dict(zip(chain, chain[1:]+[end]))
    for c, x in table.items(): struct.pack_into('<I', im, b+fat*512+4*c, x)
    lbas = [part+heap+(chain[i//spc]-2)*spc+i % spc for i in range(n)]; data = boot.ljust(n*512, b'\0')
    for i, l in enumerate(lbas): im[l*512:l*512+512] = data[i*512:i*512+512]
    return im, struct.pack(f'<{n}I', *lbas)
bad = 0
with tempfile.TemporaryDirectory() as t:
    t = Path(t); exe = t/'x'; subprocess.run(['clang', '-O2', '-std=c11', '-w', '-I', a.include, Path(__file__).with_suffix('.c'), a.lib, '-o', exe], check=True)
    for kind, spread in (('exfat', False), ('exfat', True), ('fat32', False), ('fat32', True)):
        im, m = image(kind, spread); (t/'i').write_bytes(im); (t/'m').write_bytes(m); print(f'-- {kind}, file in {"scattered clusters" if spread else "one piece"}', flush=True)
        for case in (sorted(START)+sorted(STOP) if kind == 'exfat' else ['good', 'dead-host', 'flip-on-card', 'error-mid-read']):
            r = subprocess.run([exe, a.card/'ffinit.bin', a.card/'ffboot.bin', t/'i', t/'m', case], stdout=subprocess.PIPE, text=True); ok = r.returncode == (0 if case in START else 10); bad += not ok
            print(('PASS ' if ok else 'FAIL ')+r.stdout.strip(), flush=True)
print('ALL PASS' if not bad else f'{bad} FAILED'); sys.exit(bool(bad))
