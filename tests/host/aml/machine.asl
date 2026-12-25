// machine.asl - Registers of a made-up machine (tests/host/test_aml.c, "hardware"): PCI settings behind a bridge, an
// address that a method computes, an embedded controller that nothing here drives, and the firmware's lock.
DefinitionBlock ("", "DSDT", 2, "COSMO", "MACHINE", 1)
{
    Name (REGS, 0)
    Scope (\_SB)
    {
        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_BBN, 0)
            Name (_ADR, 0)
            OperationRegion (HOST, PCI_Config, 0x40, 0x10)
            Field (HOST, DWordAcc, NoLock, Preserve) { HREG, 32 }
            Device (LPC0)
            {
                Name (_ADR, 0x001F0002)
                OperationRegion (PCFG, PCI_Config, 0x60, 0x10)
                Field (PCFG, ByteAcc, NoLock, Preserve) { PRTA, 8, PRTB, 8, , 4, PRTC, 12 }
                Device (KBD0)
                {
                    Name (_HID, EisaId ("PNP0303"))
                    OperationRegion (KCFG, PCI_Config, 0x70, 4)
                    Field (KCFG, AnyAcc, NoLock, Preserve) { KREG, 16 }
                }
            }
            Device (BRG0)
            {
                Method (_ADR) { Return (0x00020000) }
                Device (NIC0)
                {
                    Name (_ADR, 0x00030001)
                    OperationRegion (NCFG, PCI_Config, 0, 0x40)
                    Field (NCFG, WordAcc, NoLock, Preserve) { NVID, 16, NDID, 16 }
                }
            }
            Method (_REG, 2) { REGS = (Arg0 << 8) | Arg1 }
        }
    }
    Method (BASE) { Return (0x100000 + 0x200) }
    OperationRegion (DYNA, SystemMemory, BASE (), 0x100)
    Field (DYNA, QWordAcc, Lock, Preserve) { LONG, 64, PART, 12, REST, 52 }
    OperationRegion (IO80, SystemIO, 0x80, 4)
    Field (IO80, ByteAcc, NoLock, WriteAsOnes) { POST, 8, BITS, 3 }
    Field (IO80, ByteAcc, NoLock, WriteAsZeros) { Offset (2), BITZ, 3 }
    OperationRegion (ECR0, EmbeddedControl, 0, 0xFF)
    Field (ECR0, ByteAcc, NoLock, Preserve) { ECRB, 8 }
    OperationRegion (WALL, SystemMemory, 0xFEE00000, 0x100)
    Field (WALL, DWordAcc, NoLock, Preserve) { WREG, 32 }

    Method (GETS)
    {
        Local0 = Package (6) {}
        Local0 [0] = \_SB.PCI0.HREG
        Local0 [1] = \_SB.PCI0.LPC0.PRTA
        Local0 [2] = \_SB.PCI0.LPC0.PRTC
        Local0 [3] = \_SB.PCI0.LPC0.KBD0.KREG
        Local0 [4] = \_SB.PCI0.BRG0.NIC0.NVID
        Local0 [5] = \_SB.PCI0.BRG0.NIC0.NDID
        Return (Local0)
    }
    Method (SETS)
    {
        \_SB.PCI0.LPC0.PRTB = 0x0B
        \_SB.PCI0.LPC0.PRTC = 0xABC
        \_SB.PCI0.BRG0.NIC0.NDID = 0x1234
        LONG = 0x1122334455667788
        PART = 0xABC
        POST = 0x55
        BITS = 2
        BITZ = 2
    }
    Method (WAKE) { Notify (\_SB.PCI0.LPC0, 0x80) }
    Method (NOEC) { Return (ECRB) }
    Method (WALR) { Return (WREG) }
    Method (NAPS, 1) { Sleep (100) Stall (50) Return (Arg0) }
    Method (GLCK) { Acquire (\_GL, 0xFFFF) Local0 = LONG Release (\_GL) Return (Local0) }
    Method (LEFT) { Acquire (\_GL, 0xFFFF) Return (One) }
}
