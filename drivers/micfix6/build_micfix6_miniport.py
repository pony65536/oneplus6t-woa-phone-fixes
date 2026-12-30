import os
"""Build Miniport-Fajita-NoBthSco-MicFix6: make the KSPROPERTY_PIN_PROPOSEDATAFORMAT(0xE)
handler accept the 0x40-byte class-template SET request that the Windows audio stack sends
for capture endpoints (outlen 0x40, KSDATAFORMAT{auds, PCM, WAVEFORMATEX}, inlen 8, pinid 1).

Hook: rva 0x797B8 (ldr w19,#0x79f88 -> 0xC0000023 early-exit; 933e0018) -> b 0x216C0 (c29ffe17)
Cave at 0x216C0:
  if outlen >= 0x40 and (flags & 1) == 0 (not GET)
     and outbuf+0x10 (MajorFormat) == KSDATAFORMAT_TYPE_AUDIO
     and outbuf+0x20 (SubFormat)   == KSDATAFORMAT_SUBTYPE_PCM
     and outbuf+0x30 (Specifier)   == KSDATAFORMAT_SPECIFIER_WAVEFORMATEX
  -> w19 = 0 (STATUS_SUCCESS), b 0x79F24
  else -> w19 = 0xC0000023, b 0x79F24  (original behaviour)
New INF/CAT names, DriverVer 12/24/2026,1.0.10730.0010, test-signed."""
import hashlib, json, shutil, struct, subprocess
from pathlib import Path

ROOT = Path(os.environ.get("WOA_ROOT", ".")).resolve()
AUDIO = ROOT / "driver-research" / "audio-20261219"
SRC = AUDIO / "staged-pkg" / "Miniport-Fajita-NoBthSco"
DST = AUDIO / "staged-pkg" / "Miniport-Fajita-NoBthSco-MicFix6"
CERT = ROOT / "driver-research" / "audio-20261218" / "spb-tfa9894-id-probe" / "cert" / "testsign.pfx"
BUILDTOOLS_X64 = ROOT / "maintenance-tools" / "wdk-26100.6584" / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64"
OLD_INF = "qcaudminiport_Base850_fajita_nobthsco.inf"
NEW_INF = "qcaudminiport_Base850_fajita_nobthsco_micfix6.inf"
OLD_CAT = "qcaudminiport850_fajita_nobthsco.cat"
NEW_CAT = "qcaudminiport850_fajita_nobthsco_micfix6.cat"

def rva2off(b, rva):
    pe = struct.unpack_from("<I", b, 0x3c)[0]
    nsect = struct.unpack_from("<H", b, pe + 6)[0]
    optsz = struct.unpack_from("<H", b, pe + 20)[0]
    for i in range(nsect):
        o = pe + 24 + optsz + i * 40
        vsz, va, rsz, ra = struct.unpack_from("<4I", b, o + 8)
        if va <= rva < va + max(vsz, rsz):
            return ra + (rva - va)
    raise ValueError(hex(rva))

def main():
    patch = json.loads(Path(__file__).with_name("micfix6_patch.json").read_text())
    cave_base = patch["cave_base"]
    cave = bytes.fromhex(patch["cave_hex"])
    hook_rva = 0x797B8
    hook_old = bytes.fromhex(patch["hook"]["0x797B8"]["old"])
    hook_new = bytes.fromhex(patch["hook"]["0x797B8"]["new"])

    DST.mkdir(parents=True, exist_ok=True)
    for f in ("ProxyAPO.dll", "AudioResourceConstraints_850.xml"):
        shutil.copy2(SRC / f, DST / f)

    sysb = bytearray((SRC / "qcaudminiport850.sys").read_bytes())
    off = rva2off(sysb, hook_rva)
    assert bytes(sysb[off:off + 4]) == hook_old, bytes(sysb[off:off + 4]).hex()
    sysb[off:off + 4] = hook_new
    coff = rva2off(sysb, cave_base)
    assert all(x == 0 for x in sysb[coff:coff + len(cave)]), "cave region not zero"
    sysb[coff:coff + len(cave)] = cave
    (DST / "qcaudminiport850.sys").write_bytes(bytes(sysb))

    raw = (SRC / OLD_INF).read_bytes()
    enc = "utf-16" if raw[:2] == b"\xff\xfe" else "utf-8"
    text = raw.decode(enc)
    assert f"CatalogFile={OLD_CAT}" in text
    text = text.replace(f"CatalogFile={OLD_CAT}", f"CatalogFile={NEW_CAT}")
    oldv = "12/20/2026,1.0.10730.0002"
    newv = "12/24/2026,1.0.10730.0010"
    assert text.count(oldv) in (1, 2), text.count(oldv)
    text = text.replace(oldv, newv)
    (DST / NEW_INF).write_bytes(text.encode(enc))

    cdf = DST / "_pkg.cdf"
    files = ["qcaudminiport850.sys", NEW_INF, "ProxyAPO.dll", "AudioResourceConstraints_850.xml"]
    cdf.write_text("[CatalogHeader]\n" f"Name={NEW_CAT}\n" f"ResultDir={DST}\n" "CatalogVersion=2\nHashAlgorithms=SHA256\n\n[CatalogFiles]\n"
                   + "".join(f"<HASH>{name}={DST / name}\n" for name in files), encoding="ascii")
    subprocess.run([str(BUILDTOOLS_X64 / "makecat.exe"), "-v", str(cdf)], check=True)
    cdf.unlink()
    subprocess.run([str(BUILDTOOLS_X64 / "signtool.exe"), "sign", "/fd", "SHA256",
                    "/f", str(CERT), "/p", "testsign", str(DST / NEW_CAT)], check=True)

    manifest = {
        "purpose": "fix: 0x79440 PROPOSEDATAFORMAT(0xE) accepts 0x40-byte class-template SET (audio/PCM/WAVEFORMATEX) -> STATUS_SUCCESS",
        "hook": [{"rva": hex(hook_rva), "old": hook_old.hex(), "new": hook_new.hex()}],
        "cave": {"rva": hex(cave_base), "size": len(cave)},
        "driver_ver": newv,
        "orig_sys_sha256": hashlib.sha256((SRC / "qcaudminiport850.sys").read_bytes()).hexdigest(),
        "patched_sys_sha256": hashlib.sha256(bytes(sysb)).hexdigest(),
        "files": {p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
                  for p in sorted(DST.iterdir()) if p.is_file() and p.name != "manifest.json"},
    }
    (DST / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps({k: manifest[k] for k in ("hook", "driver_ver", "patched_sys_sha256")}, indent=2))
    print("built", DST)

if __name__ == "__main__":
    main()
