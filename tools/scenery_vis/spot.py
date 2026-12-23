import subprocess,sys,os,concurrent.futures as F
E=dict(os.environ,HP2_TESTCAM='1',HP2_OCCLUSION_LITE='1',HP2_OCCLUSION_NOVERIFY='1')
def one(t):
    subprocess.run([sys.executable,'run.py',t,'110','3','p'+t],env=E,capture_output=True)
    subprocess.run([sys.executable,'pack.py',f'run_p{t}/census.txt'],capture_output=True);os.remove(f'run_p{t}/census.txt')
    return t+' '+subprocess.run([sys.executable,'lists.py',f'bake/{t}.bin','--test',f'run_p{t}/census.npz'],capture_output=True,text=True).stdout
with F.ThreadPoolExecutor(1) as ex:
    for r in ex.map(one,sys.argv[1:]):print(r,flush=True)
