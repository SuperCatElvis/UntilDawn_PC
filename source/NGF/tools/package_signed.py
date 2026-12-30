#!/usr/bin/env python3
"""Zip the release layout around already signed programs and write the checksums (so they describe the signed files).
   package_signed.py SIGNED_DIR BUILD_DIR OUT_DIR SUFFIX [SEED_DIR]
SUFFIX is added to the archive's name (-TEST-SIGNED for test certificates; '' for a release). SEED_DIR: the shader_seed files;
they are not in this repository, and without SUFFIX the script refuses to build an archive that lacks them."""
import hashlib, os, re, sys, time, zipfile

SIGNED, B, OUT, SUFFIX = sys.argv[1:5]
SEED = sys.argv[5] if len(sys.argv) > 5 else None
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
def read(*p):
    with open(os.path.join(*p), 'rb') as f: return f.read()
h = read(ROOT, 'source/NGF/runtime/e3_platform.h').decode('utf-8')
show = re.search(r'#define UD_VERSION_SHOW "([^"]+)"', h).group(1)      # v0.6.0 Pre-Release 2
num = '.'.join(re.search(r'#define UD_VERSION "([^"]+)"', h).group(1).split('.')[:3])
notes = 'v' + num + ('-pre.' + show.rsplit(' ', 1)[1] if 'Pre-Release' in show else '')
files = {n: read(SIGNED, n) for n in ('UntilDawn.exe', 'UntilDawnLauncher.exe', 'UDLanguageImporter.exe')}
files.update({
    'ud_langscan.exe': read(B, 'ud_langscan.exe'),
    'compat/ud_compat.exe': read(B, 'ud_compat.exe'),
    'compat/run_compat.bat': read(ROOT, 'compat/run_compat.bat'),
    'compat/README_COMPAT.txt': read(ROOT, 'compat/README_COMPAT.txt'),
    'Game/PUT_YOUR_GAME_FILES_HERE.txt': (b'Put the files of your own extracted Until Dawn (CUSA02636 or CUSA00194; see COMPATIBILITY.txt) with the 01.03 update here,\r\n'
                                          b'or set game_dir in Config\\settings.ini. See README.txt.\r\n'),
    'CHANGELOG_%s.md' % notes: read(ROOT, 'docs/releases/%s.md' % notes),
})
for name, src in (('README.txt', 'README.md'), ('INSTALLATION.txt', 'docs/INSTALLATION.md'), ('COMPATIBILITY.txt', 'docs/COMPATIBILITY.md'),
                  ('Controls.txt', 'docs/CONTROLS.md'), ('KNOWN_ISSUES.txt', 'docs/KNOWN_ISSUES.md'), ('LANGUAGE_PACKS_README.txt', 'docs/LANGUAGE_PACKS.md'),
                  ('LICENSE.txt', 'LICENSE'), ('THIRD_PARTY_NOTICES.txt', 'THIRD_PARTY_NOTICES.md')):
    files[name] = read(ROOT, src)
if SEED:
    for n in ('ngf_manifest.bin', 'ngf_recipes.bin', 'ngf_shloc.bin'): files['shader_seed/' + n] = read(SEED, n)
elif not SUFFIX: sys.exit('shader_seed is missing: this would not be a complete release')
else: print('note: no shader_seed in this test archive')

top = 'UntilDawn_%s/' % num
name = 'UntilDawn_%s%s.zip' % (show.replace(' ', '_'), SUFFIX)
when = time.gmtime(int(os.environ.get('SOURCE_DATE_EPOCH', '315532800')))[:6]
os.makedirs(OUT)
with zipfile.ZipFile(os.path.join(OUT, name), 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for n in sorted(files):
        i = zipfile.ZipInfo(top + n, when); i.compress_type = zipfile.ZIP_DEFLATED; i.external_attr = 0o644 << 16; i.create_system = 0
        z.writestr(i, files[n], compresslevel=9)
digest = hashlib.sha256(read(OUT, name)).hexdigest()
with open(os.path.join(OUT, name + '.sha256.txt'), 'w', newline='\n') as f: f.write('%s  %s\n' % (digest, name))
with open(os.path.join(OUT, 'SHA256SUMS.txt'), 'w', newline='\n') as f:
    f.write('%s  %s\n' % (digest, name))
    for n in sorted(files): f.write('%s  %s%s\n' % (hashlib.sha256(files[n]).hexdigest(), top, n))
with zipfile.ZipFile(os.path.join(OUT, name)) as z:      # read back: the archive holds the signed bytes
    for n in files:
        if z.read(top + n) != files[n]: sys.exit(n + ': wrong bytes in the archive')
print(name, os.path.getsize(os.path.join(OUT, name)), 'bytes, sha256', digest)
