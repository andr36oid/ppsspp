from pathlib import Path
import json,subprocess,re,zipfile,hashlib,shlex,struct
W=Path('/srv/ppsspp-a35');R=Path('/andr36oid/work/reports/ppsspp-a35');O=R/'a35-pgo';B=Path('/opt/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin');q=json.loads((O/'CHECKS.json').read_text());assert q['status']=='PASS' and q['application_id']=='org.ppsspp.ppsspp.a35pgo' and q['label']=='PPSSPP A35 PGO' and q['jni_exports']==42
sections=(O/'elf-sections.txt').read_text();assert 'llvm_prf' not in sections and 'llvm_cov' not in sections
symbols=(O/'symbols.txt').read_text();assert 'Java_org_ppsspp_ppsspp_PgoReceiver' not in symbols and '__llvm_profile_dump' not in symbols and 'profile_init()' not in symbols
with zipfile.ZipFile(q['APK']) as z:
 for n in z.namelist():
  if re.fullmatch(r'classes\d*\.dex',n) or n=='AndroidManifest.xml':assert b'PgoReceiver' not in z.read(n),n
commands=json.loads((O/'compile_commands.json').read_text());eligible=[];excluded=[];objects=set();profile_objects=set();profile=O/'training.profdata';flag='-fprofile-instr-use='+str(profile)
for c in commands:
 a=shlex.split(c['command']);target=re.search(r'CMakeFiles/([^/]+)\.dir',c['command']);target=target[1] if target else '';op=Path(a[a.index('-o')+1]);op=op if op.is_absolute() else Path(c['directory'])/op
 if op.is_file() and op.suffix=='.o':objects.add(op.resolve())
 if target in ['main_hook','hook_impl','file_redirect_hook','gsl_alloc_hook','linkernsbypass']:
  assert flag not in a,c['file'];excluded.append(c['file'])
 else:
  assert flag in a,c['file'];eligible.append(c['file'])
  if op.is_file() and op.suffix=='.o':profile_objects.add(op.resolve())
 assert '-fprofile-instr-generate' not in a and '-fprofile-generate' not in a,c['file']
 assert not any(x.startswith('-Wno-profile-instr') for x in a),c['file']
for p in objects:
 with p.open('rb') as f:assert f.read(4)==b'BC\xc0\xde',p
log=(W/'logs/pgo-use-build.log').read_text();assert 'BUILD SUCCESSFUL' in log and not re.search(r'hash mismatch|mismatched data|profile data may be out of date|[-]Wprofile-instr-out-of-date',log,re.I)
warnings=re.findall(r'warning: no profile data available for file "([^"]+)"',log);assert sorted(warnings)==['compress.c','infback.c'],warnings
note=json.loads((O/'ZLIB-PROFILE-NOTE.json').read_text());assert note['status']=='PASS'
for name in warnings:assert len([c for c in commands if Path(c['file']).name==name])==1
base=next((W/'build/pgo-use/android/intermediates/cxx').glob('**/obj/arm64-v8a'));required={'libmain_hook.so':['android_dlopen_ext','android_load_sphal_library'],'libfile_redirect_hook.so':['fopen'],'libgsl_alloc_hook.so':['gsl_memory_alloc_pure','gsl_memory_alloc_pure_64','gsl_memory_free_pure'],'libhook_impl.so':['init_hook_param','init_gsl','hook_android_dlopen_ext','hook_android_load_sphal_library','hook_fopen','hook_gsl_memory_alloc_pure_64','hook_gsl_memory_free_pure']}
for name,expect in required.items():
 n=subprocess.check_output([str(B/'llvm-nm'),'-D','--defined-only',str(base/name)],text=True);names={l.split()[-1] for l in n.splitlines() if l.strip()};assert set(expect)<=names,(name,set(expect)-names)
 d=subprocess.check_output([str(B/'llvm-readelf'),'-d',str(base/name)],text=True)
 if name!='libhook_impl.so':assert 'libhook_impl.so' in d and 'GLOBAL' in d
for line in (R/'SHA256SUMS').read_text().splitlines():
 expected,name=line.split('  ',1);p=R/name;h=hashlib.sha256()
 with p.open('rb') as f:
  while data:=f.read(8<<20):h.update(data)
 assert h.hexdigest()==expected,name
source=W/'upstream';head=subprocess.check_output(['git','-C',str(source),'rev-parse','HEAD'],text=True).strip();assert head=='e49c0bd8836a8a8f678565357773386f1174d3f5'
assert not subprocess.check_output(['git','-C',str(source),'diff','--no-ext-diff','--name-status'],text=True)
coverage=json.loads((O/'PROFILE-COVERAGE.json').read_text());assert coverage['status']=='PASS'
report={'status':'PASS','profile_use_compilation_and_link':True,'profile_sha256':hashlib.sha256(profile.read_bytes()).hexdigest(),'profile_use_configured_entries':len(eligible),'profile_use_actual_code_objects':len(profile_objects),'ThinLTO_product_code_objects':len(objects),'unprofiled_auxiliary_sources':excluded,'profile_hash_mismatch_diagnostics':0,'unprofiled_file_diagnostics':warnings,'unprofiled_files_absent_from_training_ELF':True,'warning_suppression':False,'profile_generation_runtime_removed':True,'dump_receiver_removed':True,'JNI_exports':42,'GLES_and_Vulkan_code_present':True,'upstream_driver_hook_ABI':'PASS','previous_APK_and_library_hashes_unchanged':True,'upstream_source_unchanged':True,'profile_coverage':coverage,'device_access_by_worker':False,'profile_use_APK_executed_by_worker':False}
(O/'PROFILE-USE-CHECKS.json').write_text(json.dumps(report,indent=2)+'\n');print('PROFILE_USE_FINAL_PASS',q['APK'],q['APK_sha256']);print('profiled objects',len(profile_objects),'total ThinLTO objects',len(objects))
