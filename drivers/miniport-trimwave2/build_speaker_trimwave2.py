import os
"""Build Speaker-Fajita-TrimWave2: same as TrimWave but NeverSetAsDefaultEndpoint 0x107 -> 0x00000000
so the speaker endpoint can be (auto/manually) selected as default render endpoint.
ExtensionId kept (B7A5F0F6-1B0E-4B7E-9C4F-7E3A6F9A0007), DriverVer bumped 12/23/2026,1.0.3.1."""
import hashlib, json, subprocess, sys
from pathlib import Path

ROOT = Path(os.environ.get("WOA_ROOT", ".")).resolve()
AUDIO = ROOT / "driver-research" / "audio-20261219"
SRC = AUDIO / "staged-pkg" / "Speaker-Fajita-TrimWave"
DST = AUDIO / "staged-pkg" / "Speaker-Fajita-TrimWave2"
OLD_INF = "qcaudminiport_fajita_speaker_trimwave.inf"
OLD_CAT = "qcaudminiport_fajita_speaker_trimwave.cat"
NEW_INF = "qcaudminiport_fajita_speaker_trimwave2.inf"
NEW_CAT = "qcaudminiport_fajita_speaker_trimwave2.cat"
OLD_VER = "DriverVer=12/21/2026,1.0.3.0"
NEW_VER = "DriverVer=12/23/2026,1.0.3.1"
CERT = ROOT / "driver-research" / "audio-20261218" / "spb-tfa9894-id-probe" / "cert" / "testsign.pfx"

def run(cmd):
    r = subprocess.run(cmd, capture_output=True, timeout=120)
    print((r.stdout + r.stderr).decode("utf-8", "replace")[-600:], flush=True)
    if r.returncode: raise RuntimeError(f"{Path(cmd[0]).name} rc={r.returncode}")

if DST.exists(): raise FileExistsError(DST)
text = (SRC / OLD_INF).read_text(encoding="ascii")
oldline = 'HKR,"EP\\0",%NeverSetAsDefaultEndpoint%,0x00010001,0x107'
newline = 'HKR,"EP\\0",%NeverSetAsDefaultEndpoint%,0x00010001,0x00000000'
assert text.count(oldline) == 1, text.count(oldline)
text = text.replace(oldline, newline)
assert text.count(OLD_CAT) == 1
text = text.replace(OLD_CAT, NEW_CAT)
assert text.count(OLD_VER) == 1
text = text.replace(OLD_VER, NEW_VER)
DST.mkdir(parents=True)
(DST / NEW_INF).write_text(text, encoding="ascii")
wdk = ROOT / "maintenance-tools" / "wdk-26100.6584"
inf2cat = wdk / "microsoft.windows.wdk.arm64" / "c" / "bin" / "10.0.26100.0" / "x86" / "Inf2Cat.exe"
signtool = wdk / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64" / "signtool.exe"
run([str(inf2cat), f"/driver:{DST}", "/os:10_NI_ARM64", "/uselocaltime"])
run([str(signtool), "sign", "/fd", "SHA256", "/f", str(CERT), "/p", "testsign", str(DST / NEW_CAT)])
manifest = {
    "Purpose": "TrimWave + allow speaker endpoint as default (NeverSetAsDefaultEndpoint 0x107->0x00000000)",
    "BasedOn": "Speaker-Fajita-TrimWave",
    "ExtensionId": "{B7A5F0F6-1B0E-4B7E-9C4F-7E3A6F9A0007}",
    "DriverVer": "12/23/2026,1.0.3.1",
    "Change": f"{oldline} -> {newline}",
    "Files": {p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()} for p in sorted(DST.iterdir()) if p.is_file() and p.name != "manifest.json"},
}
(DST / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
print(json.dumps(manifest, indent=2))
