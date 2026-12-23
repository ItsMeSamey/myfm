import pathlib, subprocess, tempfile, struct, time
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
def run(*args, ok=True):
    p=subprocess.run([core,*map(str,args)],capture_output=True)
    assert (p.returncode==0)==ok, p.stderr
    return p.stdout
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
    p=pathlib.Path(d)
    (p/'folder').mkdir()
    (p/'hello.txt').write_text('hello')
    (p/'.hidden').touch()
    (p/'link').symlink_to('hello.txt')
    b=run('scan',p)
    n,=struct.unpack_from('<I',b)
    assert n==4
    pool=b[4+n*32:]
    rows={}
    for i in range(n):
        size,mtime,off,length,flags,ident=struct.unpack_from('<QqIIII',b,4+i*32)
        rows[pool[off:off+length]]=(size,flags)
    assert rows[b'folder'][1]&1
    assert rows[b'hello.txt'][0]==5
    assert rows[b'link'][1]&2
    run('copy',p/'hello.txt',p/'copy')
    assert (p/'copy').read_text()=='hello'
    run('copy',p/'hello.txt',p/'copy',ok=False)
    run('rename',p/'copy',p/'hello.txt',ok=False)
    run('rename',p/'copy',p/'moved')
    assert (p/'moved').read_text()=='hello'
    run('copy',p/'folder',p/'folder'/'child',ok=False)
    run('mkdir',p/'new')
    assert (p/'new').is_dir()
    for i in range(10000): (p/f'file-{i:05}').touch()
    t=time.perf_counter(); b=run('scan',p); elapsed=time.perf_counter()-t
    print(f'10k directory: {elapsed*1000:.1f} ms, {len(b)} bytes')
print('Core integration tests passed')
