import json,os,re,collections,subprocess
W='build/hist33'; d=W+'/cr'
merged={p['n']:p for p in json.load(open(W+'/merged.json')) if p['base']=='develop'}
alive={int(k):v for k,v in json.load(open(W+'/alive.json')).items()}
def git(*a): 
    r=subprocess.run(['git',*a],capture_output=True,text=True); return r.stdout if r.returncode==0 else None
have=set()
def known(s): return git('cat-file','-e',s+'^{commit}') is not None
out={}
for n,p in merged.items():
    j=json.load(open(f'{d}/{n}.json')); ev=[]; notes=set()
    for r in j['reviews']:
        if 'coderabbit' not in (r['u'] or ''): continue
        b=r['body']
        real = r['state'] in('APPROVED','CHANGES_REQUESTED') or 'ctionable comments' in b or 'Reviewing files that changed' in b or 'Nitpick' in b or 'Outside diff' in b
        if real and r['c']: ev.append((r['at'],r['c'],'review'))
        elif real: notes.add('review-no-commit')
    for c in j['comments']:
        if 'coderabbit' not in (c['u'] or ''): continue
        b=c['body']
        if 'summarize by coderabbit' in b:
            blocked=False
            for pat,t in (('rate limited by coderabbit','rate-limited'),('skip review by coderabbit','skipped'),('failure by coderabbit','failed'),('review in progress by coderabbit','in-progress'),('review paused by coderabbit','paused')):
                if pat in b:
                    notes.add(t); 
                    if t!='paused': blocked=True
            if 'fewer than 10 stars' in b: notes.add('no-auto(stars)')
            if 'Draft detected' in b: notes.add('draft')
            if 'Too many files' in b: notes.add('too-many-files')
            if 'No files' in b and 'review' in b: notes.add('no-files')
            m=re.findall(r'between\s+`?([0-9a-f]{7,40})`?\s+and\s+`?([0-9a-f]{7,40})`?',b)
            if not blocked and m: ev.append((c['up'],m[-1][1],'summary'))
            elif blocked and '## Walkthrough' in b: notes.add('walkthrough-present')
            if m and blocked: notes.add('range-in-banner')
    res='NONE'; last=None; delta=None
    if ev:
        ev.sort(); 
        shas=[e[1] for e in ev]
        if any(p['head'].startswith(s) or s.startswith(p['head']) for s in shas) : res='FULL'; last=p['head']
        else:
            last=shas[-1]; res='PARTIAL'
    out[n]={'res':res,'last':last,'head':p['head'],'notes':sorted(notes),'labels':[l for l in p['labels'] if 'oob' in l or l.startswith('cr-')],'ev':ev}
# for PARTIAL: what was pushed after the last reviewed commit, excluding base merges
for n,o in out.items():
    if o['res']!='PARTIAL': continue
    if not known(o['last']) : o['delta']='reviewed-commit-gone'; continue
    if git('merge-base','--is-ancestor',o['last'],o['head']) is None: o['delta']='rewritten'; continue
    cs=[c for c in (git('rev-list','--no-merges',f"{o['last']}..{o['head']}",'^'+'bd670e9^{/.}'[:0] or f"{o['last']}..{o['head']}") or '').split()]
    # own commits only: first-parent, non-merge
    cs=(git('rev-list','--first-parent','--no-merges',f"{o['last']}..{o['head']}") or '').split()
    files=set()
    for c in cs: files|=set((git('diff-tree','--no-commit-id','--name-only','-r',c) or '').split('\n'))-{''}
    o['delta']='merges-only' if not cs else 'commits'; o['ncommits']=len(cs); o['dfiles']=sorted(files)
    if not cs: o['res']='FULL'; o['notes'].append('base-merges-after')
json.dump(out,open(W+'/cr_class.json','w'),indent=0)
c=collections.Counter((o['res'],o.get('delta')) for o in out.values()); print(c)
lab=collections.Counter(o['res'] for o in out.values() if 'cr-out-of-band' in o['labels']); print('labelled',lab)
print('NONE notes',collections.Counter(tuple(o['notes']) for o in out.values() if o['res']=='NONE').most_common(20))
print('no label & not FULL', sum(1 for o in out.values() if o['res']!='FULL' and 'cr-out-of-band' not in o['labels']))
