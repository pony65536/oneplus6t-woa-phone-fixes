"""Build SlotFix package: EarTest6 qcauddev850.sys + 2-instruction patch A in the
fn0x30 wrapper (0x7dde0) empty-slot predicate (free iff slot[+4]==0, ignoring [+0x18]).

Patch bytes:
  0x7de88: 281940b9 -> 06000014  (ldr w8,[x9,#0x18] -> b #0x7dea0)
  0x7de8c: a8000034 -> 1f2003d5  (cbz w8,0x7dea0  -> nop)

Validated in work-20261221/emu_patch_test.py against qdiag-recorded Desc70 states:
full16ch 2-record input returns 0 with types 0x40002/0x40003 instead of -8.
"""
from __future__ import annotations
import hashlib, json, os, struct, subprocess, sys
from pathlib import Path

ROOT = Path(os.environ.get("WOA_ROOT", ".")).resolve()
RESEARCH = Path(os.environ.get("WOA_RESEARCH", str(ROOT / "driver-research"))).resolve()
AUDIO = RESEARCH / "audio-20261219"
SRC = AUDIO / "staged-pkg" / "AUDDev-EarTest6"
DST = AUDIO / "staged-pkg" / "AUDDev-EarTest6-SlotFix2"
NEW_INF = "qcauddev850_eartest6_slotfix2.inf"
NEW_CAT = "qcauddev850_eartest6_slotfix2.cat"
NEW_VER = "12/22/2026,1.0.10730.0017"
OLD_VER = "12/20/2026,1.0.10730.0015"
OLD_CAT = "qcauddev850_eartest6.cat"
CERT = RESEARCH / "audio-20261218" / "spb-tfa9894-id-probe" / "cert" / "testsign.pfx"
WDK = ROOT / "maintenance-tools" / "wdk-26100.6584"


def pe_rva_to_offset(data: bytes, rva: int) -> int:
    """Resolve an ARM64 PE RVA to a raw file offset."""
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if struct.unpack_from("<H", data, pe_off + 4)[0] != 0xAA64:
        raise ValueError("Expected ARM64 PE image")
    num_sections = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    sec_off = pe_off + 24 + opt_size
    for i in range(num_sections):
        s = sec_off + 40 * i
        _, sec_rva, sec_len, sec_raw = struct.unpack_from("<4I", data, s + 8)
        if sec_rva <= rva < sec_rva + sec_len:
            return sec_raw + (rva - sec_rva)
    raise ValueError(f"RVA not inside any section: {hex(rva)}")

PATCH = {0x7de88: ("281940b9", "06000014", "fn30 scan: if slot[+4]==0 -> found (skip [+0x18] check)"),
         0x7de8c: ("a8000034", "1f2003d5", "nop"),
         0x769a8: ("480c0035", "1f2003d5", "patch A2: nop cbnz w8,#0x76b30 in 0x768e8 -> always take normal device-id lookup path")}

# Narrowing / provenance preflight: patch only the exact known inputs.
#   qcauddev850.sys = EarTest6 build (derived from stock 6c943d2a...); qcwdsp850.mbn = stock DSP image.
# If Windows Update or another package changes these files, abort instead of patching an unknown binary.
INPUT_SHA256 = {
    "qcauddev850.sys": "ec602aff371ecaa203ec3d7869688f65acf5c178d088b7d53e0c5e66132cf06a",  # EarTest6
    "qcwdsp850.mbn": "558967beaa18ef247508fb883aaa4baefc54fbdb40b05c64161f42f589c770c5",    # stock
}
STOCK_QCAUDDEV_SHA256 = "6c943d2accb04e7231afe3c1f80a23b3bf2059491703f8c36cca4d576e08b7d1"
EXPECTED_PATCHED_SHA256 = "2045bbf5e3deb7baaa257af2510e2c39bdda4a5f9d543a88558b54c2e63c6240"


