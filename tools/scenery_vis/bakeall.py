"""bakeall.py track...: two bakes at a time; writes lists/<signature>.bin, scores any run_p<track> recording."""
import subprocess,sys,os,concurrent.futures as F,struct
os.makedirs('lists_out',exist_ok=True)
def one(t):
    if not os.path.exists(f'bake/{t}.full'):
        o=subprocess.run([sys.executable,'bake.py',t,'30000'],capture_output=True,text=True,env=dict(os.environ,BAKE_TIMEOUT='2400')).stdout.strip().splitlines()
        if not o or not o[-1].strip().startswith('exit 0'):return f'{t} BAKE FAILED {o[-2:]}'
        open(f'bake/{t}.full','w').close()
    sig=struct.unpack('<2I',open(f'bake/{t}.bin','rb').read(8))[1]
    a=[sys.executable,'lists.py',f'bake/{t}.bin','--write',f'lists_out/{sig:08x}.bin']
    if os.path.exists(f'run_p{t}/census.npz'):a+=['--test',f'run_p{t}/census.npz']
    p=subprocess.run(a,capture_output=True,text=True)
    if p.returncode==0:os.remove(f'bake/{t}.bin') if os.path.getsize(f'bake/{t}.bin')>1<<20 and '--drop' in sys.argv else None
    return f'{t} {sig:08x}\n'+(p.stdout if p.returncode==0 else p.stderr[-400:])
with F.ThreadPoolExecutor(2) as ex:
    for r in ex.map(one,[a for a in sys.argv[1:] if a[0]!='-']):print(r,flush=True)
