from pathlib import Path
import json,struct,hashlib
root=Path('/workspace/scratch/2bcebaed64a4');native=root/'ScarletNX/build-harmony/native-arm64';sdk=root/'tooling/sdk/native/sysroot/usr/lib/aarch64-linux-ohos'
def read(path):
 b=path.read_bytes();soff=struct.unpack_from('<Q',b,40)[0];ssize,snum=struct.unpack_from('<HH',b,58);sections=[struct.unpack_from('<IIQQQQIIQQ',b,soff+i*ssize) for i in range(snum)];exports=set();imports=set();weak=set();needed=[]
 for s in sections:
  if s[1] not in (6,11):continue
  tab=sections[s[6]];strings=b[tab[4]:tab[4]+tab[5]]
  def name(i):return strings[i:strings.index(b'\0',i)].decode()
  for off in range(s[4],s[4]+s[5],s[9]):
   if s[1]==11:
    n,info,vis,index,value,size=struct.unpack_from('<IBBHQQ',b,off);n=name(n)
    if not n:continue
    if index and info>>4 in (1,2) and vis&3 in (0,3):exports.add(n)
    elif index==0 and info>>4==1:imports.add(n)
    elif index==0 and info>>4==2:weak.add(n)
   else:
    tag,value=struct.unpack_from('<qQ',b,off)
    if tag==1:needed.append(name(value))
 return {'exports':exports,'imports':imports,'weak':weak,'needed':needed}
files={p.name:p for p in sdk.glob('*.so')};files.update({p.name:p for p in native.glob('*.so')});memo={}
def get(n):
 if n not in memo:memo[n]=read(files[n])
 return memo[n]
records=[]
for p in native.glob('*.so'):
 closure=set();pending=[p.name]
 while pending:
  n=pending.pop()
  if n in closure:continue
  closure.add(n);pending.extend(get(n)['needed'])
 exports=set().union(*(get(n)['exports'] for n in closure));info=get(p.name);missing=sorted(info['imports']-exports)
 records.append({'library':p.name,'needed_closure':sorted(closure),'strong_undefined_count':len(info['imports']),'weak_undefined_count':len(info['weak']),'unresolved_strong_symbols':missing});assert not missing,(p.name,missing)
report={'method':'Parse ELF64 dynamic symbol/string/needed sections; resolve each library against only its transitive DT_NEEDED graph from three bundled libraries and real SDK stubs','device_execution':False,'all_strong_imports_resolved':True,'libraries':records}
(root/'tooling/native-symbols-0.1.9.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report,indent=2))