def preflight(src: Path) -> dict:
    """Verify the source package binaries match the known hashes before any patching."""
    res = {}
    for name, want in INPUT_SHA256.items():
        p = src / name
        if not p.is_file():
            raise SystemExit(f"preflight FAIL: missing input {p}")
        got = hashlib.sha256(p.read_bytes()).hexdigest()
        res[name] = got
        if got != want:
            raise SystemExit(f"preflight FAIL: {name} sha256={got} != expected {want} (unknown binary; refusing to patch)")
    if not (src / "qcauddev850_eartest6.inf").is_file():
        raise SystemExit("preflight FAIL: missing qcauddev850_eartest6.inf")
    return res


def run(cmd):
    res = subprocess.run(cmd, capture_output=True, timeout=180)
    print((res.stdout + res.stderr).decode("utf-8", "replace"))
    if res.returncode:
        raise RuntimeError(f"{Path(cmd[0]).name} returned {res.returncode}")


def main():
    inputs = preflight(SRC)
    print("preflight OK:", json.dumps(inputs))
    if "--preflight-only" in sys.argv:
        return
    if DST.exists():
        raise FileExistsError(DST)
    out = bytearray((SRC / "qcauddev850.sys").read_bytes())
    changes = []
    for rva, (old_hex, new_hex, note) in PATCH.items():
        off = pe_rva_to_offset(out, rva)
        got = bytes(out[off:off + 4])
        assert got == bytes.fromhex(old_hex), (hex(rva), got.hex())
        out[off:off + 4] = bytes.fromhex(new_hex)
        changes.append({"rva": hex(rva), "old": old_hex, "new": new_hex, "note": note})
    got_patched = hashlib.sha256(bytes(out)).hexdigest()
    assert got_patched == EXPECTED_PATCHED_SHA256, got_patched

    raw = (SRC / "qcauddev850_eartest6.inf").read_bytes()
    utf16 = raw.startswith(b"\xff\xfe")
    text = raw.decode("utf-16" if utf16 else "ascii")
    assert text.count(OLD_VER) == 1 and text.count("CatalogFile=" + OLD_CAT) == 1
    text = ("; TEMP EarTest6 + SlotFix2: patch A fn0x30 scan ignores [+0x18]; patch A2 0x768e8 normal path when 0x25 entry [+4]!=0.\n"
            + text.replace("DriverVer = " + OLD_VER, "DriverVer = " + NEW_VER).replace("CatalogFile=" + OLD_CAT, "CatalogFile=" + NEW_CAT))

    DST.mkdir(parents=True)
    (DST / NEW_INF).write_bytes(text.encode("utf-16" if utf16 else "ascii"))
    (DST / "qcauddev850.sys").write_bytes(bytes(out))
    (DST / "qcwdsp850.mbn").write_bytes((SRC / "qcwdsp850.mbn").read_bytes())

    inf2cat = WDK / "microsoft.windows.wdk.arm64" / "c" / "bin" / "10.0.26100.0" / "x86" / "Inf2Cat.exe"
    signtool = WDK / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64" / "signtool.exe"
    run([str(inf2cat), f"/driver:{DST}", "/os:10_CO_ARM64,10_NI_ARM64,10_GE_ARM64", "/uselocaltime"])
    run([str(signtool), "sign", "/fd", "SHA256", "/f", str(CERT), "/p", "testsign", str(DST / NEW_CAT)])

    manifest = {
        "purpose": "Temporary qcauddev850 EarTest6 + SlotFix2 patches A (fn0x30 scan ignores [+0x18]) + A2 (0x768e8 normal path even when 0x25 entry [+4]!=0).",
        "source_package": "staged-pkg/AUDDev-EarTest6",
        "driver_ver": NEW_VER,
        "hardware_id": "ADCM\\QCOM0240",
        "rollback": "restore oem97.inf (EarTest6) via pnputil /delete-driver <published oemXX of this pkg> /uninstall /force",
        "patch": changes,
        "stock_qcauddev_sha256": STOCK_QCAUDDEV_SHA256,
        "orig_sha256": hashlib.sha256((SRC / "qcauddev850.sys").read_bytes()).hexdigest(),
        "patched_sha256": hashlib.sha256(bytes(out)).hexdigest(),
        "files": {p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
                  for p in sorted(DST.iterdir(), key=lambda x: x.name) if p.is_file()},
    }
    (DST / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps(manifest["patch"], indent=2))
    print("built", DST)


if __name__ == "__main__":
    main()
