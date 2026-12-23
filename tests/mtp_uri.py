import pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
for uri in ('mtp:/bogus/1/2/3','mtp:/0/1','mtp:/1/2/0','mtp:/1//2','mtp:/1/2/3/not-id'):
 r=subprocess.run([core,'scan',uri],capture_output=True,text=True,timeout=2)
 assert r.returncode!=0 and 'Invalid MTP' in r.stderr,(uri,r.stderr)
print('Malformed MTP locations rejected before device access')
