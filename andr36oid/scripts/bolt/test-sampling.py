#!/usr/bin/env python3
from pathlib import Path
from types import SimpleNamespace, ModuleType
import contextlib, importlib.util, io, json, sys, tempfile, unittest

BASE=Path(__file__).resolve().parent
ELF=Path('/andr36oid/work/reports/ppsspp-a35/a35-pgo-bolt/libppsspp_jni.so')
s=importlib.util.spec_from_file_location('converter',BASE/'simpleperf-to-fdata.py')
m=importlib.util.module_from_spec(s);s.loader.exec_module(m)
IDENT,STARTS,FUNCS=m.symbols(ELF)
START=next(a for a,(size,name) in FUNCS.items() if name=='XXH3_64bits/1')

class Samples(unittest.TestCase):
    def test_local_symbol_name(self):
        self.assertEqual(FUNCS[START][1],'XXH3_64bits/1')
        self.assertIsNone(m.local_name('same_local',False,{'same_local':2}))
        self.assertEqual(m.local_name('global',True,{}),'global')
    def test_entry(self):self.assertEqual(m.locate(START,STARTS,FUNCS),('XXH3_64bits/1',0))
    def test_offset(self):self.assertEqual(m.locate(START+4,STARTS,FUNCS),('XXH3_64bits/1',4))
    def test_unaligned(self):self.assertIsNone(m.locate(START+1,STARTS,FUNCS))
    def test_below_text(self):self.assertIsNone(m.locate(0,STARTS,FUNCS))
    def test_end_excluded(self):self.assertNotEqual(m.locate(START+FUNCS[START][0],STARTS,FUNCS),('XXH3_64bits/1',FUNCS[START][0]))

    def convert(self, addresses, ident=IDENT, event='cpu-clock:u', dso='/data/app/example/lib/arm64/libppsspp_jni.so'):
        class FakeReport:
            def SetRecordFile(self,path):self.index=-1
            def GetNextSample(self):
                self.index+=1
                # Deliberately unrelated runtime IP: only the API's file vaddr is valid.
                return SimpleNamespace(ip=0x7fffff0000,period=1000000) if self.index<len(addresses) else None
            def GetEventOfCurrentSample(self):return SimpleNamespace(name=event)
            def GetSymbolOfCurrentSample(self):return SimpleNamespace(dso_name=dso,vaddr_in_file=addresses[self.index])
            def GetBuildIdForPath(self,path):return ident
            def Close(self):pass
        fake=ModuleType('simpleperf_report_lib');fake.ReportLib=FakeReport
        prev=sys.modules.get('simpleperf_report_lib');sys.modules['simpleperf_report_lib']=fake
        argv=sys.argv
        try:
            with tempfile.TemporaryDirectory() as temp:
                out=Path(temp)/'out.fdata'
                sys.argv=['converter','fixture-not-real-perf.data',str(ELF),str(out)]
                with contextlib.redirect_stdout(io.StringIO()):m.main()
                return out.read_text(),json.loads(Path(str(out)+'.json').read_text())
        finally:
            sys.argv=argv
            if prev is None:sys.modules.pop('simpleperf_report_lib',None)
            else:sys.modules['simpleperf_report_lib']=prev

    def test_real_pc_aggregation_format(self):
        data,report=self.convert([START,START,START+4])
        self.assertEqual(data,'no_lbr cpu-clock\n1 XXH3_64bits/1 0 2\n1 XXH3_64bits/1 4 1\n')
        self.assertEqual(report['stats']['mapped_library_samples'],3)
    def test_unknown_sample_not_invented(self):
        _,report=self.convert([0,START])
        self.assertEqual(report['stats']['unresolved_or_ambiguous_library_samples'],1)
    def test_wrong_build_rejected(self):
        with self.assertRaisesRegex(ValueError,'Wrong binary'):self.convert([START],ident='ab'*20)
    def test_zero_padded_build_id(self):
        self.assertIn('XXH3_64bits/1',self.convert([START],ident='0x'+IDENT+'00'*4)[0])
    def test_wrong_event_rejected(self):
        with self.assertRaisesRegex(ValueError,'Expected only cpu-clock'):self.convert([START],event='instructions')
    def test_empty_rejected(self):
        with self.assertRaisesRegex(ValueError,'No usable'):self.convert([])
    def test_other_library_not_assigned(self):
        with self.assertRaisesRegex(ValueError,'No usable'):self.convert([START],dso='/apex/libc.so')
    def test_only_unresolved_rejected(self):
        with self.assertRaisesRegex(ValueError,'No usable'):self.convert([0,START+1])

if __name__=='__main__':unittest.main(verbosity=2)
