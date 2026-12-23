"""release_checksums.py <NFSHP2.vpk> [out]: SHA-256 list for a release (default SHA256SUMS.txt beside the VPK).
Covers the VPK and the eboot.bin inside it, so an installed copy can be checked too."""
import hashlib,os,sys,zipfile
vpk=sys.argv[1];out=sys.argv[2] if len(sys.argv)>2 else os.path.join(os.path.dirname(os.path.abspath(vpk)),'SHA256SUMS.txt')
with zipfile.ZipFile(vpk) as z:
    assert z.testzip() is None,'damaged VPK';eboot=z.read('eboot.bin')
with open(vpk,'rb') as f:data=f.read()
text=f'{hashlib.sha256(data).hexdigest()}  {os.path.basename(vpk)}\n{hashlib.sha256(eboot).hexdigest()}  eboot.bin\n'
with open(out,'w',newline='\n') as f:f.write(text)
print(text,end='')
