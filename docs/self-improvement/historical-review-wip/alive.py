import json,subprocess,collections
W='build/hist33'; BASE=open(W+'/BASE').read().strip()
bl=json.load(open(W+'/blame.json'))
merged=[p for p in json.load(open(W+'/merged.json')) if p['base']=='develop']
log=subprocess.run(['git','log','--format=%H %P','%s'[0:0] or '--topo-order',BASE],capture_output=True,text=True).stdout.split('\n')
par={l.split()[0]:l.split()[1:] for l in log if l}
sha2pr={}
for p in merged:
    s=p['sha']
    if s not in par: continue
    if len(par[s])>1:
        c=subprocess.run(['git','rev-list',f'{s}^1..{s}'],capture_output=True,text=True).stdout.split()
        for x in c: sha2pr.setdefault(x,p['n'])
    else: sha2pr[s]=p['n']
alive=collections.defaultdict(lambda: collections.defaultdict(list)); un=collections.Counter()
for f,l in bl.items():
    if not l: continue
    for i,s in enumerate(l,1):
        n=sha2pr.get(s)
        if n: alive[n][f].append(i)
        else: un[s]+=1
json.dump(alive,open(W+'/alive.json','w')); json.dump(sha2pr,open(W+'/sha2pr.json','w'))
print('prs with alive',len(alive),'unattributed lines',sum(un.values()),'commits',len(un))
for s,c in un.most_common(12): print(c,subprocess.run(['git','log','-1','--format=%h %ad %s','--date=short',s],capture_output=True,text=True).stdout.strip())
def cls(f):
    if f.startswith('docs/self-improvement/merge-snapshots') or f.endswith('_plan-locks.generated.md') or f.endswith(('.svg','.lock','.snap')) or 'ThirdParty/' in f or (f.startswith('tests/golden') and not f.endswith('README.md')) or f.endswith('.jsonl') or ('baseline' in f and not f.endswith(('.sh','.py','.cpp','.h')) and '/categories/' not in f): return 'data'
    if f.startswith('Source/') and f.endswith(('.cpp','.h','.hpp','.lua','.inl','.mm','.cs')): return 'product'
    if f.startswith(('tests/',)): return 'tests'
    if f.endswith('.md'): return 'docs'
    if f.startswith(('.github/','scripts/','agents/','cmake/','tools/')) or f.endswith(('CMakeLists.txt','.cmake','.sh','.py','.ps1','.yml')): return 'tooling'
    return 'other'
t=collections.Counter()
for n in alive:
    for f,l in alive[n].items(): t[cls(f)]+=len(l)
print(t)
A=[p['n'] for p in merged if p['n']>2676]+[2585,2635,2648,2656,2662,2663,2665,2667]
ta=collections.Counter()
for n in A:
    for f,l in alive.get(n,{}).items(): ta[cls(f)]+=len(l)
print('A',len(A),ta)
