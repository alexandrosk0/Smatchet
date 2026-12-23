import subprocess,json,os,sys
from concurrent.futures import ThreadPoolExecutor
W='build/hist33'; BASE=open(W+'/BASE').read().strip(); d=W+'/blame'; os.makedirs(d,exist_ok=True)
ents=subprocess.run(['git','ls-tree','-r','-z',BASE],capture_output=True).stdout.split(b'\0')
files=[]
for e in ents:
    if not e: continue
    meta,p=e.split(b'\t',1); mode,typ,sha=meta.split()
    if mode in(b'160000',b'120000'): continue
    files.append((p.decode(),sha.decode()))
def one(a):
    p,b=a; o=f'{d}/{b}_{abs(hash(p))%10**8}.json'
    raw=subprocess.run(['git','cat-file','blob',b],capture_output=True).stdout
    if b'\0' in raw[:8000]: return (p,None)
    r=subprocess.run(['git','blame','-s','-l','--root',BASE,'--',p],capture_output=True)
    shas=[l.split(b' ',1)[0].decode().lstrip('^') for l in r.stdout.split(b'\n') if l]
    return (p,shas)
with ThreadPoolExecutor(4) as ex: res=dict(ex.map(one,files))
json.dump(res,open(W+'/blame.json','w'))
print(len(res), sum(1 for v in res.values() if v is None), sum(len(v) for v in res.values() if v))
