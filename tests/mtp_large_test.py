"""Stream real data through host-emulated MTP at 4 GiB boundaries.
No full-file allocation; speed refers only to the local pipe/disk, not USB.
"""
import hashlib, os, struct, subprocess, tempfile, time
from mtp_test import Host, PipePair, MPS, BIN, STORAGE, OK, CMD, DATA, RESP, mtp_str
def run(size):
    with tempfile.TemporaryDirectory(dir=os.environ.get("MTP_TEST_DIR", ".")) as root:
        with tempfile.TemporaryFile() as logs:
            p = subprocess.Popen([BIN, root], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=logs, env=dict(os.environ, MTP_MPS=str(MPS)))
            h=Host(PipePair(p))
            try:
                assert h.op(0x1002,(1,))[0] == OK
                name="boundary.bin"
                props=(struct.pack("<I I H H", 2,0,0xDC07,0xffff)+mtp_str(name)
                       +struct.pack("<I H H Q",0,0xDC04,8,size))
                rc, handles, _ = h.op(0x9808,(STORAGE,0,0x3000,size>>32,size&0xffffffff),data_out=props)
                assert rc == OK, hex(rc)
                handle=handles[2]
                h.tid+=1
                header=struct.pack("<IHHI", min(size+12,0xffffffff),DATA,0x100D,h.tid)
                # Send command and header together, then stream aligned frames.
                h.out_transfer(struct.pack("<IHHI",12,CMD,0x100D,h.tid)+header)
                chunk=bytes(range(256))*(4096)
                sent=0; digest=hashlib.sha256(); t=time.monotonic()
                while sent<size:
                    part=chunk[:min(len(chunk),size-sent)]
                    h.out_transfer(part); digest.update(part); sent+=len(part)
                if size%MPS==0: h.out_transfer(b"")
                r=h.in_transfer()
                assert struct.unpack_from("<IHHI",r)[1:]==(RESP,OK,h.tid),r
                path=os.path.join(root,name)
                assert os.path.getsize(path)==size
                with open(path,"rb") as f: assert hashlib.file_digest(f,"sha256").digest()==digest.digest()
                print(f"{size} bytes upload + disk SHA-256: PASS ({size/(1<<20)/(time.monotonic()-t):.1f} MiB/s incl. hash)",flush=True)
                # Read full data back incrementally; hash without retaining it.
                h.tid+=1; h.out_transfer(struct.pack("<IHHII",16,CMD,0x1009,h.tid,handle))
                got=0; out=hashlib.sha256(); t=time.monotonic(); first=True
                while True:
                    n,=struct.unpack("<I",h._recvn(4)); frame=h._recvn(n)
                    if first:
                        assert struct.unpack_from("<IHHI",frame)==(min(size+12,0xffffffff),DATA,0x1009,h.tid)
                        frame=frame[12:]; first=False
                    got+=len(frame); out.update(frame)
                    if n%MPS or n==0: break
                assert got==size and out.digest()==digest.digest()
                assert struct.unpack_from("<IHHI",h.in_transfer())[1:]==(RESP,OK,h.tid)
                print(f"{size} bytes download + SHA-256: PASS ({size/(1<<20)/(time.monotonic()-t):.1f} MiB/s)",flush=True)
                p.stdin.close(); p.stdin=None; p.communicate(timeout=10); assert p.returncode==0
                logs.seek(0); log=logs.read(); assert b"runtime error" not in log and b"ERROR: AddressSanitizer" not in log
            finally:
                if p.poll() is None: p.kill(); p.communicate()
if __name__=="__main__":
    for size in ((1<<32)-1,1<<32,(1<<32)+1): run(size)
