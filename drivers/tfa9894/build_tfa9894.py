import os
"""Reproducible PC-side build for the KMDF tfa9894.sys driver package (ARM64)."""

import argparse
import sys
import hashlib
import json
import pathlib
import shutil
import struct
import subprocess

ROOT = pathlib.Path(os.environ.get("WOA_ROOT", ".")).resolve()
WDK_ROOT = ROOT / "maintenance-tools" / "wdk-26100.6584"
BUILDTOOLS_X64 = (
    WDK_ROOT / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64"
)
SRC_DIR = pathlib.Path(__file__).resolve().parent
PKG_DIR = SRC_DIR / "pkg"
CERT_DIR = ROOT / "driver-research" / "audio-20261218" / "spb-tfa9894-id-probe" / "cert"
INF2CAT_EXE = WDK_ROOT / "microsoft.windows.wdk.arm64" / "c" / "bin" / "10.0.26100.0" / "x86" / "Inf2Cat.exe"


def wsl_path(p: pathlib.Path) -> str:
    s = str(p.resolve())
    assert len(s) >= 2 and s[1] == ":"
    return "/mnt/" + s[0].lower() + s[2:].replace("\\", "/")


def read_pe_iat(path: pathlib.Path) -> dict[str, list[str]]:
    b = path.read_bytes()
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    nsec = struct.unpack_from("<H", b, pe + 6)[0]
    opt_sz = struct.unpack_from("<H", b, pe + 20)[0]
    sec_off = pe + 24 + opt_sz
    secs = [struct.unpack_from("<4I", b, sec_off + i * 40 + 8) for i in range(nsec)]

    def r2o(rva: int) -> int:
        for vsz, va, rsz, ra in secs:
            if va <= rva < va + max(vsz, rsz):
                return ra + (rva - va)
        raise ValueError(f"Unmapped RVA 0x{rva:x}")

    imp_rva, _ = struct.unpack_from("<2I", b, pe + 24 + 120)
    off = r2o(imp_rva)
    imports: dict[str, list[str]] = {}
    while True:
        ilt, _ts, _fwd, nrva, iat = struct.unpack_from("<5I", b, off)
        if not nrva:
            break
        no = r2o(nrva)
        dll = b[no : b.find(b"\x00", no)].decode()
        io = r2o(ilt or iat)
        fns: list[str] = []
        idx = 0
        while True:
            val = struct.unpack_from("<Q", b, io + idx * 8)[0]
            if not val:
                break
            ho = r2o(val & 0xFFFFFFFF)
            fns.append(b[ho + 2 : b.find(b"\x00", ho + 2)].decode())
            idx += 1
        imports[dll] = fns
        off += 20
    return imports


