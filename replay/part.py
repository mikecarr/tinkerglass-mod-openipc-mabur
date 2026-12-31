import sys, pickle
from ht import iqp, receiver
s=float(sys.argv[2]); x=iqp.to_20msps(iqp.read(sys.argv[1],s,0.26),-0.5e6)
pickle.dump([(s+p.start/20e6,p.mcs,p.length,p.fcs_ok,p.error,p.psdu,p.cfo_hz) for p in receiver.receive(x)],open(sys.argv[3],'wb'))
