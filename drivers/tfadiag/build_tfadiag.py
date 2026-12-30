import os
"""Reproducible PC-side build for tfadiag ARM64 diagnostic package (based on spbprobe34 build_all.py)."""

import hashlib
import json
import pathlib
import shutil
import struct
import subprocess

ROOT = pathlib.Path(os.environ.get("WOA_ROOT", ".")).resolve()
WDK_ROOT = ROOT / "maintenance-tools" / "wdk-26100.6584"
IASL_EXE = ROOT / "maintenance-tools" / "acpica-20251212" / "iasl.exe"
BUILDTOOLS_X64 = (
    WDK_ROOT / "microsoft.windows.sdk.buildtools" / "bin" / "10.0.26100.0" / "x64"
)
PROBE_DIR = pathlib.Path(__file__).resolve().parent
AUDIO_DIR = ROOT / "driver-research" / "audio-20261218"
PKG_DIR = PROBE_DIR / "pkg"
CERT_DIR = ROOT / "driver-research" / "audio-20261218" / "spb-tfa9894-id-probe" / "cert"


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


def main() -> None:
    PKG_DIR.mkdir(parents=True, exist_ok=True)
    CERT_DIR.mkdir(parents=True, exist_ok=True)

    wdk_c = WDK_ROOT / "microsoft.windows.wdk.arm64" / "c"
    sdk_c = WDK_ROOT / "microsoft.windows.sdk.cpp" / "c"
    sdk_arm64_c = WDK_ROOT / "microsoft.windows.sdk.cpp.arm64" / "c"

    w_wdk = wsl_path(wdk_c)
    w_sdk = wsl_path(sdk_c)
    w_sdk_arm64 = wsl_path(sdk_arm64_c)
    w_pkg = wsl_path(PKG_DIR)
    w_sys_src = wsl_path(PROBE_DIR / "tfadiag.c")
    w_cli_src = wsl_path(PROBE_DIR / "tfadiag_cli.c")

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
                        f"'{w_sys_src}' -o /tmp/tfadiag.obj"
                    ),
                    (
                        "python3 -c \""
                        "import struct; p='/tmp/tfadiag.obj'; b=bytearray(open(p,'rb').read()); "
                        "ns,opt=struct.unpack_from('<H',b,2)[0],struct.unpack_from('<H',b,16)[0]; "
                        "off=20+opt; "
                        "[struct.pack_into('<I',b,off+i*40+36,struct.unpack_from('<I',b,off+i*40+36)[0]|0x80000000) "
                        "for i in range(ns) if b[off+i*40:off+i*40+8].rstrip(b'\\x00')==b'.data']; "
                        "open(p,'wb').write(b)\""
                    ),
                    (
                        "lld-link /DRIVER /SUBSYSTEM:NATIVE,10.0 /MACHINE:ARM64 "
                        "/NODEFAULTLIB /ENTRY:FxDriverEntry /TSAWARE:NO /MERGE:.impcall=.rdata "
                        f"/OUT:'{w_pkg}/tfadiag.sys' /tmp/tfadiag.obj "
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
    sys_path = PKG_DIR / "tfadiag.sys"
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

    # 2. Compile and link CRT-free ARM64 CLI (tfadiag_cli.exe)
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
                        "-fno-stack-protector -D_ARM64_ -D_WIN64 -DWIN32_LEAN_AND_MEAN "
                        "-DNTDDI_VERSION=0x0A00000C -D_WIN32_WINNT=0x0A00 "
                        f"-isystem '{w_wdk}/Include/10.0.26100.0/km/crt' "
                        f"-isystem '{w_sdk}/Include/10.0.26100.0/shared' "
                        f"-isystem '{w_sdk}/Include/10.0.26100.0/um' "
                        f"'{w_cli_src}' -o /tmp/tfadiag_cli.obj"
                    ),
                    (
                        "lld-link /SUBSYSTEM:CONSOLE,10.0 /MACHINE:ARM64 "
                        "/NODEFAULTLIB /ENTRY:mainCRTStartup "
                        f"/OUT:'{w_pkg}/tfadiag_cli.exe' /tmp/tfadiag_cli.obj "
                        f"'{w_sdk_arm64}/um/arm64/kernel32.Lib'"
                    ),
                ]
            ),
        ],
        check=True,
    )

    # 4. Copy INF, generate catalog via makecat, and test-sign .sys / .cat / .exe
    shutil.copy2(PROBE_DIR / "tfadiag.inf", PKG_DIR / "tfadiag.inf")
    
    cdf_path = PKG_DIR / "tfadiag.cdf"
    cdf_path.write_text(
        "\n".join(
            [
                "[CatalogHeader]",
                "Name=tfadiag.cat",
                f"ResultDir={PKG_DIR}",
                "CatalogVersion=2",
                "HashAlgorithms=SHA256",
                "ATTR1=0x10010001:OSAttr:2:10.0",
                "HWID1=acpi\\spbt3403",
                "",
                "[CatalogFiles]",
                f"<HASH>tfadiag.inf={PKG_DIR / 'tfadiag.inf'}",
                f"<HASH>tfadiag.sys={PKG_DIR / 'tfadiag.sys'}",
                "",
            ]
        ),
        encoding="ascii",
    )
    subprocess.run(
        [str(BUILDTOOLS_X64 / "makecat.exe"), "-v", str(cdf_path)],
        check=True,
    )
    cdf_path.unlink()

    subprocess.run(
        [
            str(BUILDTOOLS_X64 / "signtool.exe"),
            "sign",
            "/fd",
            "SHA256",
            "/f",
            str(CERT_DIR / "testsign.pfx"),
            "/p",
            "testsign",
            str(PKG_DIR / "tfadiag.sys"),
            str(PKG_DIR / "tfadiag.cat"),
            str(PKG_DIR / "tfadiag_cli.exe"),
        ],
        check=True,
    )

    manifest = {
        "offline_only": True,
        "phone_writes": False,
        "sys_iat": read_pe_iat(PKG_DIR / "tfadiag.sys"),
        "cli_iat": read_pe_iat(PKG_DIR / "tfadiag_cli.exe"),
        "files": {},
    }
    for f in sorted(PKG_DIR.iterdir()):
        if f.is_file() and f.name != "manifest.json":
            data = f.read_bytes()
            manifest["files"][f.name] = {
                "bytes": len(data),
                "sha256": hashlib.sha256(data).hexdigest(),
            }
    (PKG_DIR / "manifest.json").write_text(
        json.dumps(manifest, indent=2), encoding="utf-8"
    )
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
