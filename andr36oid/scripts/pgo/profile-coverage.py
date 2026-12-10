from pathlib import Path
import re,json,heapq,hashlib
R=Path('/andr36oid/work/reports/ppsspp-a35/a35-pgo');summary=(R/'profile-summary.txt').read_text();expected_functions=int(re.search(r'^Total functions: (\d+)',summary,re.M)[1]);expected_counters=int(re.search(r'^Total number of blocks: (\d+)',summary,re.M)[1]);expected_sum=int(re.search(r'^Total count: (\d+)',summary,re.M)[1]);rows=[];cur=None;keys=set()
def finish():
 global cur
 if cur is None:return
 assert set(cur)>={'name','hash','declared','entry','blocks'},cur
 values=[cur['entry'],*cur['blocks']];assert len(values)==cur['declared'],(cur['name'],len(values),cur['declared']);assert all(n>=0 for n in values)
 key=(cur['name'],cur['hash']);assert key not in keys;keys.add(key)
 rows.append({'name':cur['name'],'hash':cur['hash'],'counters':len(values),'nonzero_counters':sum(v>0 for v in values),'entry_count':cur['entry'],'maximum_counter':max(values),'counter_sum':sum(values)})
 cur=None
with (R/'profile-all.txt').open() as f:
 for line in f:
  m=re.match(r'^  (.+):\s*$',line)
  if m:finish();cur={'name':m[1]};continue
  if cur is None:continue
  text=line.strip()
  if text.startswith('Hash:'):cur['hash']=text.split(':',1)[1].strip()
  elif text.startswith('Counters:'):cur['declared']=int(text.split(':',1)[1])
  elif text.startswith('Function count:'):cur['entry']=int(text.split(':',1)[1])
  elif text.startswith('Block counts:'):cur['blocks']=json.loads(text.split(':',1)[1])
finish()
assert len(rows)==expected_functions,(len(rows),expected_functions)
total_counters=sum(r['counters'] for r in rows);assert total_counters==expected_counters,(total_counters,expected_counters)
assert sum(r['counter_sum'] for r in rows)==expected_sum
executed=sum(r['maximum_counter']>0 for r in rows);entries=sum(r['entry_count']>0 for r in rows);nonzero=sum(r['nonzero_counters'] for r in rows)
hot=[r for r in rows if 'GPUCommonHW11FastRunLoop' in r['name'] or 'VtxDec_Tu16_C8888_Pfloat' in r['name'] or ('DrawEngineVulkan' in r['name'] and 'Flush' in r['name']) or re.search(r'(?:^|:)XXH3_64bits$',r['name'])]
report={'status':'PASS','definition':'Execution coverage of records retained by the merged instrumented native profile; zero-count/cold records are retained. Counters include each function-entry counter. These are not all ELF functions: raw FFmpeg, NDK runtime, JIT-generated code and uninstrumented auxiliary driver code are outside this denominator.','total_function_records':len(rows),'function_records_with_any_nonzero_counter':executed,'function_records_with_nonzero_entry':entries,'executed_function_percent':100*executed/len(rows),'total_counters':total_counters,'nonzero_counters':nonzero,'nonzero_counter_percent':100*nonzero/total_counters,'sum_of_counter_values':expected_sum,'profile_records_present_including_cold':len(rows),'training':'One owner-recorded raw file; 12 God of War battle-scene reloads with attacks, Vulkan','profile_sha256':hashlib.sha256((R/'training.profdata').read_bytes()).hexdigest(),'named_hotspots':hot,'top20_by_maximum_counter':heapq.nlargest(20,rows,key=lambda r:r['maximum_counter'])}
(R/'PROFILE-COVERAGE.json').write_text(json.dumps(report,indent=2)+'\n')
text=f"# Profile coverage\n\nThe owner trained 12 reloads of the God of War battle scene with attacks, using Vulkan.\n\n- Function records with nonzero execution: **{executed:,} / {len(rows):,} ({report['executed_function_percent']:.2f}%)**.\n- Records with nonzero entry counter: {entries:,}.\n- Nonzero counters: **{nonzero:,} / {total_counters:,} ({report['nonzero_counter_percent']:.2f}%)**.\n- All {len(rows):,} function records remain in the non-sparse merged profile, including cold zero-count records. Total sampled counter-value sum: {expected_sum:,}.\n\nThese measure which instrumented records this workload exercised; they do not mean the remaining functions lacked profile records. They exclude raw FFmpeg/NDK machine-code libraries, uninstrumented driver helpers and runtime-generated PSP JIT code. Frontend counter totals were checked against llvm-profdata's complete summary. Function coverage uses any nonzero counter, allowing a live snapshot where a branch count is observed after its entry counter was copied.\n\nThis is a workload-specific Vulkan profile; it is not coverage of every game or the GLES/software backends. Build consumption/mismatch diagnostics are recorded separately after compilation.\n\n| Named hotspot | Entry count | Maximum counter | Nonzero counters / total |\n|---|---:|---:|---:|\n"
for r in hot:text+=f"| `{r['name']}` | {r['entry_count']:,} | {r['maximum_counter']:,} | {r['nonzero_counters']} / {r['counters']} |\n"
(R/'PROFILE-COVERAGE.md').write_text(text)
print(f"COVERAGE_PASS functions={executed}/{len(rows)} ({report['executed_function_percent']:.2f}%) counters={nonzero}/{total_counters} ({report['nonzero_counter_percent']:.2f}%)")
