from pathlib import Path
import subprocess,json,re,struct,hashlib,shlex
W=Path('/srv/ppsspp-a35');R=Path('/andr36oid/work/reports/ppsspp-a35');P=R/'pgo-instr';B=Path('/opt/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin')
q=json.loads((P/'CHECKS.json').read_text());assert q['status']=='PASS' and q['application_id']=='org.ppsspp.ppsspp.pgo' and q['label']=='PPSSPP pgo' and q['jni_exports']==43
lib=P/'libppsspp_jni.so';data=lib.read_bytes();sections=subprocess.check_output([str(B/'llvm-readelf'),'--sections','--wide',str(lib)],text=True)
for name in ['__llvm_prf_cnts','__llvm_prf_data','__llvm_prf_names']:assert name in sections,name
assert b'/data/user/%u/org.ppsspp.ppsspp.pgo/files/ppsspp-pgo' in data
assert b'org.ppsspp.ppsspp.a35.pgo' not in data
nm=subprocess.check_output([str(B/'llvm-nm'),'--defined-only',str(lib)],text=True)
for name in ['Java_org_ppsspp_ppsspp_PgoReceiver_dumpProfile','__llvm_profile_dump','__llvm_profile_set_filename']:assert name in nm,name
assert not re.search(r'__profc.*(?:profile_init|make_dir|PgoReceiver)',nm)
ctor=int(re.search(r'^([0-9a-f]+)\s+t\s+_ZL12profile_initv$',nm,re.M)[1],16)
h=struct.unpack_from('<16sHHIQQQIHHHHHH',data);ss=[struct.unpack_from('<IIQQQQIIQQ',data,h[6]+i*h[11]) for i in range(h[12])];ns=ss[h[13]];tab=data[ns[4]:ns[4]+ns[5]];arr=next(s for s in ss if tab[s[0]:].split(b'\0',1)[0]==b'.init_array')
rel=subprocess.check_output([str(B/'llvm-readelf'),'-r',str(lib)],text=True);pairs=[(int(m[1],16),int(m[2],16)) for m in re.finditer(r'^\s*([0-9a-f]+)\s+[0-9a-f]+\s+R_AARCH64_RELATIVE\s+([0-9a-f]+)',rel,re.M)]
assert any(arr[3]<=off<arr[3]+arr[5] and target==ctor for off,target in pairs) or ctor in struct.unpack('<'+'Q'*(arr[5]//8),data[arr[4]:arr[4]+arr[5]]),'profile constructor not in init array'
base=next((W/'build/pgo-instr/android/intermediates/cxx').glob('**/obj/arm64-v8a'));hooks={}
for name in ['libmain_hook.so','libhook_impl.so','libfile_redirect_hook.so','libgsl_alloc_hook.so']:
 s=subprocess.check_output([str(B/'llvm-readelf'),'--sections','--wide',str(base/name)],text=True);assert 'llvm_prf' not in s,name;hooks[name]='uninstrumented'
for mode in ['baseline','a35']:
 assert 'llvm_prf' not in (R/mode/'elf-sections.txt').read_text()
for line in (R/'SHA256SUMS').read_text().splitlines():
 expected,name=line.split('  ',1);f=R/name;hasher=hashlib.sha256()
 with f.open('rb') as stream:
  while chunk:=stream.read(8<<20):hasher.update(chunk)
 assert hasher.hexdigest()==expected,name
commands=json.loads((P/'compile_commands.json').read_text());instrumented=[];excluded=[]
for c in commands:
 a=shlex.split(c['command']);target=re.search(r'CMakeFiles/([^/]+)\.dir',c['command']);target=target[1] if target else ''
 if target in ['main_hook','hook_impl','file_redirect_hook','gsl_alloc_hook','linkernsbypass']:
  assert '-fprofile-instr-generate' not in a,c['file'];excluded.append(c['file'])
 else:
  assert '-fprofile-instr-generate' in a and '-fprofile-update=atomic' in a,c['file'];instrumented.append(c['file'])
report={'status':'PASS','APK':q['APK'],'APK_sha256':q['APK_sha256'],'native_constructor_in_init_array':True,'dump_entrypoint':True,'JNI_exports':43,'profile_sections':True,'helper_functions_not_instrumented':True,'auxiliary_hooks':hooks,'profiled_configured_sources':len(instrumented),'excluded_configured_sources':excluded,'stage1_artifacts_unchanged':True,'normal_APKs_not_instrumented':True,'application_run':False,'device_access':False,'raw_profile_recorded':False,'profile_use_build_run':False}
(P/'PGO-CHECKS.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
