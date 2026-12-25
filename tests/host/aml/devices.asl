// devices.asl - A machine whose SATA controller and clock only its tables name, as Parallels' does its controller: a
// second table for QEMU (tests/boot/platform_test.py, "acpi-disk"), which finds the controller that QEMU put on PCI.
// test_acpi_devices.c loads it too.
DefinitionBlock ("", "SSDT", 2, "COSMO", "DEVICES", 1)
{
    External (\_SB.PCI0, DeviceObj)
    Scope (\_SB.PCI0)
    {
        Device (SATX) // where QEMU's q35 has it
        {
            Name (_ADR, 0x001F0002)
            OperationRegion (PCIC, PCI_Config, 0, 0x100)
            Field (PCIC, DWordAcc, NoLock, Preserve) { , 32, CMND, 32, , 8, CLSS, 24, Offset (0x24), BAR5, 32 }
            Method (SEEK)
            {
                If (CLSS != 0x010601) { Return (0) }
                CMND |= 6 // memory, and its own access to memory
                \_SB.ABAR = BAR5 & 0xFFFFFFF0
                Return (1)
            }
        }
    }
    Scope (\_SB)
    {
        Name (ABAR, 0) // its registers' address
        Device (HDAC)
        {
            Name (_HID, "PRL4010")
            Name (_UID, 0)
            Name (_CLS, Package () { 0x01, 0x06, 0x01 })
            Method (_STA)
            {
                If (!ABAR) { \_SB.PCI0.SATX.SEEK () }
                If (ABAR) { Return (0x0F) }
                Return (0)
            }
            Method (_CRS, 0, Serialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0, 0x1000, REGS)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 16 } // slot 31's pin A
                })
                CreateDWordField (RBUF, REGS._BAS, MBAS)
                MBAS = ABAR
                Return (RBUF)
            }
        }
        Device (CLK0)
        {
            Name (_HID, "ACPI000E")
            // 2031-02-03 04:05:06 in a place that is two hours ahead of UTC
            Name (TIME, Buffer (16) { 0xEF, 0x07, 2, 3, 4, 5, 6, 1, 0, 0, 0x88, 0xFF, 0, 0, 0, 0 })
            Method (_GCP) { Return (4) }
            Method (_GRT) { Return (TIME) }
            Method (_SRT, 1) { TIME = Arg0 TIME [7] = 1 Return (0) }
        }
    }
}
