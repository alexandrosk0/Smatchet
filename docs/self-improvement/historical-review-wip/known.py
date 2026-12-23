import json,subprocess
from concurrent.futures import ThreadPoolExecutor
K='build/hist33/known/'; R='repos/alexandrosk0/smatchet'
def api(p): return json.loads(subprocess.run(['gh','api',p],capture_output=True,text=True,check=True).stdout)
iss=[i for i in api(f'{R}/issues?state=open&per_page=100') if 'pull_request' not in i]
open(K+'open-issues.md','w').write('\n\n'.join(f"## #{i['number']} {i['title']}\n{(i['body'] or '')[:2500]}" for i in iss))
prs=api(f'{R}/pulls?state=open&per_page=100')
def fs(p): return p,[f['filename'] for f in api(f"{R}/pulls/{p['number']}/files?per_page=100")]
with ThreadPoolExecutor(8) as ex: L=list(ex.map(fs,prs))
open(K+'open-prs.md','w').write('\n\n'.join(f"## #{p['number']} {p['title']}\nhead: refs/pull/{p['number']}/head\nfiles: {', '.join(f)}" for p,f in L))
print(len(iss),len(prs))
