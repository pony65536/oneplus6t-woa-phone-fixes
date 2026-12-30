# OnePlus 6T (fajita) Windows 11 ARM64 音频全栈修复包

本项目收录针对 **OnePlus 6T（`fajita` / 骁龙 845）** 在 Windows 11 ARM64 下的音频驱动与声学补丁，仅包含**解决的问题说明、可复现补丁脚本/自研驱动包与一键回滚**。

> ⚠️ **风险提示**：包含自写测试签名驱动（`tfa9894.sys`）及对厂商二进制的本地补丁脚本，需在目标机开启测试模式（`bcdedit /set testsigning on`）；仓库内**不包含**高通/一加原厂私有二进制或私钥证书，使用风险自负。

---

## 解决了什么问题

| 模块 | 解决的问题 | 效果 |
|---|---|---|
| `drivers/` + `platform/acpi/` | 一加 6T 在 WOA 下**外放扬声器、顶部听筒、内置麦克风**长期无声/无法录音，且重枚举后音量图标显示红叉 | 打通 `QUAT_MI2S_RX -> TFA9894` 外放、听筒与 `Internal Microphone` 采集；KMDF 驱动自动维护引脚复用与空闲静音，原生 `TfaVolumeService` 自动同步系统音量/静音 |

---

## 组成组件

* `drivers/tfa9894/`：自研 KMDF 智能功放驱动 `tfa9894.sys`（绑定 `ACPI\SPBT3403`）及原生 ARM64 音量联动服务 `TfaVolumeService`（`pkg/` 内含 `2.0.0.2` 编译包）。
* `platform/acpi/`：TFA9894 的 ACPI SSDT 表（`i2c5_tfa0_ssdt.aml` / `.asl`）。
* `drivers/slotfix2/`、`drivers/micfix6/`、`drivers/acsp-winref-i2s/`、`drivers/acsp-mic1adc4/`：针对本机原厂音频驱动与 ACDB 的补丁生成脚本与 SHA256 校验（**不含原厂二进制**）。
* `drivers/miniport-trimwave2/`、`drivers/miniport-micin4/`：扬声器默认端点修复与内置麦克风端点配置 INF/CAT。

---

## 安装概要

1. 开启测试签名并准备自己的测试证书（导入至 `LocalMachine\Root` 与 `LocalMachine\TrustedPublishers`）：
   ```powershell
   bcdedit /set testsigning on
   ```
2. 部署 `platform/acpi/i2c5_tfa0_ssdt.aml` 到 `C:\Windows\System32\acpitabl.dat`（参考 `platform/acpi/README.md`）。
3. 使用你本机原厂 `qcauddev850.sys`、`qcaudminiport850.sys` 与 ACDB，按各目录 `build_*.py` 生成并签名扩展包（可通过环境变量 `WOA_ROOT` 指定工作目录）。
4. 在手机管理员 PowerShell 按顺序安装（`pnputil /add-driver <inf> /install`）：
   `Miniport-Fajita-NoBthSco-MicFix6` → `SlotFix2` → `ACSP-WinRef-I2S-Mic1ADC4` → `MicIn4` → `Speaker-Fajita-TrimWave2` → `drivers\tfa9894\pkg\tfa9894.inf`，随后重启。
5. 验证：重启登录后，声音设置中应同时出现并可正常使用 **扬声器**、**Internal Handset Speaker**（听筒）和 **Internal Microphone**（内置麦克风），且 `Get-Service TfaVolumeService` 为 `Running`。

---

## 一键回滚

在手机管理员 PowerShell 运行：
```powershell
.\tools\uninstall_audio_stack.ps1 -Reboot
```

---

## 许可与致谢
* 本仓库自写驱动、服务、脚本与文档采用 **MIT License**（见 `LICENSE`）。
* 寄存器协议参考与第三方组件声明见 `NOTICE`。
