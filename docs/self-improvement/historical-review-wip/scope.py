import json,collections,re,os
W='build/hist33'
src=open(W+'/alive.py').read(); ns={}
exec(src[src.index('def cls'):src.index('t=collections')],ns); cls=ns['cls']
cl={int(k):v for k,v in json.load(open(W+'/cr_class.json')).items()}
alive={int(k):v for k,v in json.load(open(W+'/alive.json')).items()}
pd={int(k):v for k,v in json.load(open(W+'/partial_delta.json')).items()}
A=set(n for n in cl if n>2676)|{2585,2635,2648,2656,2662,2663,2665,2667}
def unrev(n):
    r=cl[n]['res']
    return alive.get(n,{}) if r=='NONE' else (pd.get(n) or {}) if r=='PARTIAL' else {}
def area(f):
    l=f.lower()
    if cls(f)!='product': return cls(f)
    if 'Unreal' in f: return 'p9 unreal'
    if re.search(r'credential|secret|privacy|redact|crypt|oauth|tokenstore|updateservice|appupdate|diagnostics|crash|sha256|urlsafety|url_?open|shellopen',l): return 'p1b security/privacy/update'
    if '/tracker/' in l or re.search(r'itracker|trackererror|jira|plane|github|httpclient',os.path.basename(l)) and '/ui/' not in l: return 'p1 tracker'
    if '/sync/' in l or re.search(r'offline|pending|connectivity|fieldedit|syncservice|audittrail|conflict',os.path.basename(l)) and '/ui/' not in l: return 'p2 sync/offline'
    if '/persistence/' in l or re.search(r'cache|sqlite|fileio|draft',os.path.basename(l)) and '/ui/' not in l: return 'p3 persistence'
    if '/config/' in l or 'config' in os.path.basename(l) and '/ui/' not in l: return 'p3b config'
    if '/mcp/' in l or 'mcp' in os.path.basename(l): return 'p4 mcp'
    if 'lua' in l: return 'p4b lua'
    if '/commands/' in l: return 'p4c commands'
    if '/whisper/' in l or 'ai' in re.split(r'[/_.]',l): return 'p5 whisper/ai'
    if '/ui/' in l: return 'p7 ui'
    if 'standalone' in l: return 'p6b standalone'
    return 'p6 core root'
if __name__=='__main__':
    for name,sel in (('A all',lambda n:n in A),('A unreviewed-by-CR',lambda n:n in A and cl[n]['res']!='FULL'),('B only (<=2676)',lambda n:n not in A and cl[n]['res']!='FULL')):
        c=collections.Counter();fs=collections.defaultdict(set)
        for n in cl:
            if not sel(n): continue
            for f,l in (alive.get(n,{}) if name=='A all' else unrev(n)).items(): c[area(f)]+=len(l); fs[area(f)].add(f)
        print(name,sum(sel(n) for n in cl),'prs'); 
        for k in sorted(c): print('   %-30s %6d lines %4d files'%(k,c[k],len(fs[k])))
    print(collections.Counter(cl[n]['res'] for n in A))
