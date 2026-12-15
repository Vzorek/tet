"""Temporarily replace only the factory app sectors occupied by the test image, or restore them."""
import argparse
import hashlib
import pathlib
import struct
import subprocess
import sys
import time

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("action",choices=("install","restore"))
    p.add_argument("image",type=pathlib.Path)
    p.add_argument("backup",type=pathlib.Path)
    p.add_argument("paths",nargs="+")
    a=p.parse_args()
    if any(not x.startswith("/run/benchd/") for x in a.paths):
        raise SystemExit("use the currently leased console paths")
    size=(a.image.stat().st_size+4095)//4096*4096
    def tool(path,*args):
        for retry in range(3):
            result=subprocess.run([sys.executable,"-m","esptool","--chip","esp32c3","--port",path,
                                   "--before","usb-reset","--after","hard-reset",*map(str,args)],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            print(result.stdout[-600:],flush=True)
            if not result.returncode:
                time.sleep(2); return
            time.sleep(2)
        raise RuntimeError(result.stdout[-1400:])
    if a.action=="install":
        a.backup.mkdir(mode=0o700,parents=True,exist_ok=False)
    for i, path in enumerate(a.paths):
        # The same path order and lease are required during restoration.
        board=a.backup/f"board{i}"
        backup=board.with_suffix(".bin")
        marker=board.with_suffix(".installed")
        if a.action=="restore":
            if marker.exists():
                if marker.read_text()!=path: raise ValueError("lease paths have changed")
                tool(path,"write-flash","0x10000",backup)
                marker.unlink()
            continue
        table=board.with_suffix(".pt")
        tool(path,"read-flash","0x8000","4096",table)
        parts=[]
        for offset in range(0,0xc00,32):
            magic,kind,sub,start,length=struct.unpack_from("<HBBII",table.read_bytes(),offset)
            if magic!=0x50aa: break
            if kind==0: parts.append((sub,start,length))
        if len(parts)!=1 or parts[0][0:2]!=(0,0x10000) or size>parts[0][2]:
            raise RuntimeError(f"one factory app required, found {parts}")
        tool(path,"read-flash","0x10000",size,backup)
        if backup.stat().st_size!=size: raise RuntimeError("incomplete backup")
        marker.write_text(path)
        tool(path,"write-flash","0x10000",a.image)
        print(f"board {i}: backup SHA256 {hashlib.sha256(backup.read_bytes()).hexdigest()}",flush=True)
if __name__=="__main__":
    main()
