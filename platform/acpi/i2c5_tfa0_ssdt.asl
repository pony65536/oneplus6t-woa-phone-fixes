/*
 * I2C5/TFA0 SSDT — originally developed as a diagnostic ACPI table; the 307-byte compiled table was deployed and validated on fajita.
 *
 * Target: OnePlus 6T (fajita, SDM845) Windows 11 ARM64
 * Scope : Add missing \_SB.I2C5 (QUPv3 wrap0 SE4, 0x00890000, SPI 605 -> INTID 0x27D)
 *         and read-only SpbTestTool / TFA9894 placeholder peripheral node on 0x34.
 *
 * Evidence sources:
 *   - stock fajita DTB (current-partition-snapshot-after-update/boot_b.img):
 *       /soc/i2c@890000: reg=<0x890000 0x4000>, interrupts=<0 605 0> (INTID 637 = 0x27D)
 *       /soc/i2c@890000/tfa98xx@34: compatible="nxp,tfa9894", reg=<0x34>, reset-gpio=<&tlmm 69 0>
 *   - phone live DSDT (\_SB.PEP0):
 *       \_SB.I2C5 PEP entry already present (gcc_qupv3_wrap0_s4_clk = 19.2 MHz, TLMM GPIO 89/90)
 *   - phone-qci2c850.sys (1.0.10730.0) disassembly:
 *       Missing HKLM\...\Parameters\Instance\<UID> safely falls back to OpMode=0 (FIFO),
 *       which only consumes mapped SE MMIO, SE IRQ, and PEP clocks/pins without QGP0/QGP1.
 *       Using _UID = 0x05 matches Device(I2C5) and runs in FIFO mode identically to IC13 (_UID 0x0D);
 *       alternatively _UID = 0x06 matches phone-oem7.inf Instance\6 (GPII=0, OpMode=0, QUPType=0).
 */
DefinitionBlock ("", "SSDT", 2, "WOAFAJ", "I2C5TFA0", 0x00000001)
{
    External (_SB_.PEP0, DeviceObj)
    External (_SB_.GIO0, DeviceObj)
    External (_SB_.PSUB, DeviceObj)

    Scope (\_SB)
    {
        Device (I2C5)
        {
            Name (_HID, "QCOM0220")
            Alias (\_SB.PSUB, _SUB)
            Name (_UID, 0x05)
            Name (_DEP, Package (0x01)
            {
                \_SB.PEP0
            })
            Name (_CCA, Zero)

            Method (_CRS, 0, Serialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite,
                        0x00890000,         // QUPv3 Wrap 0 SE4 physical base
                        0x00004000,         // 16 KiB register window
                        )
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                    {
                        0x0000027D,         // GIC SPI 605 + 32 = INTID 637 (0x27D)
                    }
                })
                Return (RBUF)
            }
        }

        /*
         * Diagnostic slave node for a restricted I2C probe (address 0x34, 400 kHz).
         * Intentionally omits GPIO 69 (0x0045) GpioIo output until reset polarity and
         * board power-rail sequencing are verified; do not deploy generic SpbTestTool
         * without restricting IOCTLs to fixed 0x34 reg 0x03 (2-byte ID) read-only.
         */
        Device (TFA0)
        {
            Name (_HID, "SPBT3403")
            Name (_UID, One)
            Name (_DEP, Package (0x02)
            {
                \_SB.I2C5,
                \_SB.GIO0
            })

            Method (_CRS, 0, Serialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    I2cSerialBusV2 (0x0034, ControllerInitiated, 0x00061A80,
                        AddressingMode7Bit, "\\_SB.I2C5",
                        0x00, ResourceConsumer, , Exclusive,
                        )
                })
                Return (RBUF)
            }
        }
    }
}

/*
 * Reference note (NOT active in this SSDT; requires DSDT APCC merge if QUAT_MI2S_RX
 * is later driven via Windows ADSP/AUDD instead of a standalone driver):
 *
 * In Qualcomm sdm845 audio_resources.asl, \_SB.ADSP.SLM1.ADCM.AUDD PEP COMPONENT 0x0D (13)
 * configures QUAD MI2S RX TLMMGPIOs (func 1 in FSTATE 0, GPIO sleep in FSTATE 1):
 *   - GPIO 61 (0x3D): QUA_MI2S_DATA1
 *   - GPIO 58 (0x3A): QUA_MI2S_SCLK
 *   - GPIO 59 (0x3B): QUA_MI2S_WS
 *   - GPIO 57 (0x39): QUA_MI2S_MCLK
 * In current fajita/DSDT.dsl and live phone-saved.dsl, AUDD COMPONENT 0x0D and 0x0E are empty stubs.
 */
