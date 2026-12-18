import urllib.request,json,hashlib,concurrent.futures,time,pathlib
root=pathlib.Path('/workspace/scratch/2bcebaed64a4/tooling/downloads')
meta=json.load(urllib.request.urlopen('https://api.github.com/repos/openharmony-rs/ohos-sdk/releases/tags/v7.0',timeout=30))
assets=[a for a in meta['assets'] if a['name'].startswith('ohos-sdk-windows_linux-public.tar.gz')]
(root/'sdk-release.json').write_text(json.dumps({k:meta[k] for k in ['tag_name','html_url','published_at','body']} | {'assets':[{k:a.get(k) for k in ['name','size','digest','browser_download_url']} for a in assets]},indent=2))
def download(a):
 p=root/a['name'];h=hashlib.sha256();total=0;t=time.time()
 with urllib.request.urlopen(a['browser_download_url'],timeout=60) as r,p.open('wb') as f:
  while b:=r.read(8*1024*1024):
   f.write(b);h.update(b);total+=len(b)
   if total%(256*1024*1024)==0: print(a['name'],total,'bytes',round(time.time()-t,1),'sec',flush=True)
 digest=h.hexdigest(); assert total==a['size'],(a['name'],total,a['size'])
 assert 'sha256:'+digest==a['digest'],(a['name'],digest,a['digest'])
 print('verified',a['name'],total,digest,flush=True)
 return p
with concurrent.futures.ThreadPoolExecutor(3) as ex:parts=list(ex.map(download,assets))
archive=root/'ohos-sdk-windows_linux-public.tar.gz'
h=hashlib.sha256()
with archive.open('wb') as f:
 for p in sorted(parts):
  if p.name.endswith('.sha256'):continue
  with p.open('rb') as q:
   while b:=q.read(8*1024*1024):f.write(b);h.update(b)
expected=(root/'ohos-sdk-windows_linux-public.tar.gz.sha256').read_text().strip()
assert h.hexdigest()==expected,(h.hexdigest(),expected)
print('complete archive verified',archive.stat().st_size,h.hexdigest(),flush=True)
for p in parts:
 if not p.name.endswith('.sha256'):p.unlink()
