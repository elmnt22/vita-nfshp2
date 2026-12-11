# Part 5: leftovers.
import sys,os
exec(open(os.path.join(os.path.dirname(os.path.abspath(sys.argv[0])),'common.py')).read())
rep('extern "C" std::uint32_t vsync_interval; // vitaGL: vblanks waited per swap (0 = no vsync)\n','')
rep('int ecstasyGxmDirect=1; // Vita gxm_off.txt: every draw through vitaGL','int ecstasyGxmDirect=1; // Vita gxm_off.txt: (GXM build) only arms the per-draw slow probe')
rep('int ecstasyGxmParity=0; // Vita gxm_parity.txt: shot frames drawn twice (vitaGL shot +100000000, then direct)','int ecstasyGxmParity=0; // Vita gxm_parity.txt (vitaGL build only)')
save()
