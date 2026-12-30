"""Build ACSP-WinRef-I2S-Mic1: active WinRef-I2S ACDB + capture device 0x04 0x113B7
switched from DMIC to AMIC mux ADC4 (for fajita bottom mic: SLIMBUS_0_TX 0x4001 + ADC4).

Evidence (2026-12-25 traces):
  device 0x08 record 0x00020101 -> qcauddev writes 0xd1d mask 7 val 0x12 (AMIC mux=2=ADC2)
      and 0xd1e mask 3 val 0x1 (ADC MUX=AMIC).
  device 0x04 record 0x00021102 -> writes 0xd1d mask 0xf8 val 0x18, 0xd1e mask 3 val 0 (DMIC).
  device 0x0B record 0x00021101 -> writes 0xd1d mask 0xf8 val 0x10, 0xd1e mask 3 val 0 (DMIC).
So payload dword[1]: byte1 bit4 (0x1000) = DMIC/AMIC flag; low byte+1 = AMIC/DMIC mux index.
Device 0x04: dword[1] 0x00021102 -> 0x00020103 (AMIC, low byte 3 -> mux 4 = ADC4).
Only bytes (payload offset 4..7) change; port field 0x4001 stays.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

CUR_DIR = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("WOA_ROOT", ".")).resolve()
AUDIO = ROOT / "driver-research" / "audio-20261219"
SRC = AUDIO / "staged-pkg" / "ACSP-WinRef-I2S"
SUFFIX = sys.argv[1] if len(sys.argv) > 1 else "Mic1"
NEW_DW1 = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x00020103
DST = AUDIO / "staged-pkg" / f"ACSP-WinRef-I2S-{SUFFIX}"
OLD_INF = "qcacsp_mtp850_winref_i2s.inf"
OLD_CAT = "qcacsp_mtp850_winref_i2s.cat"
NEW_INF = f"qcacsp_mtp850_winref_i2s_{SUFFIX.lower()}.inf"
NEW_CAT = f"qcacsp_mtp850_winref_i2s_{SUFFIX.lower()}.cat"
OLD_VER = "12/22/2026,1.0.10730.0011"
NEW_VER = { "Mic1": "12/25/2026,1.0.10730.0012", "Mic2": "12/25/2026,1.0.10730.0013", "Mic3": "12/25/2026,1.0.10730.0014", "Mic4": "12/25/2026,1.0.10730.0015" }.get(SUFFIX, "12/25/2026,1.0.10730.0099")
CERT = ROOT / "driver-research" / "audio-20261218" / "spb-tfa9894-id-probe" / "cert" / "testsign.pfx"
FILES = [
    "Bluetooth_cal.acdb", "Codec_cal.acdb", "General_cal.acdb", "Global_cal.acdb",
    "Handset_cal.acdb", "Hdmi_cal.acdb", "Headset_cal.acdb", "Speaker_cal.acdb",
    "workspaceFile.qwsp",
]
DEV = 0x04
PROP = 0x113B7
OLD_DW1 = 0x00021102


def run(cmd):
    res = subprocess.run(cmd, capture_output=True, timeout=120)
    print((res.stdout + res.stderr).decode("utf-8", "replace"), flush=True)
    if res.returncode:
        raise RuntimeError(f"{Path(cmd[0]).name} returned {res.returncode}")


def patch_handset(src: bytes):
    assert src.startswith(b"QCMSNDDB")
    pos = 32
    chunks = {}
    while pos < len(src):
        name, size = struct.unpack_from("<8sI", src, pos)
        chunks[name] = (pos + 12, size)
        pos += 12 + size
    dp_off, dp_size = chunks[b"DPROPLUT"]
    pool_off, pool_size = chunks[b"DATAPOOL"]
    count = struct.unpack_from("<I", src, dp_off)[0]
    assert 4 + count * 12 == dp_size
    found = None
    for dev, prop, offs in struct.iter_unpack("<III", src[dp_off + 4:dp_off + 4 + count * 12]):
        if dev == DEV and prop == PROP:
            found = offs
            break
    if found is None:
        raise ValueError("device 0x04 prop 0x113b7 not found")
    size = struct.unpack_from("<I", src, pool_off + found)[0]
    val_off = pool_off + found + 4
    val = src[val_off:val_off + size]
    assert size == 44, size
    dw1 = struct.unpack_from("<I", val, 4)[0]
    assert dw1 == OLD_DW1, hex(dw1)
    out = bytearray(src)
    struct.pack_into("<I", out, val_off + 4, NEW_DW1)
    diff = [i for i in range(len(src)) if src[i] != out[i]]
    assert set(diff) <= {val_off + 4, val_off + 5} and diff, diff
    info = {
        "file_offset": val_off + 4, "datapool_offset": found, "payload_size": size,
        "old_dw1": hex(OLD_DW1), "new_dw1": hex(NEW_DW1),
        "old_payload": val.hex(), "new_payload": bytes(out[val_off:val_off + size]).hex(),
    }
    return bytes(out), info


def main():
    if DST.exists():
        raise FileExistsError(DST)
    tgt = (SRC / "Handset_cal.acdb").read_bytes()
    new_tgt, info = patch_handset(tgt)
    print("patch:", json.dumps(info, indent=2))

    raw = (SRC / OLD_INF).read_bytes()
    utf16 = raw.startswith(b"\xff\xfe")
    text = raw.decode("utf-16" if utf16 else "ascii")
    assert text.count(f"DriverVer = {OLD_VER}") == 1, "DriverVer not found"
    assert text.count(f"CatalogFile={OLD_CAT}") == 1
    text = (
        f"; {SUFFIX}: device 0x04 0x113b7 dword1 0x00021102 -> 0x{NEW_DW1:08x} (port 0x4001).\n"
        + text.replace(f"DriverVer = {OLD_VER}", f"DriverVer = {NEW_VER}").replace(
            f"CatalogFile={OLD_CAT}", f"CatalogFile={NEW_CAT}"
        )
    )
    DST.mkdir(parents=True)
    (DST / NEW_INF).write_bytes(text.encode("utf-16" if utf16 else "ascii"))
    for f in FILES:
        data = new_tgt if f == "Handset_cal.acdb" else (SRC / f).read_bytes()
        (DST / f).write_bytes(data)

    wdk = ROOT / "maintenance-tools" / "wdk-26100.6584"
    inf2cat = wdk / "microsoft.windows.wdk.arm64" / "c" / "bin" / "10.0.26100.0" / "x86" / "Inf2Cat.exe"
    signtool = wdk / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64" / "signtool.exe"
    run([str(inf2cat), f"/driver:{DST}", "/os:10_CO_ARM64,10_NI_ARM64,10_GE_ARM64", "/uselocaltime"])
    run([str(signtool), "sign", "/fd", "SHA256", "/f", str(CERT), "/p", "testsign", str(DST / NEW_CAT)])

    manifest = {
        "purpose": f"WinRef-I2S ACDB + device 0x04 0x113b7 dword1 0x21102->0x{NEW_DW1:08x} (port 0x4001)",
        "source_package": "staged-pkg/ACSP-WinRef-I2S",
        "driver_ver": NEW_VER,
        "patch": info,
        "files": {p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
                  for p in sorted(DST.iterdir()) if p.is_file()},
    }
    (DST / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print("built", DST)


if __name__ == "__main__":
    main()
