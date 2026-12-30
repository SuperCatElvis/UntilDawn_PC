#!/usr/bin/env python3
"""Checks around code signing (standard library only).
   signing_check.py stage BUILD_DIR... STAGE_DIR   copy exactly the three programs into the new STAGE_DIR, after checking them
   signing_check.py compare UNSIGNED_DIR SIGNED_DIR   the signed programs are the submitted ones plus a signature, nothing else
Whether a signature is valid is decided by Windows (tools/verify_signatures.ps1), not here."""
import hashlib, os, re, struct, sys

NAMES = ('UntilDawn.exe', 'UntilDawnLauncher.exe', 'UDLanguageImporter.exe')

def read(p):
    with open(p, 'rb') as f: return f.read()

def pe(d, n):
    if d[:2] != b'MZ': sys.exit(n + ': not a Windows program')
    h = struct.unpack_from('<I', d, 0x3c)[0]
    if d[h:h + 4] != b'PE\0\0' or struct.unpack_from('<H', d, h + 24)[0] != 0x20b: sys.exit(n + ': not a 64-bit PE file')
    chk, cert = h + 24 + 64, h + 24 + 112 + 4 * 8
    off, size = struct.unpack_from('<II', d, cert)
    return chk, cert, off, size

def body_hash(d, n):
    """SHA-256 over what Authenticode covers: all but the checksum, the certificate entry and the certificate table."""
    chk, cert, off, size = pe(d, n)
    if size and off + size != len(d): sys.exit(n + ': data after the signature')
    end = off if size else len(d)
    b = d[:end] + b'\0' * (-end % 8)
    return hashlib.sha256(b[:chk] + b[chk + 4:cert] + b[cert + 8:]).hexdigest()

def text(d, key):
    k = (key + '\0').encode('utf-16le'); i = d.find(k)
    if i < 0: return None
    i += len(k); i += -(i - d.find('VS_VERSION_INFO'.encode('utf-16le')) - 2) % 4
    while d[i:i + 2] == b'\0\0': i += 2
    e = i
    while d[e:e + 2] != b'\0\0': e += 2
    return d[i:e].decode('utf-16le')

def listing(p):
    got = sorted(os.listdir(p))
    if got != sorted(NAMES): sys.exit('%s must hold exactly %s, but holds %s' % (p, ', '.join(NAMES), ', '.join(got) or 'nothing'))

def stage(builds, out):
    os.makedirs(out)   # refuses an existing folder
    info = {}
    for n in NAMES:
        src = [os.path.join(b, n) for b in builds if os.path.isfile(os.path.join(b, n))]
        if len(src) != 1: sys.exit('%s: found %d times, expected once' % (n, len(src)))
        d = read(src[0])
        if pe(d, n)[3]: sys.exit(n + ': already signed')
        if b'UPX0' in d or b'UPX!' in d: sys.exit(n + ': contains a packer signature')
        if re.search(rb'[A-Za-z]:\\Users\\|/home/[a-z]|D:\\a\\|/d/a/', d): sys.exit(n + ': contains a personal or build-machine path')
        if text(d, 'OriginalFilename') != n: sys.exit(n + ': OriginalFilename missing or different')
        info[n] = (text(d, 'ProductName'), text(d, 'ProductVersion'))
        with open(os.path.join(out, n), 'wb') as f: f.write(d)
        print(n, len(d), 'bytes, sha256', hashlib.sha256(d).hexdigest(), info[n])
    if len(set(info.values())) != 1 or not all(next(iter(info.values()))): sys.exit('ProductName / ProductVersion missing or not the same in all three programs')
    listing(out)

def compare(a, b):
    listing(a); listing(b)
    for n in NAMES:
        u, s = read(os.path.join(a, n)), read(os.path.join(b, n))
        if pe(u, n)[3]: sys.exit(n + ': the submitted file was already signed')
        if not pe(s, n)[3]: sys.exit(n + ': no signature')
        if body_hash(u, n) != body_hash(s, n): sys.exit(n + ': the program itself was changed')
        print(n, 'is the submitted program plus a signature; sha256', hashlib.sha256(s).hexdigest())

if len(sys.argv) >= 4 and sys.argv[1] == 'stage': stage(sys.argv[2:-1], sys.argv[-1])
elif len(sys.argv) == 4 and sys.argv[1] == 'compare': compare(*sys.argv[2:])
else: sys.exit(__doc__)
