import os
r"""Build Miniport-Fajita-MicIn3 extension INF:
  - MicIn2 base (TopologyMicIn + WaveMicIn + TopologyMicHeadset/WaveMicHeadset + TopologyMicArray1/WaveMicArray1)
  - WaveMicIn: drop COMMUNICATIONS mode (FormatsAndModes0\ModeAndDefaultFormat3, StreamType0\mode3);
               numModeAndDefaultFormats 4->3, StreamType0 numModes 4->3  (keeps DEFAULT/RAW/SPEECH)
  - WaveMicArray1: drop COMMUNICATIONS mode (ModeAndDefaultFormat2, mode2); counts 3->2 (DEFAULT/RAW)
  - TopologyMicIn\Device0\DeviceID 0x0b -> 0x04 (HANDSET_MIC ACDB device carrying ADC4 path)
  - DelReg removes old COMMUNICATIONS keys on upgrade.
New DriverVer 12/25/2026,1.0.5.0; same ExtensionId as MicIn2 ...0009.
"""
import hashlib, json, subprocess, sys
from pathlib import Path

ROOT = Path(os.environ.get("WOA_ROOT", ".")).resolve()
AUDIO = ROOT / "driver-research" / "audio-20261219"
SRC = AUDIO / "staged-pkg" / "Miniport-Fajita-MicIn2"
DST = AUDIO / "staged-pkg" / "Miniport-Fajita-MicIn3"
OLD_INF = "qcaudminiport_fajita_micin2.inf"
NEW_INF = "qcaudminiport_fajita_micin3.inf"
NEW_CAT = "qcaudminiport_fajita_micin3.cat"
OLD_VER = "12/23/2026,1.0.4.1"
NEW_VER = "12/25/2026,1.0.5.0"
CERT = ROOT / "driver-research" / "audio-20261218" / "spb-tfa9894-id-probe" / "cert" / "testsign.pfx"

DEL_KEYS = [
    r"HKR,QCAUD\WaveMicIn\FormatsAndModes0\ModeAndDefaultFormat3",
    r"HKR,QCAUD\WaveMicIn\StreamType0\mode3",
    r"HKR,QCAUD\WaveMicArray1\FormatsAndModes0\ModeAndDefaultFormat2",
    r"HKR,QCAUD\WaveMicArray1\StreamType0\mode2",
]


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, timeout=120)
    print((r.stdout + r.stderr).decode("utf-8", "replace")[-300:], flush=True)
    if r.returncode:
        raise RuntimeError(f"{Path(cmd[0]).name} rc={r.returncode}")


def main():
    if DST.exists():
        raise FileExistsError(DST)
    raw = (SRC / OLD_INF).read_bytes()
    utf16 = raw.startswith(b"\xff\xfe")
    text = raw.decode("utf-16" if utf16 else "ascii")
    lines = text.splitlines()
    out, removed = [], []
    for l in lines:
        s = l.strip()
        parts = s.split(",")
        key = (parts[0] + "," + parts[1]) if len(parts) > 1 else s
        if key.startswith(r"HKR,QCAUD\WaveMicIn\FormatsAndModes0\ModeAndDefaultFormat3") or key.startswith(r"HKR,QCAUD\WaveMicIn\StreamType0\mode3") or key.startswith(r"HKR,QCAUD\WaveMicArray1\FormatsAndModes0\ModeAndDefaultFormat2") or key.startswith(r"HKR,QCAUD\WaveMicArray1\StreamType0\mode2"):
            removed.append(s); continue
        if s == r"HKR,QCAUD\TopologyMicIn\Device0,DeviceID,0x00010001,0x0000000b":
            out.append(r"HKR,QCAUD\TopologyMicIn\Device0,DeviceID,0x00010001,0x00000004"); continue
        if s == r"HKR,QCAUD\WaveMicIn\FormatsAndModes0,numModeAndDefaultFormats,0x00010001,0x00000004":
            out.append(s.replace("0x00000004", "0x00000003")); continue
        if s == r"HKR,QCAUD\WaveMicIn\StreamType0,numModes,0x00010001,0x00000004":
            out.append(s.replace("0x00000004", "0x00000003")); continue
        if s == r"HKR,QCAUD\WaveMicArray1\FormatsAndModes0,numModeAndDefaultFormats,0x00010001,0x00000003":
            out.append(s.replace("0x00000003", "0x00000002")); continue
        if s == r"HKR,QCAUD\WaveMicArray1\StreamType0,numModes,0x00010001,0x00000003":
            out.append(s.replace("0x00000003", "0x00000002")); continue
        out.append(l)
    assert len(removed) == 40, len(removed)
    text = "\n".join(out) + "\n"
    # rename sections / catalog / version / description
    text = text.replace("DriverVer=" + OLD_VER, "DriverVer=" + NEW_VER)
    text = text.replace("CatalogFile=qcaudminiport_fajita_micin2.cat", "CatalogFile=" + NEW_CAT)
    text = text.replace("[MicIn2.", "[MicIn3.").replace("=MicIn2.", "=MicIn3.")
    text = text.replace("%Description%=MicIn2,", "%Description%=MicIn3,")
    text = text.replace('Description="Fajita mic capture enumeration test v2', 'Description="Fajita mic capture v3 (COMMUNICATIONS trimmed, DeviceID 0x04/ADC4); v2')
    # DelReg for upgrades
    assert "[MicIn3.NT.HW]\nAddReg=MicIn3.Route\n" in text
    text = text.replace("[MicIn3.NT.HW]\nAddReg=MicIn3.Route\n",
                        "[MicIn3.NT.HW]\nAddReg=MicIn3.Route\nDelReg=MicIn3.DelReg\n\n[MicIn3.DelReg]\n" + "\n".join(DEL_KEYS) + "\n")
    DST.mkdir(parents=True)
    (DST / NEW_INF).write_bytes(text.encode("utf-16" if utf16 else "ascii"))
    wdk = ROOT / "maintenance-tools" / "wdk-26100.6584"
    inf2cat = wdk / "microsoft.windows.wdk.arm64" / "c" / "bin" / "10.0.26100.0" / "x86" / "Inf2Cat.exe"
    signtool = wdk / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64" / "signtool.exe"
    run([str(inf2cat), f"/driver:{DST}", "/os:10_NI_ARM64,10_GE_ARM64", "/uselocaltime"])
    run([str(signtool), "sign", "/fd", "SHA256", "/f", str(CERT), "/p", "testsign", str(DST / NEW_CAT)])
    manifest = {
        "purpose": "MicIn3: COMMUNICATIONS mode trimmed (WaveMicIn 3 modes, WaveMicArray1 2 modes), TopologyMicIn DeviceID 0x04, DelReg old keys",
        "base": "staged-pkg/Miniport-Fajita-MicIn2", "driver_ver": NEW_VER,
        "removed_lines": len(removed), "delreg": DEL_KEYS,
        "files": {p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
                  for p in sorted(DST.iterdir()) if p.is_file()},
    }
    (DST / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print("built", DST, "removed", len(removed))


if __name__ == "__main__":
    main()
