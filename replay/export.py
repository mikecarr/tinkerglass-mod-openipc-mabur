import sys, pickle, struct, collections
pre,out=sys.argv[1:]; seen={}
for i in range(8):
    for t,m,l,ok,err,b,c in pickle.load(open(f'{pre}{i}.pkl','rb')): seen[round(t*1e5)]=(t,ok,b,err)
last=-1; seq=[]; bad=collections.Counter()
with open(out,'wb') as f:
    for k in sorted(seen):
        t,ok,b,err=seen[k]
        if t-last<3e-5: continue
        last=t
        if not(ok and b[10:16].hex()=='57427505d600'): bad[(err or 'bad checksum/other')[:60]]+=1; continue
        s=struct.unpack_from('<H',b,22)[0]>>4; seq.append(s); body=b[26 if b[0]==0x88 else 24:-4]
        f.write(struct.pack('<IQH',len(body),round(t*1e6)+1,s)+body)
u=set(seq); print(len(seq),'good packets, absent numbers',(max(u)-min(u)+1-len(u)) if max(u)-min(u)<3000 else 'wraps','| other',dict(bad))
