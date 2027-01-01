import sys,subprocess
# Line-wise three-way merge of diff3 conflict hunks with equal line counts; anything else is left alone.
p=sys.argv[1]
subprocess.check_call(['git','checkout','--conflict=diff3','--',p])
L=open(p,encoding='utf-8').read().split('\n');o=[];i=0;bad=0
while i<len(L):
    if not L[i].startswith('<<<<<<< '): o.append(L[i]);i+=1;continue
    j=i+1;a=[];b=[];c=[]
    while not L[j].startswith('||||||| '):a.append(L[j]);j+=1
    j+=1
    while L[j]!='=======':b.append(L[j]);j+=1
    j+=1
    while not L[j].startswith('>>>>>>> '):c.append(L[j]);j+=1
    if len(a)==len(b)==len(c) and all(x==y or y==z or x==z for x,y,z in zip(a,b,c)):
        o+= [z if x==y else x for x,y,z in zip(a,b,c)]
    else: o+=L[i:j+1];bad+=1
    i=j+1
open(p,'w',encoding='utf-8').write('\n'.join(o));print(p,'unresolved',bad);sys.exit(bad>0)
