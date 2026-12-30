"""Build ACSP-WinRef-I2S: WinRef ACDB set with speaker device 0x45 using the native Windows
QUAD_MI2S_RX schema (category 0x12A50, 48-byte 0x113B7) copied from device 0x49.

Based on staged-pkg/ACSP-WinRef plus offline-i2s-20261222/Speaker_cal.acdb (built by
build_speaker_i2s_draft.py and audited by audit_speaker_i2s_draft.py):
  relative to ACSP-WinRef only device 0x45 properties 0x113B6 and 0x113B7 change:
    0x113B6: a7120100 522a0100 -> a7120100 502a0100   (category 0x12A52 -> 0x12A50)
    0x113B7: 44 bytes -> 48 bytes (0x12A50 layout, port 0x1006 @ +0x08, SD1/mono/48k/16)
All other files and bytes identical to ACSP-WinRef.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys

CUR_DIR = Path(__file__).resolve().parent
ROOT = CUR_DIR.parents[1]
SRC = CUR_DIR / "staged-pkg" / "ACSP-WinRef"
DRAFT = CUR_DIR / "offline-i2s-20261222"
DST = CUR_DIR / "staged-pkg" / "ACSP-WinRef-I2S"
NEW_INF = "qcacsp_mtp850_winref_i2s.inf"
NEW_CAT = "qcacsp_mtp850_winref_i2s.cat"
OLD_INF = "qcacsp_mtp850_winref.inf"
NEW_VER = "12/22/2026,1.0.10730.0011"
OLD_VER = "12/20/2026,1.0.10730.0007"
CERT = CUR_DIR.parent / "audio-20261218" / "spb-tfa9894-id-probe" / "cert" / "testsign.pfx"
FILES = [
    "Bluetooth_cal.acdb",
    "Codec_cal.acdb",
    "General_cal.acdb",
    "Global_cal.acdb",
    "Handset_cal.acdb",
    "Hdmi_cal.acdb",
    "Headset_cal.acdb",
    "Speaker_cal.acdb",
    "workspaceFile.qwsp",
]
DRAFT_SHA = "bafe05ddfc06ca77996ec28371b3d997327ad6840aa4d3415c70850f6d5255e1"
BASE_SPEAKER_SHA = "25eb644934bf79d5faf744ac26c2d0c3ed8ddc0a7ac72f83f0d10916dde7bb16"


def run(cmd: list[str]) -> None:
    res = subprocess.run(cmd, capture_output=True, timeout=120)
    print((res.stdout + res.stderr).decode("utf-8", "replace"), flush=True)
    if res.returncode:
        raise RuntimeError(f"{Path(cmd[0]).name} returned {res.returncode}")


def main() -> None:
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(CUR_DIR))
    from phone_h1_ops import save_json

    if DST.exists():
        raise FileExistsError(DST)
    base_speaker = (SRC / "Speaker_cal.acdb").read_bytes()
    draft_speaker = (DRAFT / "Speaker_cal.acdb").read_bytes()
    assert hashlib.sha256(base_speaker).hexdigest() == BASE_SPEAKER_SHA
    assert hashlib.sha256(draft_speaker).hexdigest() == DRAFT_SHA

    raw = (SRC / OLD_INF).read_bytes()
    utf16 = raw.startswith(b"\xff\xfe")
    text = raw.decode("utf-16" if utf16 else "ascii")
    assert text.count(f"DriverVer = {OLD_VER}") == 1
    assert text.count("CatalogFile=qcacsp_mtp850_winref.cat") == 1
    text = (
        "; WinRef ACDB + speaker device 0x45 switched to native QUAD_MI2S_RX schema\n"
        "; (0x113B6 cat 0x12A50, 0x113B7 48B from device 0x49; port 0x1006).\n"
        + text.replace(f"DriverVer = {OLD_VER}", f"DriverVer = {NEW_VER}").replace(
            "CatalogFile=qcacsp_mtp850_winref.cat", f"CatalogFile={NEW_CAT}"
        )
    )
    DST.mkdir(parents=True)
    (DST / NEW_INF).write_bytes(text.encode("utf-16" if utf16 else "ascii"))
    for f in FILES:
        data = draft_speaker if f == "Speaker_cal.acdb" else (SRC / f).read_bytes()
        (DST / f).write_bytes(data)

    wdk = ROOT / "maintenance-tools" / "wdk-26100.6584"
    inf2cat = wdk / "microsoft.windows.wdk.arm64" / "c" / "bin" / "10.0.26100.0" / "x86" / "Inf2Cat.exe"
    signtool = wdk / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64" / "signtool.exe"
    run([str(inf2cat), f"/driver:{DST}", "/os:10_CO_ARM64,10_NI_ARM64,10_GE_ARM64", "/uselocaltime"])
    run([
        str(signtool), "sign", "/fd", "SHA256",
        "/f", str(CERT), "/p", "testsign", str(DST / NEW_CAT),
    ])

    manifest = {
        "purpose": "WinRef ACDB with device 0x45 switched to native QUAD_MI2S_RX schema (cat 0x12A50, 48B 0x113B7, port 0x1006)",
        "source_package": "staged-pkg/ACSP-WinRef",
        "speaker_source": "offline-i2s-20261222/Speaker_cal.acdb",
        "extension_id": "3282F2C8-526D-42FF-AEB0-2E1A1FA3B075",
        "driver_ver": NEW_VER,
        "hardware_id": "SLM1\\VEN_QCOM&DEV_023F&SUBSYS_RENEGA0E",
        "files": {
            p.name: {
                "size": p.stat().st_size,
                "sha256": hashlib.sha256(p.read_bytes()).hexdigest(),
            }
            for p in sorted(DST.iterdir(), key=lambda x: x.name)
            if p.is_file()
        },
    }
    (DST / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    save_json("acsp-winref-i2s-build", {
        "Package": str(DST),
        "DriverVer": NEW_VER,
        "Files": manifest["files"],
    })
    print("built", DST)


if __name__ == "__main__":
    main()
