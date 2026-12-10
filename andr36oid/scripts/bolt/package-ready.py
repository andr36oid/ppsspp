#!/usr/bin/env python3
"""Package a relocation-bearing PGO library for a fresh sampling run."""
from pathlib import Path
import hashlib, json, struct, subprocess, zipfile
from elftools.elf.elffile import ELFFile

R = Path('/andr36oid/work/reports/ppsspp-a35')
D = R / 'a35-pgo-bolt'
LLVM = Path('/opt/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin')
BT = Path('/opt/android-sdk/build-tools/35.0.0')
OLD = R / 'a35-pgo/PPSSPP-A35-PGO-1.19.3-arm64.apk'

def sha(data):
    return hashlib.sha256(data).hexdigest()

def patch_version(data):
    data = bytearray(data)
    pos, resources, changes = 8, [], 0
    while pos < len(data):
        kind, header, size = struct.unpack_from('<HHI', data, pos)
        assert size >= header and pos + size <= len(data)
        if kind == 0x180:
            resources = list(struct.unpack_from('<' + 'I' * ((size-header)//4), data, pos+header))
        elif kind == 0x102:
            start, width, count = struct.unpack_from('<HHH', data, pos+24)
            for n in range(count):
                off = pos + 16 + start + n * width
                name = struct.unpack_from('<I', data, off+4)[0]
                if name < len(resources) and resources[name] == 0x0101021b:
                    assert data[off+15] == 0x10  # TYPE_INT_DEC
                    assert struct.unpack_from('<I', data, off+16)[0] == 119030000
                    struct.pack_into('<I', data, off+16, 119030001)
                    changes += 1
        pos += size
    assert changes == 1
    return bytes(data)

def allocated(path):
    with path.open('rb') as f:
        elf = ELFFile(f)
        return {s.name:s.data() for s in elf.iter_sections() if s['sh_flags'] & 2}

def exports(path):
    with path.open('rb') as f:
        elf = ELFFile(f)
        return sorted((s.name, s['st_info']['type'], s['st_info']['bind'], s['st_other']['visibility'])
                      for s in elf.get_section_by_name('.dynsym').iter_symbols()
                      if s['st_shndx'] != 'SHN_UNDEF' and s.name)

old = R/'a35-pgo/libppsspp_jni.so'
new = D/'libppsspp_jni.so'
a, b = allocated(old), allocated(new)
assert set(a) == set(b)
different = [n for n in a if a[n] != b[n]]
# --emit-relocs changes lld's ordering of read-only data/unwind sections.
# Audit all text/data content differences against explicit linker relocation sites.
relocation_audit = {}
with old.open('rb') as fa, new.open('rb') as fb:
    ea, eb = ELFFile(fa), ELFFile(fb)
    for name in ['.text', '.rodata', '.gcc_except_table']:
        x,y = ea.get_section_by_name(name),eb.get_section_by_name(name)
        xx,yy = x.data(),y.data()
        assert len(xx) == len(yy)
        if name == '.text': assert x['sh_addr'] == y['sh_addr']
        changed_bytes = {i for i,(v,w) in enumerate(zip(xx,yy)) if v != w}
        covered = set()
        for rel in eb.get_section_by_name('.rela'+name).iter_relocations():
            off = rel['r_offset']-y['sh_addr']
            width = 8 if rel['r_info_type'] in [257,260] else 4
            covered.update(range(off,off+width))
        assert not changed_bytes-covered, (name,len(changed_bytes-covered))
        relocation_audit[name] = dict(bytes=len(xx), changed_bytes=len(changed_bytes), unrelocated_changes=0)
    af = sorted((s.name,s['st_value'],s['st_size']) for s in ea.get_section_by_name('.symtab').iter_symbols() if s['st_info']['type']=='STT_FUNC')
    bf = sorted((s.name,s['st_value'],s['st_size']) for s in eb.get_section_by_name('.symtab').iter_symbols() if s['st_info']['type']=='STT_FUNC')
    assert af == bf
assert exports(old) == exports(new)
with new.open('rb') as f:
    elf = ELFFile(f)
    assert elf.get_section_by_name('.rela.text').num_relocations() > 0
    build_id = next(n['n_desc'] for n in elf.get_section_by_name('.note.gnu.build-id').iter_notes())
strip = D/'apk-libppsspp_jni.so'
subprocess.run([str(LLVM/'llvm-strip'), '--strip-all', '-o', str(strip), str(new)], check=True)
assert allocated(strip) == b
payload = strip.read_bytes()
unsigned, aligned = D/'unsigned.apk', D/'aligned.apk'
changed, identical = [], []
with zipfile.ZipFile(OLD) as z, zipfile.ZipFile(unsigned, 'w') as out:
    for info in z.infolist():
        name = info.filename
        if name.upper().startswith('META-INF/') and name.upper().endswith(('.SF','.RSA','.DSA','.EC','MANIFEST.MF')):
            continue
        data = z.read(name)
        if name == 'AndroidManifest.xml':
            data = patch_version(data); changed.append(name)
        elif name == 'lib/arm64-v8a/libppsspp_jni.so':
            data = payload; changed.append(name)
        else:
            identical.append(name)
        out.writestr(info, data)
apk = D/'PPSSPP-A35-PGO-BOLT-ready-1.19.3-arm64.apk'
subprocess.run([str(BT/'zipalign'), '-P', '16', '-f', '4', str(unsigned), str(aligned)], check=True)
subprocess.run([str(BT/'apksigner'), 'sign', '--ks', '/srv/ppsspp-a35/build-support/debug.keystore',
                '--ks-key-alias', 'androiddebugkey', '--ks-pass', 'pass:android', '--key-pass', 'pass:android',
                '--v4-signing-enabled', 'false', '--out', str(apk), str(aligned)], check=True)
subprocess.run([str(BT/'zipalign'), '-c', '-P', '16', '4', str(apk)], check=True)
signed = subprocess.check_output([str(BT/'apksigner'),'verify','--verbose','--print-certs',str(apk)],text=True)
old_signed = subprocess.check_output([str(BT/'apksigner'),'verify','--print-certs',str(OLD)],text=True)
cert = lambda s: next(l for l in s.splitlines() if 'certificate SHA-256 digest:' in l)
assert cert(signed) == cert(old_signed)
badging = subprocess.check_output([str(BT/'aapt2'),'dump','badging',str(apk)],text=True)
assert "name='org.ppsspp.ppsspp.a35pgo' versionCode='119030001'" in badging
assert "application-label:'PPSSPP A35 PGO'" in badging
with zipfile.ZipFile(OLD) as za, zipfile.ZipFile(apk) as zb:
    for name in identical:
        assert za.read(name) == zb.read(name), name
    assert zb.read('lib/arm64-v8a/libppsspp_jni.so') == payload
result = dict(status='PASS', optimized_by_bolt=False, role='CPU-clock sampling APK: same PGO compilation, relinked with retained relocations',
              package='org.ppsspp.ppsspp.a35pgo', versionCode=119030001, build_id=build_id,
              changed_allocated_sections=different, allocated_sections=len(a),
              identical_function_addresses_and_sizes=len(af),relocation_operand_audit=relocation_audit,
              exports=len(exports(new)), identical_zip_entries=len(identical), changed_zip_entries=changed,
              apk_sha256=sha(apk.read_bytes()), unstripped_sha256=sha(new.read_bytes()),
              stripped_sha256=sha(payload), certificate=cert(signed))
(D/'CHECKS.json').write_text(json.dumps(result,indent=2)+'\n')
(D/'evidence/badging.txt').write_text(badging)
(D/'evidence/signature.txt').write_text(signed)
print(json.dumps(result,indent=2))