def build_kernel() -> None:
    wdk_c = WDK_ROOT / "microsoft.windows.wdk.arm64" / "c"
    sdk_c = WDK_ROOT / "microsoft.windows.sdk.cpp" / "c"

    w_wdk = wsl_path(wdk_c)
    w_sdk = wsl_path(sdk_c)
    w_pkg = wsl_path(PKG_DIR)
    w_src = wsl_path(SRC_DIR)

    # 1. Compile and patch COFF .obj (merge RO .data from WDF_DECLARE_CONTEXT_TYPE into RW .data)
    subprocess.run(
        [
            "wsl",
            "bash",
            "-c",
            " && ".join(
                [
                    (
                        "clang --target=aarch64-pc-windows-msvc -c -O2 -Wall -Wextra "
                        "-Wno-invalid-token-paste -fms-extensions -fms-compatibility "
                        "-fno-stack-protector -D_ARM64_ -D_WIN64 -D_KERNEL_MODE "
                        "-DNTDDI_VERSION=0x0A00000C -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 "
                        "-DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=25 "
                        f"-isystem '{w_wdk}/Include/10.0.26100.0/km/crt' "
                        f"-isystem '{w_wdk}/Include/10.0.26100.0/km' "
                        f"-isystem '{w_wdk}/Include/10.0.26100.0/shared' "
                        f"-isystem '{w_wdk}/Include/wdf/kmdf/1.25' "
                        f"-isystem '{w_sdk}/Include/10.0.26100.0/shared' "
                        f"-isystem '{w_sdk}/Include/10.0.26100.0/um' "
                        f"-I'{w_src}' "
                        f"'{w_src}/tfa9894.c' -o /tmp/tfa9894.obj"
                    ),
                    (
                        "python3 -c \""
                        "import struct; p='/tmp/tfa9894.obj'; b=bytearray(open(p,'rb').read()); "
                        "ns,opt=struct.unpack_from('<H',b,2)[0],struct.unpack_from('<H',b,16)[0]; "
                        "off=20+opt; "
                        "[struct.pack_into('<I',b,off+i*40+36,struct.unpack_from('<I',b,off+i*40+36)[0]|0x80000000) "
                        "for i in range(ns) if b[off+i*40:off+i*40+8].rstrip(b'\\x00')==b'.data']; "
                        "open(p,'wb').write(b)\""
                    ),
                    (
                        "lld-link /DRIVER /SUBSYSTEM:NATIVE,10.0 /MACHINE:ARM64 "
                        "/NODEFAULTLIB /ENTRY:FxDriverEntry /TSAWARE:NO /MERGE:.impcall=.rdata "
                        f"/OUT:'{w_pkg}/tfa9894.sys' /tmp/tfa9894.obj "
                        f"'{w_wdk}/Lib/wdf/kmdf/ARM64/1.25/WdfDriverEntry.lib' "
                        f"'{w_wdk}/Lib/wdf/kmdf/ARM64/1.25/WdfLdr.lib' "
                        f"'{w_wdk}/Lib/10.0.26100.0/km/ARM64/ntoskrnl.lib' "
                        f"'{w_wdk}/Lib/10.0.26100.0/km/ARM64/hal.lib' "
                        f"'{w_wdk}/Lib/10.0.26100.0/km/ARM64/BufferOverflowFastFailK.lib'"
                    ),
                ]
            ),
        ],
        check=True,
    )

    # Patch PE section characteristics (NOT_PAGED on non-paged sections, DISCARDABLE on INIT)
    sys_path = PKG_DIR / "tfa9894.sys"
    sys_bytes = bytearray(sys_path.read_bytes())
    pe_off = struct.unpack_from("<I", sys_bytes, 0x3C)[0]
    num_sec = struct.unpack_from("<H", sys_bytes, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", sys_bytes, pe_off + 20)[0]
    sec_off = pe_off + 24 + opt_sz
    for i in range(num_sec):
        s = sec_off + i * 40
        sname = sys_bytes[s : s + 8].split(b"\x00", 1)[0].decode("ascii", "replace")
        sch = struct.unpack_from("<I", sys_bytes, s + 36)[0]
        if sname in (".text", ".rdata", ".data", ".pdata", ".idata"):
            sch |= 0x08000000  # IMAGE_SCN_MEM_NOT_PAGED
        elif sname == "INIT":
            sch |= 0x02000000  # IMAGE_SCN_MEM_DISCARDABLE
        struct.pack_into("<I", sys_bytes, s + 36, sch)
    sys_path.write_bytes(bytes(sys_bytes))

def sign(*paths: pathlib.Path) -> None:
    subprocess.run(
        [str(BUILDTOOLS_X64 / "signtool.exe"), "sign", "/fd", "SHA256",
         "/f", str(CERT_DIR / "testsign.pfx"), "/p", "testsign",
         *map(str, paths)],
        check=True,
    )


def main() -> None:
    global PKG_DIR
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=pathlib.Path, default=PKG_DIR)
    parser.add_argument("--reuse-driver", type=pathlib.Path,
                        help="Reuse an existing signed tfa9894.sys for a packaging-only update")
    args = parser.parse_args()
    PKG_DIR = args.output.resolve()
    if args.reuse_driver and args.reuse_driver.resolve() == PKG_DIR / "tfa9894.sys":
        parser.error("--reuse-driver must be outside the output directory")
    PKG_DIR.mkdir(parents=True, exist_ok=True)
    for old in ("tfa9894.sys", "tfa9894.cat", "tfa9894.inf", "tfa-volume-svc.exe", "manifest.json"):
        path = PKG_DIR / old
        if path.exists():
            path.unlink()

    if args.reuse_driver:
        shutil.copy2(args.reuse_driver, PKG_DIR / "tfa9894.sys")
    else:
        build_kernel()
        sign(PKG_DIR / "tfa9894.sys")

    subprocess.run([sys.executable, str(SRC_DIR / "volume-service/build.py"),
                    "--sdk-root", str(WDK_ROOT)], check=True)
    service = PKG_DIR / "tfa-volume-svc.exe"
    shutil.copy2(SRC_DIR / "volume-service/tfa-volume-svc.exe", service)
    sign(service)
    shutil.copy2(SRC_DIR / "tfa9894.inf", PKG_DIR / "tfa9894.inf")

    # Hash every final signed payload with Inf2Cat before signing the catalog.
    subprocess.run(
        [str(INF2CAT_EXE), "/driver:" + str(PKG_DIR), "/os:10_NI_ARM64,10_GE_ARM64", "/verbose"],
        check=True,
    )
    sign(PKG_DIR / "tfa9894.cat")

    # 5. Manifest
    manifest = {
        "offline_only": True,
        "phone_writes": False,
        "kernel_reused": bool(args.reuse_driver),
        "sys_iat": read_pe_iat(PKG_DIR / "tfa9894.sys"),
        "service_iat": read_pe_iat(service),
        "files": {},
    }
    for f in sorted(PKG_DIR.iterdir()):
        if f.is_file() and f.name != "manifest.json":
            data = f.read_bytes()
            manifest["files"][f.name] = {
                "bytes": len(data),
                "sha256": hashlib.sha256(data).hexdigest(),
            }
    (PKG_DIR / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
