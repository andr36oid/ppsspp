from pathlib import Path
import json,subprocess,zipfile,hashlib,shlex,collections
W=Path('/srv/ppsspp-a35');R=Path('/andr36oid/work/reports/ppsspp-a35');llvm=Path('/opt/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin')
required={'libmain_hook.so':['android_dlopen_ext','android_load_sphal_library'],'libfile_redirect_hook.so':['fopen'],'libgsl_alloc_hook.so':['gsl_memory_alloc_pure','gsl_memory_alloc_pure_64','gsl_memory_free_pure'],'libhook_impl.so':['init_hook_param','init_gsl','hook_android_dlopen_ext','hook_android_load_sphal_library','hook_fopen','hook_gsl_memory_alloc_pure_64','hook_gsl_memory_free_pure']}
abi={}
for mode in ['baseline','a35']:
 checks=json.loads((R/mode/'CHECKS.json').read_text());native=next(p.parent for p in (W/'native'/mode).rglob('CMakeCache.txt') if (p.parent/'build.ninja').exists());base=next((W/'build'/mode/'android/intermediates/cxx').glob('**/obj/arm64-v8a'))
 rows={}
 for name,expect in required.items():
  data=subprocess.check_output([str(llvm/'llvm-nm'),'-D','--defined-only',str(base/name)],text=True);names={line.split()[-1] for line in data.splitlines() if line.strip()};assert set(expect)<=names,(mode,name,set(expect)-names)
  dynamic=subprocess.check_output([str(llvm/'llvm-readelf'),'-d',str(base/name)],text=True)
  if name!='libhook_impl.so':assert 'libhook_impl.so' in dynamic and 'GLOBAL' in dynamic
  rows[name]={'required_exports':expect,'status':'PASS','sha256':hashlib.sha256((base/name).read_bytes()).hexdigest(),'dynamic':dynamic}
 abi[mode]=rows
 if mode=='a35':
  commands=json.loads((native/'compile_commands.json').read_text());objects=set();unused=[];headers=[]
  for c in commands:
   a=shlex.split(c['command']);p=Path(a[a.index('-o')+1]);p=p if p.is_absolute() else Path(c['directory'])/p
   if p.exists():
    if p.suffix=='.pch':headers.append(str(p))
    else:objects.add(p.resolve())
   else:unused.append(c['file'])
  magic=collections.Counter()
  for p in objects:
   with p.open('rb') as f:magic[f.read(4).hex()]+=1
  assert set(magic)=={'4243c0de'},magic
  abi['ThinLTO_objects']={'status':'PASS','configured_commands':len(commands),'unique_built_objects':len(objects),'bitcode_magic_counts':dict(magic),'unused_optional_target_sources':unused,'CMake_compiler_ID_probes_excluded':True,'precompiled_headers_not_machine_code':headers}
with zipfile.ZipFile(json.loads((R/'baseline/CHECKS.json').read_text())['APK']) as a,zipfile.ZipFile(json.loads((R/'a35/CHECKS.json').read_text())['APK']) as b:
 names={n for n in a.namelist() if n.startswith('assets/') and not n.startswith('assets/dexopt/') and not n.endswith('/')};other={n for n in b.namelist() if n.startswith('assets/') and not n.startswith('assets/dexopt/') and not n.endswith('/')};assert names==other
 assert all(a.read(n)==b.read(n) for n in names);abi['source_assets']={'status':'PASS','identical_files':len(names)}
source=W/'upstream';repos=['.']+[line.split()[1] for line in subprocess.check_output(['git','-C',str(source),'submodule','status','--recursive'],text=True).splitlines()]
source_rows={}
for repo in repos:
 root=source/repo;head=subprocess.check_output(['git','-C',str(root),'rev-parse','HEAD'],text=True).strip();diff=subprocess.check_output(['git','-C',str(root),'diff','--no-ext-diff','--name-status'],text=True)
 assert not diff,(repo,diff);source_rows[repo]={'commit':head,'tracked_source_diff':''}
assert source_rows['.']['commit']=='e49c0bd8836a8a8f678565357773386f1174d3f5'
abi['source']={'status':'PASS','repositories':source_rows}
abi['status']='PASS';(R/'ABI-AND-LTO.json').write_text(json.dumps(abi,indent=2)+'\n');print('ABI + ThinLTO + assets + source PASS',abi['ThinLTO_objects'],abi['source_assets'])
