import json,subprocess,csv,collections,re
W='build/hist33'; D='docs/self-improvement/historical-review-wip'
src=open(W+'/alive.py').read(); ns={}
exec(src[src.index('def cls'):src.index('t=collections')],ns); cls=ns['cls']
merged=[p for p in json.load(open(W+'/merged.json')) if p['base']=='develop']
alive={int(k):v for k,v in json.load(open(W+'/alive.json')).items()}
cr={int(k):v for k,v in json.load(open(W+'/cr_class.json')).items()}
s2p=json.load(open(W+'/sha2pr.json')); BASE=open(W+'/BASE').read().strip()
added=collections.Counter(); cur=None
o=subprocess.run(['git','log','--numstat','-M','--format=@%H',BASE],capture_output=True,text=True).stdout
for l in o.split('\n'):
    if l.startswith('@'): cur=s2p.get(l[1:])
    elif cur and '\t' in l:
        a=l.split('\t')[0]
        if a.isdigit(): added[cur]+=int(a)
K=['product','tests','docs','tooling','data','other']
with open(D+'/pr-lines.csv','w',newline='') as f:
    w=csv.writer(f,lineterminator='\n'); w.writerow(['pr','merged','title','lines_added','lines_alive']+['alive_'+k for k in K]+['coderabbit','cr_out_of_band_label'])
    for p in sorted(merged,key=lambda p:p['n']):
        c=collections.Counter()
        for fn,l in alive.get(p['n'],{}).items(): c[cls(fn)]+=len(l)
        w.writerow([p['n'],p['merged'][:10],p['t'],added[p['n']],sum(c.values())]+[c[k] for k in K]+[cr[p['n']]['res'].lower(),int('cr-out-of-band' in p['labels'])])
print(sum(added.values()), sum(sum(len(l) for l in a.values()) for a in alive.values()))
