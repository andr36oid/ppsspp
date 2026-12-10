from pathlib import Path
import json,subprocess,re,hashlib,shutil
W=Path('/srv/ppsspp-a35');R=Path('/andr36oid/work/reports/ppsspp-a35');E=R/'simd-evidence';E.mkdir(exist_ok=True);B=Path('/opt/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin')
def tool(name,*args):return subprocess.check_output([str(B/name),*map(str,args)],text=True,stderr=subprocess.STDOUT)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
proof={}
for mode in ['baseline','a35']:
 lib=R/mode/'libppsspp_jni.so';symbols=tool('llvm-nm','--defined-only',lib).splitlines();names=[l.split()[-1] for l in symbols if l.strip()]
 vertex=next(n for n in names if 'VtxDec_Tu16_C8888_Pfloat' in n)
 xx=next(n for n in names if 'XXH3_hashLong_64b_default' in n)
 for kind,symbol in [('vertex',vertex),('xxhash',xx)]:
  text=tool('llvm-objdump','-d','--disassemble-symbols='+symbol,lib);(E/(mode+'-'+kind+'.asm')).write_text(text)
  assert re.search(r'\bv\d+\.[124816]',text) or re.search(r'\bq\d+\b',text),(mode,kind)
 macro=(R/mode/'xxhash-preprocessor.txt').read_text();neon=[l for l in macro.splitlines() if any(x in l for x in ['#define XXH_VECTOR ','#define __ARM_NEON','#define __ARM_ARCH ','#define __ARM_FEATURE_CRC32','#define __ARM_FEATURE_CRYPTO','#define __ARM_FEATURE_AES','#define __ARM_FEATURE_SHA2'])]
 dynamic=tool('llvm-readelf','-r',lib);(E/(mode+'-relocations.txt')).write_text(dynamic)
 proof[mode]={'vertex_NEON':'PASS','XXH3_NEON':'PASS','macro_evidence':neon,'JUMP_SLOT_relocations':dynamic.count('R_AARCH64_JUMP_SLOT'),'memcpy_relocations':[l.strip() for l in dynamic.splitlines() if re.search(r'\bmemcpy\b',l)]}
pre={};ff=W/'upstream/ffmpeg/android/arm64/lib'
for p in sorted(ff.glob('*.a')):
 syms=tool('llvm-nm','--defined-only',p);pre[p.name]={'sha256':sha(p),'bytes':p.stat().st_size,'NEON_named_symbols':len([l for l in syms.splitlines() if 'neon' in l.lower()]),'source':'v1.19.3 ffmpeg submodule 82049cca2e4c1516ed00a77b502a21f91b7843f4','rebuilt':False,'ThinLTO':False}
p=E/'ffmpeg-fft_neon.o';p.write_bytes(subprocess.check_output([str(B/'llvm-ar'),'p',str(ff/'libavcodec.a'),'fft_neon.o']));text=tool('llvm-objdump','-d',p);assert re.search(r'\bv\d+\.',text);(E/'ffmpeg-fft-neon.asm').write_text(text)
strings=subprocess.check_output(['strings',str(ff/'libavutil.a')],text=True);config=next(l for l in strings.splitlines() if l.startswith('--logfile=conflog.txt'));assert '-O3' in config;(E/'ffmpeg-embedded-build-config.txt').write_text(config+'\n')
(R/'PREBUILTS.json').write_text(json.dumps({'status':'PASS','ffmpeg_archives':pre,'FFmpeg_neon_disassembly':'simd-evidence/ffmpeg-fft-neon.asm','embedded_configuration':'simd-evidence/ffmpeg-embedded-build-config.txt','other_prebuilts':['NDK libc++_static','NDK libc++abi','NDK compiler-rt builtins','device Bionic libc (dynamic, not inside APK)']},indent=2)+'\n')
libc=Path('/ramdisk/a36-hybrid-c8e-20261115/erofs-readback/system/apex/com.android.runtime/lib64/bionic/libc.so')
assert libc.is_file(),libc
shutil.copyfile(libc,E/'c8e-libc.so');text=tool('llvm-objdump','-d','--disassemble-symbols=memcpy',libc);assert re.search(r'\b(?:ldp|stp|ldr|str)\s+q\d+',text),text[:1500];(E/'c8e-bionic-memcpy.asm').write_text(text)
proof['Bionic_memcpy']={'status':'PASS','source':str(libc),'sha256':sha(libc),'bulk_copy_ASIMD_q_registers':True,'APK_supplies_replacement':False}
proof['status']='PASS';(R/'SIMD-CHECKS.json').write_text(json.dumps(proof,indent=2)+'\n');print(json.dumps(proof,indent=2))
