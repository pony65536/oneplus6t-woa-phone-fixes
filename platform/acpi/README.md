# Fajita ACPI prerequisite

The TFA9894 package matches ACPI\SPBT3403. The existing fajita firmware must expose I2C5 and TFA0 before Windows can bind the driver. The current tested system uses the standalone 307-byte SSDT as `C:\Windows\System32\acpitabl.dat`.

- AML SHA256: `a8196be437d6856838fda1b31e4712a9d9377a929e36867194c43972f5a2da59`
- Source: `i2c5_tfa0_ssdt.asl`. Compile with ACPICA iASL (`iasl -p i2c5_tfa0_ssdt i2c5_tfa0_ssdt.asl`).
- Hardware: QUPv3 wrap0 SE4, physical address 0x00890000, IRQ 0x27D, I2C 0x34 at 400 kHz.

If the firmware already enumerates I2C5 and TFA0, keep its ACPI configuration. On an existing system with an ACPI override, inspect and back it up before making changes. The independent SSDT is a boot-time platform prerequisite and is not copied by tfa9894.inf. Merging it into the platform UEFI ACPI tables requires separate validation before deployment.
