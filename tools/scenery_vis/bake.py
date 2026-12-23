"""bake.py <track> [limit] [size]: bake one track's visibility on PC -> bake/<track>.bin"""
import os,subprocess,sys,time,shutil
S=os.path.dirname(os.path.abspath(__file__));track=sys.argv[1];limit=sys.argv[2] if len(sys.argv)>2 else '30000'
size=sys.argv[3] if len(sys.argv)>3 else '960'
run=os.path.join(S,'bk_'+track);os.makedirs(os.path.join(run,'Saves'),exist_ok=True);os.makedirs(os.path.join(S,'bake'),exist_ok=True)
for f in ('NFSHP2.exe','SDL2.dll'):shutil.copy2(os.path.join(S,'bw',f),run)
N=os.environ['HP2_NATIVE']  # folder holding data_pal/ZZDATA.BIN and build-win/Saves
for f in ('NFSHP2_pc.ini','config.ini','profile.json','geometry_prewarm2.txt','texture_prewarm.txt'):
    p=os.path.join(N,'build-win','Saves',f)
    if os.path.exists(p):shutil.copy2(p,os.path.join(run,'Saves'))
out=os.path.join(run,'bake.tmp')
env=dict(os.environ,HP2_DEMO_BENCH=track,HP2_AUTOPAD='90 10 100000',HP2_CACHED_SCENERY='1',HP2_SCENE_JOBS_SERIAL='1',HP2_ASYNC_MIRROR='0',
    HP2_OCCLUSION_CENSUS='1',HP2_OCCLUSION_LITE='1',HP2_OCCLUSION_NOVERIFY='1',HP2_SCENERY_BAKE=out,HP2_BAKE_LIMIT=limit)
t=time.time()
with open(os.path.join(run,'err.txt'),'w') as err:
    p=subprocess.Popen([os.path.join(run,'NFSHP2.exe'),'--zzdata',os.path.join(N,'data_pal','ZZDATA.BIN'),'--no-configurator',
        '--windowed','--skip-movies','--no-vsync','--width',size,'--height',size],cwd=run,env=env,stderr=err,stdout=subprocess.DEVNULL)
    try:p.wait(timeout=float(os.environ.get('BAKE_TIMEOUT','1500')))
    except subprocess.TimeoutExpired:p.kill();p.wait()
print(''.join(l for l in open(os.path.join(run,'err.txt'),errors='replace') if 'BAKE' in l)[-600:],'exit',p.returncode,'secs',round(time.time()-t))
if 'BAKE done' in open(os.path.join(run,'err.txt'),errors='replace').read():os.replace(out,os.path.join(S,'bake',track+'.bin'))
