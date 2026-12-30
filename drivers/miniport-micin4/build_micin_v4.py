import os
"""Build Miniport-Fajita-MicIn4 extension INF: MicIn3 minus TopologyMicArray1 / WaveMicArray1
(removes the phantom 'Internal Microphone Array - Front' endpoint; fajita has no DMIC array).
DelReg deletes the leftover QCAUD\\TopologyMicArray1 and QCAUD\\WaveMicArray1 keys.
New DriverVer 12/25/2026,1.0.6.0; same ExtensionId as MicIn2/MicIn3 ...0009.
"""
import hashlib, json, re, subprocess, sys
from pathlib import Path

ROOT = Path(os.environ.get("WOA_ROOT", ".")).resolve()
AUDIO = ROOT / "driver-research" / "audio-20261219"
SRC = AUDIO / "staged-pkg" / "Miniport-Fajita-MicIn3"
DST = AUDIO / "staged-pkg" / "Miniport-Fajita-MicIn4"
OLD_INF = "qcaudminiport_fajita_micin3.inf"
NEW_INF = "qcaudminiport_fajita_micin4.inf"
NEW_CAT = "qcaudminiport_fajita_micin4.cat"
OLD_VER = "12/25/2026,1.0.5.0"
NEW_VER = "12/25/2026,1.0.6.0"
CERT = ROOT / "driver-research" / "audio-20261218" / "spb-tfa9894-id-probe" / "cert" / "testsign.pfx"

DROP_KEYS = (r"HKR,QCAUD\TopologyMicArray1", r"HKR,QCAUD\WaveMicArray1")
DELREG = [
    r"HKR,QCAUD\WaveMicIn\FormatsAndModes0\ModeAndDefaultFormat3",
    r"HKR,QCAUD\WaveMicIn\StreamType0\mode3",
    r"HKR,QCAUD\TopologyMicArray1",
    r"HKR,QCAUD\WaveMicArray1",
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
    out, dropped = [], 0
    for l in text.splitlines():
        s = l.strip()
        key = s.split(",", 1)[0] if s.startswith("HKR,") else s
        if s.startswith("HKR,"):
            parts = s.split(",")
            key = parts[0] + "," + parts[1] if len(parts) > 1 else s
        if any(key.startswith(k) for k in DROP_KEYS):
            dropped += 1
            continue
        out.append(l)
    assert dropped > 90, dropped
    text = "\n".join(out) + "\n"
    # rebuild DelReg section from scratch (old WaveMicArray1 entries were dropped above)
    new_del = "[MicIn3.DelReg]\n" + "\n".join(DELREG) + "\n\n"
    text, n = re.subn(r"\[MicIn3\.DelReg\]\n(?:.*\n)*?\n(?=\[)", lambda m: new_del, text)
    assert n == 1, n
    text = text.replace("DriverVer=" + OLD_VER, "DriverVer=" + NEW_VER)
    text = text.replace("CatalogFile=qcaudminiport_fajita_micin3.cat", "CatalogFile=" + NEW_CAT)
    text = text.replace("[MicIn3.", "[MicIn4.").replace("=MicIn3.", "=MicIn4.")
    text = text.replace("%Description%=MicIn3,", "%Description%=MicIn4,")
    text = text.replace('Description="Fajita mic capture v3 (COMMUNICATIONS trimmed, DeviceID 0x04/ADC4); v2',
                        'Description="Fajita mic capture v4 (v3 minus Array topology); v3')
    DST.mkdir(parents=True)
    (DST / NEW_INF).write_bytes(text.encode("utf-16" if utf16 else "ascii"))
    wdk = ROOT / "maintenance-tools" / "wdk-26100.6584"
    inf2cat = wdk / "microsoft.windows.wdk.arm64" / "c" / "bin" / "10.0.26100.0" / "x86" / "Inf2Cat.exe"
    signtool = wdk / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64" / "signtool.exe"
    run([str(inf2cat), f"/driver:{DST}", "/os:10_NI_ARM64,10_GE_ARM64", "/uselocaltime"])
    run([str(signtool), "sign", "/fd", "SHA256", "/f", str(CERT), "/p", "testsign", str(DST / NEW_CAT)])
    manifest = {
        "purpose": "MicIn4: MicIn3 minus TopologyMicArray1/WaveMicArray1 (no phantom Array endpoint); DelReg removes leftover keys",
        "base": "staged-pkg/Miniport-Fajita-MicIn3", "driver_ver": NEW_VER,
        "dropped_lines": dropped, "delreg": DELREG,
        "files": {p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
                  for p in sorted(DST.iterdir()) if p.is_file()},
    }
    (DST / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print("built", DST, "dropped", dropped)


if __name__ == "__main__":
    main()
