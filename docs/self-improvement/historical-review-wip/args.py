import json,sys
# args.py <dir> <lo> <hi> -> workflow args
d,lo,hi=sys.argv[1],int(sys.argv[2]),int(sys.argv[3]); k=d[1]
i=json.load(open(f'build/hist33/chunks/{d}/index.json'))
print(json.dumps({'width':6,'chunks':[{'id':x['id'],'dir':d,'kind':k,'bytes':x['bytes']} for x in i if lo<=int(x['id'][-3:])<=hi]}))
