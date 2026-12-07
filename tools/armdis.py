# armdis.py MODULE ADDR LEN [thumb]: disassemble from the extracted binaries (PH_DECOMP=decomp checkout)
import sys; import os; sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'recomp'))
from pathlib import Path
from db import Database
import capstone
db=Database(Path(os.environ.get('PH_DECOMP', '../ph')))
m=db.modules[sys.argv[1]]
a=int(sys.argv[2],16); n=int(sys.argv[3],16); th=len(sys.argv)>4
md=capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB if th else capstone.CS_MODE_ARM)
code=m.data[a-m.base:a-m.base+n]
for i in md.disasm(code,a):
    print('%08x: %-8s %s'%(i.address,i.mnemonic,i.op_str))
