from pathlib import Path
import sys,json,hashlib,subprocess,zipfile,struct,shlex,re,collections,shutil,datetime
W=Path('/srv/ppsspp-a35');R=Path('/andr36oid/work/reports/ppsspp-a35');mode=sys.argv[1];out=R/('a35-pgo' if mode=='pgo-use' else mode);out.mkdir(exist_ok=True)
def sha(b):return hashlib.sha256(b).hexdigest()
def run(args):return subprocess.check_output([str(a) for a in args],stderr=subprocess.STDOUT,text=True)
def sections(data):
 h=struct.unpack_from('<16sHHIQQQIHHHHHH',data);assert h[0][:5]==b'\x7fELF\x02' and h[2]==183
 rows=[struct.unpack_from('<IIQQQQIIQQ',data,h[6]+i*h[11]) for i in range(h[12])];names=rows[h[13]];names=data[names[4]:names[4]+names[5]];ret={}
 for row in rows:
  n=names[row[0]:].split(b'\0',1)[0].decode()
  ret[n]={'type':row[1],'flags':row[2],'size':row[5],'sha256':sha(data[row[4]:row[4]+row[5]]) if row[1]!=8 else None}
 return ret
apks=list((W/'build'/mode/'android/outputs/apk/normal/release').glob('*.apk'));assert len(apks)==1,apks
native=next(p.parent for p in (W/'native'/mode).rglob('CMakeCache.txt') if (p.parent/'build.ninja').exists())
libs=list((W/'build'/mode/'android/intermediates/cxx').glob('**/obj/arm64-v8a/libppsspp_jni.so'));assert len(libs)==1,libs
apk=apks[0];lib=libs[0];dest=out/('PPSSPP-'+('base' if mode=='baseline' else ('A35-PGO' if mode=='pgo-use' else mode))+'-1.19.3-arm64.apk');shutil.copyfile(apk,dest);shutil.copyfile(lib,out/'libppsspp_jni.so')
with zipfile.ZipFile(apk) as z:
 abis=sorted({n.split('/')[1] for n in z.namelist() if n.startswith('lib/')});assert abis==['arm64-v8a'],abis
 names=[n for n in z.namelist() if n.startswith('lib/') and n.endswith('.so')];expected=['libfile_redirect_hook.so','libgsl_alloc_hook.so','libhook_impl.so','libmain_hook.so','libppsspp_jni.so'];assert sorted(Path(n).name for n in names)==sorted(expected),names
 packed=z.read('lib/arm64-v8a/libppsspp_jni.so');(out/'apk-libppsspp_jni.so').write_bytes(packed)
 raw=lib.read_bytes();a=sections(raw);b=sections(packed);assert '.debug_info' in a and a['.debug_info']['size']>0
 runtime={n:v for n,v in a.items() if v['flags']&2};runtime_b={n:v for n,v in b.items() if v['flags']&2};assert runtime==runtime_b,'stripped library has different loaded sections'
tools=Path('/opt/android-sdk/build-tools/35.0.0');badging=run([tools/'aapt','dump','badging',apk]);(out/'badging.txt').write_text(badging)
appid='org.ppsspp.ppsspp.base' if mode=='baseline' else ('org.ppsspp.ppsspp.pgo' if mode=='pgo-instr' else ('org.ppsspp.ppsspp.a35pgo' if mode=='pgo-use' else 'org.ppsspp.ppsspp.a35'));label='PPSSPP base' if mode=='baseline' else ('PPSSPP pgo' if mode=='pgo-instr' else ('PPSSPP A35 PGO' if mode=='pgo-use' else 'PPSSPP A35'))
assert "package: name='"+appid+"'" in badging and "versionName='1.19.3'" in badging and "application-label:'"+label+"'" in badging
assert "launchable-activity: name='org.ppsspp.ppsspp.PpssppActivity'" in badging
(out/'signature.txt').write_text(run([tools/'apksigner','verify','--verbose','--print-certs',apk]));(out/'zipalign.txt').write_text(run([tools/'zipalign','-c','-v','4',apk]))
ndk=W/'toolchains/android-ndk-r21e' if mode=='baseline' else Path('/opt/android-sdk/ndk/28.2.13676358');llvm=ndk/'toolchains/llvm/prebuilt/linux-x86_64/bin'
nm=run([llvm/'llvm-nm','-D','--defined-only',lib]);exports=sorted(l.split()[-1] for l in nm.splitlines() if l.strip());jni=[n for n in exports if n=='JNI_OnLoad' or n.startswith('Java_')];assert 'JNI_OnLoad' in jni and len(jni)>30
(out/'JNI-exports.txt').write_text('\n'.join(jni)+'\n');(out/'dynamic-exports.txt').write_text(nm)
if mode!='baseline':
 expected_jni=(R/'baseline/JNI-exports.txt').read_text().splitlines()
 if mode=='pgo-instr':expected_jni=sorted(expected_jni+['Java_org_ppsspp_ppsspp_PgoReceiver_dumpProfile'])
 assert jni==expected_jni,(mode,set(jni)^set(expected_jni))
