#!/usr/bin/env python3
"""Archive the simulation measurements and verify every archived member against its source."""
import gzip
import hashlib
from pathlib import Path
import subprocess
import tarfile
import tempfile

DATA=Path(__file__).resolve().parent
EXP=DATA.parent
SOURCES=("raw","calibration/config.json","calibration/raw.csv","calibration/pilot.csv","calibration/rssi_audit.csv",
         "validation/pilot-137","validation/acquisition-139","validation/acquisition-139-final","validation/final-137")
def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream,"sha256").hexdigest()
def snapshot():
    paths=[]
    for source in SOURCES:
        path=EXP/source
        paths.extend(sorted(f for f in path.rglob("*") if f.is_file()) if path.is_dir() else [path])
    return {f.relative_to(EXP).as_posix():digest(f) for f in sorted(paths)}
def main():
    before=snapshot()
    with tempfile.TemporaryDirectory(dir=DATA) as td:
        tmp=Path(td)
        archive=tmp/"network-raw.tar.xz"
        with archive.open("wb") as target:
            # GNU tar normalizes filesystem ownership and timestamps for reproducibility.
            tar=subprocess.Popen(["tar","--sort=name","--format=gnu","--owner=0","--group=0","--numeric-owner","--mtime=@0",
                                  "-cf","-","-C",str(EXP),*SOURCES],stdout=subprocess.PIPE)
            try:
                subprocess.run(["xz","-T2","-3","-c"],stdin=tar.stdout,stdout=target,check=True)
            finally: tar.stdout.close()
            if tar.wait()!=0:
                raise RuntimeError("tar failed")
        actual={}
        with tarfile.open(archive,mode="r|xz") as tf:
            for member in tf:
                if member.isdir(): continue
                if not member.isfile() or member.name in actual: raise ValueError(member.name)
                with tf.extractfile(member) as stream:
                    actual[member.name]=hashlib.file_digest(stream,"sha256").hexdigest()
        if actual!=before or snapshot()!=before:
            raise RuntimeError("archive/source file list or file SHA-256 mismatch")
        inventory=tmp/"RAW-SHA256SUMS.gz"
        rows="".join(f"{h}  {name}\n" for name,h in sorted(before.items()))
        inventory.write_bytes(gzip.compress(rows.encode(),compresslevel=9,mtime=0))
        checksum=tmp/"SHA256SUMS"
        checksum.write_text("".join(f"{digest(p)}  {p.name}\n" for p in (archive,inventory)))
        for p in (archive,inventory,checksum): p.replace(DATA/p.name)
    print("verified",len(before),"files,",sum((EXP/k).stat().st_size for k in before),
          "input bytes,", (DATA/"network-raw.tar.xz").stat().st_size,"compressed bytes")
if __name__=="__main__":
    main()
