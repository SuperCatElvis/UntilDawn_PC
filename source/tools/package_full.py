#!/usr/bin/env python3
"""Lay out and zip the full release (the v0.5.0 download's layout) from a build folder. Deterministic: same inputs, same ZIP.
   python source/tools/package_full.py VERSION BUILD_DIR OUT_DIR
Writes OUT_DIR/UntilDawn_vVERSION.zip, .zip.sha256.txt (the form the updater reads) and SHA256SUMS.txt (every file)."""
import hashlib, os, re, sys, time, zipfile

V, B, OUT = sys.argv[1], sys.argv[2], sys.argv[3]
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
def read(*p):
    with open(os.path.join(*p), 'rb') as f: return f.read()
def repo(p): return read(ROOT, p)

src = read(ROOT, 'source/runtime/e3_platform.h').decode('utf-8')
if re.search(r'#define UD_VERSION "([^"]+)"', src).group(1) != V: sys.exit('UD_VERSION does not match ' + V)
for p in ('README.md', 'docs/INSTALLATION.md', 'docs/KNOWN_ISSUES.md', 'docs/releases/v%s.md' % V):
    t = repo(p).decode('utf-8')
    if 'v' + V not in t and 'UntilDawn_' + V not in t: sys.exit(p + ' does not mention v' + V)
m = re.search(r'static const char \*k_ud_ini_default =[^\n]*?\n?\s*((?:"(?:[^"\\]|\\.)*"\s*)+);', repo('source/runtime/ud_launch.c').decode('utf-8'))
if not m: sys.exit('k_ud_ini_default not found')
ini = ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1))).encode().decode('unicode_escape').encode('utf-8')

files = {
    'UntilDawn.exe': read(B, 'UntilDawn.exe'),
    'ud_langscan.exe': read(B, 'ud_langscan.exe'),
    'UDLanguageImporter.exe': read(B, 'UDLanguageImporter.exe'),
    'compat/ud_compat.exe': read(B, 'ud_compat.exe'),
    'compat/run_compat.bat': repo('compat/run_compat.bat'),
    'compat/README_COMPAT.txt': repo('compat/README_COMPAT.txt'),
    'pipelines.udm': repo('data/pipelines.udm'),
    'Config/settings.ini': ini,
    'Game/PUT_YOUR_GAME_FILES_HERE.txt': (b'Put the files of your own extracted Until Dawn (CUSA02636 or CUSA00194; see COMPATIBILITY.txt) with the 01.03 update here,\r\n'
                                          b'or set game_dir in Config\\settings.ini. See README.txt.\r\n'),
    'README.txt': repo('README.md'),
    'INSTALLATION.txt': repo('docs/INSTALLATION.md'),
    'CHANGELOG_v%s.md' % V: repo('docs/releases/v%s.md' % V),
    'COMPATIBILITY.txt': repo('docs/COMPATIBILITY.md'),
    'Controls.txt': repo('docs/CONTROLS.md'),
    'KNOWN_ISSUES.txt': repo('docs/KNOWN_ISSUES.md'),
    'LANGUAGE_PACKS_README.txt': repo('docs/LANGUAGE_PACKS.md'),
    'LICENSE.txt': repo('LICENSE'),
    'THIRD_PARTY_NOTICES.txt': repo('THIRD_PARTY_NOTICES.md'),
}
# no packed programs, no personal paths; the only images allowed in a program are those of the v0.5.0 program icon
ico = read(B, 'untildawn.ico')
for n, d in files.items():
    if n.endswith('.exe') and (b'UPX0' in d or b'UPX!' in d): sys.exit(n + ': contains a packer signature')
    if n.endswith('.exe'):
        for m in re.finditer(rb'\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR', d):
            end = d.find(b'IEND\xaeB`\x82', m.start())
            if n != 'UntilDawn.exe' or end < 0 or d[m.start():end + 8] not in ico: sys.exit(n + ': contains an image that is not the program icon')
    if re.search(rb'[A-Za-z]:\\Users\\|/home/[a-z]|/sessions/', d): sys.exit(n + ': contains a personal or build-machine path')

top = 'UntilDawn_%s/' % V
when = time.gmtime(int(os.environ.get('SOURCE_DATE_EPOCH', '315532800')))[:6]
os.makedirs(OUT, exist_ok=True)
name = 'UntilDawn_v%s.zip' % V
with zipfile.ZipFile(os.path.join(OUT, name), 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for n in sorted(files):
        i = zipfile.ZipInfo(top + n, when); i.compress_type = zipfile.ZIP_DEFLATED; i.external_attr = 0o644 << 16; i.create_system = 0
        z.writestr(i, files[n], compresslevel=9)
digest = hashlib.sha256(read(OUT, name)).hexdigest()
with open(os.path.join(OUT, name + '.sha256.txt'), 'w', newline='\n') as f: f.write('%s  %s\n' % (digest, name))
with open(os.path.join(OUT, 'SHA256SUMS.txt'), 'w', newline='\n') as f:
    f.write('%s  %s\n' % (digest, name))
    for n in sorted(files): f.write('%s  %s%s\n' % (hashlib.sha256(files[n]).hexdigest(), top, n))
print(name, os.path.getsize(os.path.join(OUT, name)), 'bytes, sha256', digest)
