# for PARTIAL PRs: which surviving lines were pushed after CodeRabbit's last review
import json,subprocess,difflib,sys,collections
from concurrent.futures import ThreadPoolExecutor
W='build/hist33'; BASE=open(W+'/BASE').read().strip()
cl={int(k):v for k,v in json.load(open(W+'/cr_class.json')).items()}
alive={int(k):v for k,v in json.load(open(W+'/alive.json')).items()}
s2p=json.load(open(W+'/sha2pr.json')); merged={p['n']:p for p in json.load(open(W+'/merged.json'))}
def git(*a): return subprocess.run(['git',*a],capture_output=True)
par=[n for n,o in cl.items() if o['res']=='PARTIAL' and alive.get(n)]
files=sorted({f for n in par for f in alive[n]})
def orig(f):
    out={};sha=None;fn={}
    for l in git('blame','--line-porcelain','--root',BASE,'--',f).stdout.split(b'\n'):
        if l[:1]==b'\t': continue
        p=l.split(b' ')
        if len(p[0])==40 and len(p)>=3 and p[1].isdigit(): sha=p[0].decode(); ol=int(p[1]); fl=int(p[2]); out[fl]=[sha,ol,None]
        elif p[0]==b'filename': out[fl][2]=l[9:].decode()
    return f,out
with ThreadPoolExecutor(4) as ex: O=dict(ex.map(orig,files))
def one(n):
    o=cl[n]; res={}
    if o.get('delta')!='commits': return n,None
    for f,ls in alive[n].items():
        keep=[]; by=collections.defaultdict(list)
        for x in ls:
            s,ol,fn=O[f][x]; by[(s,fn)].append((x,ol))
        for (s,fn),v in by.items():
            a=git('show',f'{s}:{fn}').stdout; r=git('show',f"{o['head']}:{fn}")
            if r.returncode: keep+=[x for x,_ in v]; continue
            b=r.stdout
            if a==b: mp=None
            else:
                mp={}
                for t in difflib.SequenceMatcher(None,a.split(b'\n'),b.split(b'\n'),autojunk=False).get_matching_blocks():
                    for k in range(t.size): mp[t.a+k+1]=t.b+k+1
            bl=git('blame','-s','-l',f"{o['last']}..{o['head']}",'--',fn).stdout.split(b'\n')
            for x,ol in v:
                h=ol if mp is None else mp.get(ol)
                if h is None or h>len(bl) or not bl[h-1].startswith(b'^'): keep.append(x)
        if keep: res[f]=sorted(keep)
    return n,res
with ThreadPoolExecutor(4) as ex: R=dict(ex.map(one,par))
json.dump({k:(v if v is not None else alive[k]) for k,v in R.items()},open(W+'/partial_delta.json','w'))
print(len(par),'partials; alive',sum(len(l) for n in par for l in alive[n].values()),'-> unreviewed',sum(len(l) for v in R.values() if v for l in v.values()),'+ all of',[n for n,v in R.items() if v is None])
