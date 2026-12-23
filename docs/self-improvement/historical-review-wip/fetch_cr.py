# fetch reviews + issue comments for every merged PR (REST), cached per PR
import json,subprocess,os,sys
from concurrent.futures import ThreadPoolExecutor
W='build/hist33'; d=W+'/cr'; os.makedirs(d,exist_ok=True)
prs=[p['n'] for p in json.load(open(W+'/merged.json')) if p['base']=='develop']
def api(path):
    out=[];page=1
    while True:
        for a in range(4):
            r=subprocess.run(['gh','api',f'{path}{"&" if "?" in path else "?"}per_page=100&page={page}'],capture_output=True,text=True)
            if r.returncode==0: break
        if r.returncode: raise RuntimeError(r.stderr[:200])
        j=json.loads(r.stdout); out+=j
        if len(j)<100: return out
        page+=1
def one(n):
    f=f'{d}/{n}.json'
    if os.path.exists(f): return
    try:
        b='repos/alexandrosk0/smatchet'
        rv=[{'u':r['user']['login'] if r['user'] else None,'state':r['state'],'c':r['commit_id'],'at':r.get('submitted_at'),'body':r['body'] or ''} for r in api(f'{b}/pulls/{n}/reviews')]
        ic=[{'u':c['user']['login'] if c['user'] else None,'at':c['created_at'],'up':c['updated_at'],'body':c['body'] or ''} for c in api(f'{b}/issues/{n}/comments')]
        json.dump({'reviews':rv,'comments':ic},open(f,'w'))
    except Exception as e: print(n,e,file=sys.stderr)
with ThreadPoolExecutor(12) as ex: list(ex.map(one,prs))
print(len(os.listdir(d)),'of',len(prs))