syms=run([llvm/'llvm-nm','-C','--defined-only',lib]);(out/'symbols.txt').write_text(syms)
assert 'DrawEngineVulkan::' in syms and 'DrawEngineGLES::' in syms and 'VertexDecoderJitCache::' in syms and 'XXH3_64bits' in syms
for file,args in [('elf-dynamic.txt',['--dynamic']),('elf-sections.txt',['--sections','--wide']),('compiler-comments.txt',['-p','.comment'])]:(out/file).write_text(run([llvm/'llvm-readelf',*args,lib]))
commands=json.loads((native/'compile_commands.json').read_text());shutil.copyfile(native/'compile_commands.json',out/'compile_commands.json');shutil.copyfile(native/'CMakeCache.txt',out/'CMakeCache.txt')
full=run(['/opt/android-sdk/cmake/3.22.1/bin/ninja','-C',native,'-t','compdb','-x']);(out/'ninja-expanded-commands.json').write_text(full);expanded=json.loads(full)
links=[q for q in expanded if Path(q['output']).name=='libppsspp_jni.so' and '-shared' in q['command']];assert len(links)==1, len(links);link=links[0]['command'];(out/'link-command.txt').write_text(link+'\n')
opts=collections.Counter();cpu=collections.Counter();asm=[]
for q in commands:
 args=shlex.split(q['command']);opt=[x for x in args if re.match(r'^-O[0-3sz]$',x)];opts[opt[-1] if opt else '(implicit)']+=1;cp=[x for x in args if x.startswith('-mcpu=')];cpu[cp[-1] if cp else '(generic)']+=1
 if Path(q['file']).suffix in ['.s','.S','.asm']:asm.append(q['file'])
 if mode!='baseline':
  assert cp and cp[-1]=='-mcpu=cortex-a35+crypto+crc',q['file']
  if Path(q['file']).suffix not in ['.s','.S','.asm']:
   assert opt and opt[-1]=='-O3',(q['file'],opt)
   assert '-flto=thin' in args and '-fno-plt' in args and '-fno-semantic-interposition' in args,q['file']
if mode!='baseline':
 for flag in ['-Bsymbolic-functions','--gc-sections','--icf=safe','--lto-O3']:assert flag in link,flag
 driver=run([llvm/'aarch64-linux-android21-clang++','-mcpu=cortex-a35+crypto+crc','-mno-fix-cortex-a53-835769','-shared','-fuse-ld=lld',W/'flags-smoke.c','-o',W/'driver-link-check.so','-###']);assert '--fix-cortex-a53-843419' not in driver and '-mfix-cortex-a53-835769' not in driver
 (out/'driver-link-check.txt').write_text(driver)
# Reuse exactly the recorded preprocessing command for xxhash.
q=next(q for q in commands if Path(q['file']).name in ['xxhash.c','xxhash.cpp']);args=shlex.split(q['command']);clean=[];skip=False
for x in args:
 if skip:skip=False;continue
 if x in ['-o','-MF','-MT','-MQ']:skip=True;continue
 if x in ['-c','-MD','-MMD']:continue
 clean.append(x)
