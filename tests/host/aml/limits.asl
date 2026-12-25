// limits.asl - Programs that do what no firmware should, one a method (tests/host/test_aml.c, "limits").
DefinitionBlock ("", "DSDT", 2, "COSMO", "LIMITS", 1)
{
    Name (NUM, 0)
    Name (TXT, "0123456789abcdef")
    Name (BUF, Buffer (4) { 1, 2, 3, 4 })
    Name (PKG, Package (2) { 1, 2 })
    Name (NEXT, 5)
    External (GONE, MethodObj)
    External (LOST, IntObj)
    OperationRegion (MEM0, SystemMemory, 0x100000, 0x10)
    Field (MEM0, ByteAcc, NoLock, Preserve) { Offset (0x0F), LAST, 8 }
    OperationRegion (MEM1, SystemMemory, 0x100000, NUM + 8)
    Field (MEM1, DWordAcc, NoLock, Preserve) { Offset (0x06), OVER, 32 }

    Method (EVER) { While (One) { NUM++ } }
    Method (SELF, 1) { Return (SELF (Arg0 + 1)) }
    Method (NAPS) { While (One) { Sleep (3000) } }
    Method (LONG) { Sleep (0xFFFFFFFF) }
    Method (GROW)
    {
        Local0 = "0123456789abcdef"
        While (One) { Local0 = Concatenate (Local0, Local0) }
    }
    Method (HUGE) { Return (Buffer (0x7FFFFFFFFFFF) {}) }
    Method (MANY)
    {
        Local0 = Package (200) {}
        Local1 = 0
        While (One)
        {
            Local2 = Package (200) {}
            Local2 [0] = Local0
            Local0 = Local2
            Local1++
        }
    }
    Method (DEEP) { Return (((((((((((((((((((((((((((((((((((((NUM + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) + 1) }
    Method (DIVZ) { Local0 = 0 Return (5 / Local0) }
    Method (NONE) { If (NEXT == 0) { Local3 = 1 } Return (Local3 + 1) }
    Method (MISS) { Return (GONE ()) }
    Method (MISN) { Return (LOST) }
    Method (PAST) { Local0 = 4 Return (DerefOf (BUF [Local0])) }
    Method (PASP) { Local0 = 2 Return (DerefOf (PKG [Local0])) }
    Method (PASR) { Return (OVER) }
    Method (KIND) { Local0 = PKG Return (Local0 + 1) }
    Method (FATL) { Fatal (1, 2, 3) }
    Method (RING)
    {
        Local0 = Package (1) {}
        Local1 = RefOf (Local0)
        Local0 [0] = Local1
        Return (Local0)
    }
    Method (FINE) { NEXT++ Return (NEXT) }
}
