# build review chunks: surviving lines grouped by file, each tagged with its PR
import json,os,sys,re,collections,subprocess
sys.path.insert(0,'build/hist33'); from scope import *
BASE=open(W+'/BASE').read().strip()
pulls={}
for i in range(1,60):
    p=f'{W}/raw/pulls-{i}.json'
    if os.path.exists(p):
        for x in json.load(open(p)): pulls[x['number']]=x
LEAF=[('Tracker','Source/Core/src/Tracker/AGENTS.md'),('Commands','Source/Core/src/Commands/AGENTS.md'),('Persistence','Source/Core/src/Persistence/AGENTS.md'),('Sync','Source/Core/src/Sync/AGENTS.md'),('Ui','Source/Core/src/Ui/AGENTS.md'),('Mcp','Source/Plugins/Mcp/AGENTS.md'),('Whisper','Source/Plugins/Whisper/AGENTS.md')]
def leaf(f): return [p for k,p in LEAF if f'/{k}/' in f]
def stem(f):
    b=os.path.basename(f).split('.')[0]; return re.sub(r'(Pure|_[A-Za-z]+)$','',b).lower()
cache={}
def text(f):
    if f not in cache: cache[f]=subprocess.run(['git','show',f'{BASE}:{f}'],capture_output=True).stdout.decode('utf-8','replace').split('\n')
    return cache[f]
CTX=3
def segs(f,own):  # own: line->pr ; ranges merged when gaps <= 2*CTX
    ns=sorted(own); out=[]; s=p=ns[0]
    for n in ns[1:]:
        if n-p<=2*CTX+1: p=n
        else: out.append((s,p)); s=p=n
    out.append((s,p)); return out
def render(f,own,a,b,lo,hi):
    t=text(f); L=[f'@@ {f} lines {max(1,a-CTX)}-{min(len(t),b+CTX)} @@']
    for i in range(max(1,a-CTX),min(len(t),b+CTX)+1):
        c=t[i-1][:1500]
        L.append(f'{i:>5} #{own[i]:<4}|{c}' if i in own and lo<=i<=hi else f'{i:>5} ~    |{c}')
    return '\n'.join(L)+'\n'
def build(name,sel,areas,maxl,maxb,out):
    fl=collections.defaultdict(dict)
    for n in cl:
        for f,l in sel(n).items():
            if area(f) in areas:
                for x in l: fl[f][x]=n
    order=sorted(fl,key=lambda f:(area(f),stem(f),f))
    chunks=[];cur=[];cl_=0;cb=0;ca=None
    def flush():
        nonlocal cur,cl_,cb
        if cur: chunks.append((ca,cur)); cur=[];cl_=0;cb=0
    for f in order:
        own=fl[f]; pieces=[]
        for a,b in segs(f,own):
            s=a
            while s<=b:
                e=b
                if e-s+1>maxl or sum(len(text(f)[i-1])+12 for i in range(s,e+1))>maxb:
                    e=s;n=0
                    while e<b and e-s+1<maxl and n<maxb: n+=len(text(f)[e-1])+12; e+=1
                    # prefer to cut at a top-level blank line
                    for k in range(e,max(s+maxl//2,s),-1):
                        if text(f)[k-1].strip() in('','}'): e=k;break
                pieces.append((s,e)); s=e+1
        fsize=sum(sum(1 for i in range(a,b+1) if i in own) for a,b in pieces)
        if area(f)!=ca or (cl_ and cl_+fsize>maxl and cl_>maxl*0.45): flush()
        ca=area(f)
        for a,b in pieces:
            sub={i:own[i] for i in range(a,b+1) if i in own}
            if not sub: continue
            r=render(f,own,a,b,a,b)
            if cl_ and (cl_+len(sub)>maxl or cb+len(r)>maxb): flush()
            cur.append((f,sub,r)); cl_+=len(sub); cb+=len(r)
    flush()
    os.makedirs(out,exist_ok=True); idx=[]
    for i,(ar,parts) in enumerate(chunks,1):
        cid=f'{name}-{i:03d}'; prs=sorted({n for _,s,_ in parts for n in s.values()}); files=list(dict.fromkeys(f for f,_,_ in parts))
        h=[f'# Review chunk {cid}  (area: {ar})',f'# Baseline: develop {BASE[:9]}. Lines tagged "#<PR>|" were written by that PR and are unchanged since: REVIEW THESE.','# Lines tagged "~" are context from other changes: do not report on them.','','## Rules for these files']
        lf=sorted({p for f in files for p in leaf(f)}); h+=[f'- {p}' for p in lf] or ['- see CONTEXT-MAP.md "Code without a leaf" for the governing doc']
        h+=['','## The PRs (number, merge date, title, stated intent)']
        for n in prs:
            p=pulls[n]; b=re.sub(r'<!--.*?-->','',p['body'] or '',flags=re.S); b=re.sub(r'\n\s*\n+','\n',b).strip(); b=re.split(r'\n#+ *(?:Test plan|Testing|Verification|Pre-flight)|Generated with|adversarial-code-review:',b)[0]
            lim=1500 if len(prs)<=12 else 500 if len(prs)<=40 else 160
            h+=[f'### #{n} {p["merged_at"][:10]} {p["title"]}',b[:lim]+(' […]' if len(b)>lim else ''),'']
        h+=['## Surviving lines','']
        open(f'{out}/{cid}.md','w').write('\n'.join(h)+'\n'.join(r for _,_,r in parts))
        idx.append({'id':cid,'area':ar,'lines':sum(len(s) for _,s,_ in parts),'files':files,'prs':prs,'bytes':os.path.getsize(f'{out}/{cid}.md')})
    json.dump(idx,open(f'{out}/index.json','w'),indent=0)
    print(name,len(idx),'chunks',sum(x['lines'] for x in idx),'lines; bytes max',max(x['bytes'] for x in idx)); return idx
P={'p1 tracker','p1b security/privacy/update','p2 sync/offline','p3 persistence','p3b config','p4 mcp','p4b lua','p4c commands','p5 whisper/ai','p6 core root','p6b standalone','p7 ui','p9 unreal'}
C=W+'/chunks'
if __name__=='__main__':
    a=lambda n: alive.get(n,{}) if n in A else {}
    b=lambda n: {} if n in A else unrev(n)
    for nm,s in [x for x in (('A',a),('B',b)) if x[0] in sys.argv[1:]]:
        for k,ar,ml,mb in (('p',P,900,60000),('g',{'tooling','other'},1100,65000),('t',{'tests'},2200,110000),('d',{'docs'},1500,90000)):
            idx=build(nm+k,s,ar,ml,mb,f'{C}/{nm}{k}')
            if k=='p': print('   ',collections.Counter(x['area'] for x in idx))
