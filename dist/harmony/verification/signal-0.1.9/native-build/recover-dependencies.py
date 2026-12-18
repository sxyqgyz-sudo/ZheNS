from pathlib import Path
import json,urllib.request,urllib.parse,hashlib,concurrent.futures,time,subprocess,shutil
root=Path('/workspace/scratch/2bcebaed64a4');repo=root/'ScarletNX';tools=root/'tooling';dl=tools/'downloads/dependencies';dl.mkdir(parents=True,exist_ok=True)
data=json.loads((repo/'cpmfile.json').read_text())
keys='lz4 yyjson cgltf xxhash rnnoise enet zstd openssl curl cacert vulkan-headers volk ffmpeg dav1d noto-sans-jp-subset noto-sans-sc-subset noto-sans-tc-subset noto-sans-kr-subset yuzu-oss-extension fidelityfx-fsr2 smaa-shader smaa-area-tex smaa-search-tex renderdoc_app sdl3-ohos libdeflate miniz unifont plutovg lunasvg glslang-tools-linux-x86_64 spirv-tools spirv-headers'.split()
singles=set('cacert noto-sans-jp-subset noto-sans-sc-subset noto-sans-tc-subset noto-sans-kr-subset yuzu-oss-extension smaa-shader smaa-area-tex smaa-search-tex renderdoc_app unifont'.split())
def one(key):
 e=data[key];ver=e['version'].replace('%NUMERIC_VERSION%',e.get('numeric_version',''));artifact=e.get('artifact','').replace('%NUMERIC_VERSION%',e.get('numeric_version','')).replace('%VERSION%',ver)
 u=e.get('url') or ('https://'+e.get('git_host','github.com')+'/'+e['repo']+('/releases/download/'+ver+'/'+artifact if artifact else '/archive/'+ver+'.tar.gz'))
 folder=dl/key;folder.mkdir(exist_ok=True);p=folder/u.rsplit('/',1)[-1]
 rec={'key':key,'url':u,'path':str(p),'version':ver,'expected_sha512':e['hash']}
 try:
  if p.exists() and hashlib.sha512(p.read_bytes()).hexdigest()==e['hash']: b=p.read_bytes()
  else:
   b=None
   for attempt in range(3):
    try:
     with urllib.request.urlopen(u,timeout=30) as r:b=r.read()
     break
    except Exception:
     if attempt==2:raise
   assert hashlib.sha512(b).hexdigest()==e['hash'],('SHA512 mismatch',hashlib.sha512(b).hexdigest())
   p.write_bytes(b)
  rec.update({'bytes':len(b),'sha512':hashlib.sha512(b).hexdigest(),'status':'verified'})
  print('verified',key,len(b),flush=True)
 except Exception as exc:rec.update({'status':'failed','error':str(exc)});print('FAILED',key,str(exc),flush=True)
 return rec
with concurrent.futures.ThreadPoolExecutor(6) as ex:records=list(ex.map(one,keys))
(tools/'dependency-downloads.json').write_text(json.dumps(records,indent=2))
cmake=str(tools/'pylibs/cmake/data/bin/cmake')
for rec in records:
 if rec['status']!='verified':continue
 e=data[rec['key']];name=e.get('package',rec['key']).lower();version=rec['version'];patches=[repo/'.patch'/rec['key']/p for p in e.get('patches',[])];patch_key=hashlib.sha512(''.join(p.read_text() for p in patches).encode()).hexdigest() if patches else 'none';dest=repo/'.cache/cpm'/name/(version+('-'+patch_key[:10] if patches else ''))
 if rec['key'] in singles:
  dest.mkdir(parents=True,exist_ok=True);shutil.copy2(rec['path'],dest/Path(rec['path']).name)
 else:
  code='set(CPMUTIL_ROOT "'+str(repo)+'")\nlist(APPEND CMAKE_MODULE_PATH "'+str(repo/'cmake/cpmutil')+'")\ninclude("'+str(repo/'cmake/cpmutil/CPMUtil.cmake')+'")\nfetch_package(URL "file://'+rec['path']+'" HASH "'+e['hash']+'" PATH "'+str(dest)+'" PATCHES "'+';'.join(str(p) for p in patches)+'")\n'
  script=tools/'cache-restore.cmake';script.write_text(code)
  subprocess.run([cmake,'-P',str(script)],check=True,cwd=repo)
 rec['cache_path']=str(dest)
(tools/'dependency-downloads.json').write_text(json.dumps(records,indent=2))
print('completed',sum(r['status']=='verified' for r in records),'of',len(records),flush=True)
