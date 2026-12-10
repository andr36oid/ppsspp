#!/usr/bin/env python3
"""Convert real cpu-clock instruction samples, never compiler PGO counts, to BOLT no_lbr."""
from pathlib import Path
import argparse, bisect, collections, json, re, sys
from elftools.elf.elffile import ELFFile

def local_name(name, global_symbol, local_counts):
    # Data and NOTYPE symbols also consume BOLT's local-name suffixes.
    if not global_symbol and local_counts[name] != 1:
        return None
    return name if global_symbol else name+'/1'

def symbols(path):
    with Path(path).open('rb') as f:
        elf = ELFFile(f)
        ident = next(n['n_desc'] for n in elf.get_section_by_name('.note.gnu.build-id').iter_notes())
        entries, names = [], collections.defaultdict(set)
        table = list(elf.get_section_by_name('.symtab').iter_symbols())
        local_counts = collections.Counter(s.name for s in table if s.name and s['st_info']['bind']=='STB_LOCAL'
                                           and s['st_info']['type']!='STT_FILE' and s['st_shndx']!='SHN_UNDEF')
        for s in table:
            if s['st_info']['type'] != 'STT_FUNC' or not s['st_size'] or not s.name:
                continue
            if not isinstance(s['st_shndx'], int) or not elf.get_section(s['st_shndx'])['sh_flags'] & 4:
                continue
            entries.append((s['st_value'],s['st_size'],s.name,s['st_info']['bind'] != 'STB_LOCAL'))
            names[s.name].add(s['st_value'])
        by_start = collections.defaultdict(list)
        for start,size,name,glob in entries:
            # Ambiguous local spellings cannot be assigned safely without BOLT's disambiguation.
            if len(names[name]) == 1 and not re.search(r'\s', name):
                # BOLT always uniquifies locals; ambiguous suffixes must not be guessed.
                resolved=local_name(name,glob,local_counts)
                if resolved is not None:by_start[start].append((size,resolved,glob))
        starts = sorted(by_start)
        funcs = {}
        for start,rows in by_start.items():
            rows.sort(key=lambda r:(not r[2],r[1]))
            funcs[start] = rows[0][:2]
        return ident,starts,funcs

def locate(addr, starts, funcs):
    i = bisect.bisect_right(starts, addr)-1
    if i < 0:
        return None
    start = starts[i]
    size,name = funcs[start]
    return (name,addr-start) if start <= addr < start+size and addr % 4 == 0 else None

def write_profile(path, counts):
    with Path(path).open('w') as f:
        # Actual cpu-clock samples: don't falsely label as branch counts or cycles.
        f.write('no_lbr cpu-clock\n')
        for (name,offset),count in sorted(counts.items()):
            f.write(f'1 {name} {offset:x} {count}\n')

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('perf_data');p.add_argument('elf');p.add_argument('output')
    p.add_argument('--simpleperf-dir',default='/opt/android-sdk/ndk/28.2.13676358/simpleperf')
    a=p.parse_args();sys.path.insert(0,a.simpleperf_dir)
    from simpleperf_report_lib import ReportLib
    ident,starts,funcs=symbols(a.elf)
    lib=ReportLib();lib.SetRecordFile(a.perf_data)
    counts=collections.Counter();stats=collections.Counter();paths=set()
    try:
        while True:
            sample=lib.GetNextSample()
            if sample is None:break
            event=lib.GetEventOfCurrentSample().name
            if event.split(':',1)[0] != 'cpu-clock':
                raise ValueError('Expected only cpu-clock samples, got '+event)
            stats['all_samples']+=1
            s=lib.GetSymbolOfCurrentSample()
            if not s.dso_name.endswith('/libppsspp_jni.so'):
                continue
            if s.dso_name not in paths:
                actual=lib.GetBuildIdForPath(s.dso_name).lower().removeprefix('0x')
                if not (actual.startswith(ident) and set(actual[len(ident):]) <= {'0'}):
                    raise ValueError(f'Wrong binary build ID: {actual}, expected {ident}')
                paths.add(s.dso_name)
            stats['library_samples']+=1
            key=locate(s.vaddr_in_file,starts,funcs)
            if key is None:
                stats['unresolved_or_ambiguous_library_samples']+=1;continue
            counts[key]+=1;stats['mapped_library_samples']+=1
    finally:
        lib.Close()
    if not counts:raise ValueError('No usable libppsspp_jni.so samples; refusing an empty/fake profile')
    write_profile(a.output,counts)
    report=dict(status='PASS',build_id=ident,stats=dict(stats),functions=len({k[0] for k in counts}),
                sampled_addresses=len(counts),mapping='ELF vaddr, ASLR removed by simpleperf',
                weight='one per cpu-clock sample; fixed-frequency capture, no off-CPU or callchain samples')
    Path(a.output+'.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(report,indent=2))

if __name__=='__main__':main()
