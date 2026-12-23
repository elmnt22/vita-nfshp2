"""run.py <track> <seconds> <interval>: demo bench with the census in its own run folder."""
import os,subprocess,sys,time,shutil
S=os.path.dirname(os.path.abspath(__file__)); track,secs,interval=sys.argv[1],float(sys.argv[2]),sys.argv[3]
tag=sys.argv[4] if len(sys.argv)>4 else track
run=os.path.join(S,'run_'+tag); os.makedirs(os.path.join(run,'Saves'),exist_ok=True)
for f in ('NFSHP2.exe','SDL2.dll'): shutil.copy2(os.path.join(S,'bw',f),run)
N=os.environ['HP2_NATIVE']  # folder holding data_pal/ZZDATA.BIN and build-win/Saves
for f in ('NFSHP2_pc.ini','config.ini','profile.json','geometry_prewarm2.txt','texture_prewarm.txt'):
    p=os.path.join(N,'build-win','Saves',f)
    if os.path.exists(p): shutil.copy2(p,os.path.join(run,'Saves'))
out=os.path.join(run,'census.txt')
env=dict(os.environ,HP2_DEMO_BENCH=track,HP2_AUTOPAD='90 10 100000',HP2_CACHED_SCENERY='1',HP2_SCENE_JOBS_SERIAL='1',
    HP2_ASYNC_MIRROR='0',HP2_OCCLUSION_CENSUS=interval,HP2_OCCLUSION_FILE=out,HP2_OCCLUSION_DUMP=os.path.join(run,'img'))
p=subprocess.Popen([os.path.join(run,'NFSHP2.exe'),'--zzdata',os.path.join(N,'data_pal','ZZDATA.BIN'),'--no-configurator',
    '--windowed','--skip-movies','--no-vsync','--width','960','--height','544'],cwd=run,env=env)
end=time.time()+secs
while time.time()<end and p.poll() is None: time.sleep(.5)
early=p.poll()
if early is None: p.terminate(); p.wait()
frames=sum(l[0]=='F' for l in open(out)) if os.path.exists(out) else 0
print('track',track,'exit','ran full time' if early is None else early,'census frames',frames)

