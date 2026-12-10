#!/usr/bin/env python3
from pathlib import Path
from elftools.elf.elffile import ELFFile
import capstone, json, struct
R=Path('/andr36oid/work/reports/ppsspp-a35');D=R/'a35-pgo-bolt'
MASKS={275:0x60ffffe0,277:0x003ffc00,282:0x03ffffff,278:0x003ffc00,
       311:0x60ffffe0,312:0x003ffc00,283:0x03ffffff,286:0x003ffc00,
       285:0x003ffc00,299:0x003ffc00,284:0x003ffc00}
with (R/'a35-pgo/libppsspp_jni.so').open('rb') as f,(D/'libppsspp_jni.so').open('rb') as g:
    a,b=ELFFile(f),ELFFile(g)
    x,y=a.get_section_by_name('.text'),b.get_section_by_name('.text')
    xx,yy=x.data(),y.data();assert x['sh_addr']==y['sh_addr'] and len(xx)==len(yy)
    allowed={}
    for rel in b.get_section_by_name('.rela.text').iter_relocations():
        off=rel['r_offset']-y['sh_addr'];allowed[off]=allowed.get(off,0)|MASKS[rel['r_info_type']]
    opcode_changes=set();relocated=0
    for off in range(0,len(xx),4):
        p,q=struct.unpack_from('<I',xx,off)[0],struct.unpack_from('<I',yy,off)[0]
        if p!=q:relocated+=1
        if (p^q)&~allowed.get(off,0):opcode_changes.add(off)
    cs=capstone.Cs(capstone.CS_ARCH_ARM64,capstone.CS_MODE_ARM);cs.detail=True
    handled=set();pairs=[]
    for off in sorted(opcode_changes):
        if off in handled:continue
        old=list(cs.disasm(xx[off:off+8],x['sh_addr']+off))
        new=list(cs.disasm(yy[off:off+8],y['sh_addr']+off))
        assert [i.mnemonic for i in old]==['adrp','add']
        assert [i.mnemonic for i in new]==['nop','adr']
        op,ad=old;_,na=new
        assert op.operands[0].reg==ad.operands[0].reg==ad.operands[1].reg==na.operands[0].reg
        target=op.operands[1].imm+(ad.operands[2].imm<<ad.operands[2].shift.value)
        sec=next(s for s in a.iter_sections() if s['sh_flags']&2 and s['sh_addr']<=target<s['sh_addr']+s['sh_size'])
        mapped=target-sec['sh_addr']+b.get_section_by_name(sec.name)['sh_addr']
        assert na.operands[1].imm==mapped
        handled.update([off,off+4]);pairs.append(dict(offset=hex(off),target_section=sec.name,old_target=hex(target),new_target=hex(mapped)))
    assert opcode_changes==handled
    report=dict(status='PASS',instructions=len(xx)//4,changed_instructions=relocated,
                unclassified_opcode_changes=0,linker_ADRP_ADD_to_NOP_ADR_relaxations=pairs,
                all_other_changes_confined_to_AArch64_relocation_immediate_fields=True)
    (D/'evidence/instruction-audit.json').write_text(json.dumps(report,indent=2)+'\n')
    print('PASS',report['instructions'],'instructions;',len(pairs),'verified address-equivalent linker relaxations')