pp=subprocess.run(clean+['-dM','-E'],cwd=q['directory'],text=True,capture_output=True);assert pp.returncode==0,pp.stderr
mac=pp.stdout;(out/'xxhash-preprocessor.txt').write_text(mac);assert '#define XXH_VECTOR XXH_NEON' in mac and ('#define __ARM_NEON ' in mac or '#define __ARM_NEON__ ' in mac)
if mode!='baseline':assert '#define __ARM_FEATURE_CRC32 1' in mac and '#define __ARM_FEATURE_CRYPTO 1' in mac
representative=next(q for q in commands if Path(q['file']).name=='GPUCommonHW.cpp')
actual_opts=collections.Counter();actual_cpu=collections.Counter();actual_objects=set();pch=[];inactive=[]
for q in commands:
 a=shlex.split(q['command']);p=Path(a[a.index('-o')+1]);p=p if p.is_absolute() else Path(q['directory'])/p
 if not p.exists():inactive.append(q['file']);continue
 if p.suffix=='.pch':pch.append(str(p));continue
 if p.resolve() in actual_objects:continue
 actual_objects.add(p.resolve());o=[x for x in a if re.match(r'^-O[0-3sz]$',x)];c=[x for x in a if x.startswith('-mcpu=')];actual_opts[o[-1] if o else '(implicit)']+=1;actual_cpu[c[-1] if c else '(generic)']+=1
version=run([llvm/'clang','--version']);header='PPSSPP v1.19.3 '+mode+'\n\nUpstream commit: e49c0bd8836a8a8f678565357773386f1174d3f5\nApplication ID: '+appid+'\nNDK: '+str(ndk)+'\n'+version+'\nConfiguration: upstream Android normalRelease (CMake RelWithDebInfo).\nCompilation jobs <=8; one native link; ThinLTO workers <=8.\n\nConfigured optimization counts: '+str(dict(opts))+'\nConfigured CPU counts: '+str(dict(cpu))+'\nAssembly sources built by CMake: '+str(asm)+'\n\nAll exact per-source commands: compile_commands.json\nAll expanded Ninja commands: ninja-expanded-commands.json\n\nRepresentative hot-path compile command:\n'+representative['command']+'\n\nComplete shared-library link command:\n'+link+'\n'
header+='\nActual built code objects: '+str(len(actual_objects))+'\nActual object optimization counts: '+str(dict(actual_opts))+'\nActual object CPU counts: '+str(dict(actual_cpu))+'\nPrecompiled headers (not code): '+str(pch)+'\nOptional sources not built: '+str(inactive)+'\n'
(out/'FLAGS.txt').write_text(header)
report={'status':'PASS','mode':mode,'APK':str(dest),'APK_sha256':sha(dest.read_bytes()),'APK_bytes':dest.stat().st_size,'unstripped_library_sha256':sha(raw),'unstripped_library_bytes':len(raw),'packed_library_sha256':sha(packed),'packed_library_bytes':len(packed),'all_loaded_ELF_sections_equal_before_after_strip':True,'application_id':appid,'label':label,'abis':abis,'jni_exports':len(jni),'dynamic_exports':len(exports),'native_compilation_units':len(actual_objects),'configured_compilation_commands':len(commands),'optimization_counts':dict(actual_opts),'cpu_counts':dict(actual_cpu),'configured_optimization_counts':dict(opts),'configured_cpu_counts':dict(cpu),'precompiled_headers':pch,'optional_sources_not_built':inactive,'assembly_sources':asm,'GLES_and_Vulkan_code_present':True,'xxhash_NEON':True,'native_source_patches':[],'upstream_driver_hook_libraries':True,'instrumentation_glue_added':(['pgo-build-support/profile.cpp','pgo-build-support/java/org/ppsspp/ppsspp/PgoReceiver.java','pgo-build-support/pgo-instr-manifest.xml'] if mode=='pgo-instr' else []),'built_at_UTC':datetime.datetime.now(datetime.timezone.utc).isoformat()}
(out/'CHECKS.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
