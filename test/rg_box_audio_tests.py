"""Validate the exact embedded WAV layout consumed by the device DAC worker."""
from pathlib import Path
import struct
import sys

for name in ("accept", "beep", "drop", "error", "points"):
    data = (Path(sys.argv[1]) / f"{name}.wav").read_bytes()
    assert data[:4] == b"RIFF" and data[8:16] == b"WAVEfmt "
    assert struct.unpack_from("<IHHIIHH", data, 16) == (16, 1, 1, 11025, 11025, 1, 8)
    assert data[36:40] == b"data"
    assert struct.unpack_from("<I", data, 40)[0] <= len(data) - 44
    assert struct.unpack_from("<I", data, 4)[0] == len(data) - 8
    assert len(data) > 44
print("rg_box embedded audio tests passed")
