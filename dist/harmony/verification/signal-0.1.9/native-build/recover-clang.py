import urllib.request,concurrent.futures,pathlib,hashlib,json,subprocess
root=pathlib.Path('/workspace/scratch/2bcebaed64a4/tooling'); dl=root/'downloads'; target=root/'clang19'
names=['clang-19','libclang-common-19-dev','libclang-cpp19','libclang-rt-19-dev','llvm-19-linker-tools']
def one(name):
 filename=name+'_19.1.7-3+b1_amd64.deb';p=dl/filename;u='https://deb.debian.org/debian/pool/main/l/llvm-toolchain-19/'+filename
 b=urllib.request.urlopen(u,timeout=30).read();p.write_bytes(b);h=hashlib.sha256(b).hexdigest();print(filename,len(b),h,flush=True)
 return {'url':u,'filename':filename,'bytes':len(b),'sha256':h}
with concurrent.futures.ThreadPoolExecutor(5) as ex: records=list(ex.map(one,names))
target.mkdir(exist_ok=True)
for r in records:subprocess.run(['dpkg-deb','-x',str(dl/r['filename']),str(target)],check=True)
(root/'clang-downloads.json').write_text(json.dumps(records,indent=2))
