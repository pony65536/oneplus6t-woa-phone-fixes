"""Build the native ARM64 volume service with Clang, LLD and the Windows SDK."""
from pathlib import Path
import argparse
import subprocess
import tempfile


def wsl_path(path):
    path = path.resolve()
    return "/mnt/" + path.drive[0].lower() + path.as_posix()[2:]


def main():
    root = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk-root", type=Path, default=root.parents[2] /
                        "woa-fajita-recovery/maintenance-tools/wdk-26100.6584")
    options = parser.parse_args()
    include = options.sdk_root / "microsoft.windows.sdk.cpp/c/Include/10.0.26100.0"
    libs = options.sdk_root / "microsoft.windows.sdk.cpp.arm64/c/um/arm64"
    with tempfile.TemporaryDirectory(prefix="tfa-volume-") as temporary:
        obj = wsl_path(Path(temporary) / "service.obj")
        compile_args = [
            "clang", "--target=aarch64-pc-windows-msvc", "-c", "-O2",
            "-Wall", "-Wextra", "-Werror", "-Wno-invalid-token-paste", "-fms-extensions",
            "-fms-compatibility", "-fno-stack-protector", "-ffreestanding",
            "-funwind-tables",
            "-D_ARM64_", "-D_WIN64", "-D_WIN32_WINNT=0x0A00",
        ]
        for folder in ("um", "shared", "winrt"):
            compile_args += ["-isystem", wsl_path(include / folder)]
        compile_args += ["-isystem", wsl_path(options.sdk_root /
                         "microsoft.windows.wdk.arm64/c/Include/10.0.26100.0/km/crt")]
        compile_args += [wsl_path(root / "tfa-volume-svc.c"), "-o", obj]
        subprocess.run(["wsl", "--exec", *compile_args], check=True)
        link_args = [
            "lld-link", "/entry:mainCRTStartup", "/subsystem:console",
            "/machine:arm64", "/nodefaultlib", "/brepro", "/out:" + wsl_path(root / "tfa-volume-svc.exe"),
            obj,
        ]
        for name in ("kernel32.Lib", "AdvAPI32.Lib", "Ole32.Lib", "Uuid.Lib", "User32.Lib"):
            link_args.append(wsl_path(libs / name))
        subprocess.run(["wsl", "--exec", *link_args], check=True)


if __name__ == "__main__":
    main()
