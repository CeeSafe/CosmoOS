// board.asl - A made-up machine's devices and events (tests/host/test_acpi_devices.c): general-purpose events, a generic
// event device, pins, a power button, and a device each that is absent, not coherent, or like another.
DefinitionBlock ("", "DSDT", 2, "COSMO", "BOARD", 1)
{
    Name (LAST, 0) // what ran last, and how many did
    Name (RUNS, 0)
    Method (NOTE, 1) { LAST = Arg0 RUNS++ }
    Scope (\_GPE)
    {
        Method (_L02) { NOTE (0x102) }
        Method (_E1F) { NOTE (0x11F) }
        Method (_L07) { NOTE (0x107) } // wakes the machine, no more: LID0's _PRW
        Method (_L33) { NOTE (0x133) } // no such event on this machine
        Method (XL04) { NOTE (0x104) }
    }
    Scope (\_SB)
    {
        Device (PCI0) { Name (_HID, EisaId ("PNP0A08")) Name (_BBN, 0) }
        Device (PWRB) { Name (_HID, EisaId ("PNP0C0C")) }
        Device (LID0) { Name (_HID, EisaId ("PNP0C0D")) Name (_PRW, Package () { 7, 3 }) }
        Device (GED0)
        {
            Name (_HID, "ACPI0013")
            Name (_CRS, ResourceTemplate ()
            {
                Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive) { 41 }
                Interrupt (ResourceConsumer, Level, ActiveLow, Exclusive) { 42 }
            })
            Method (_EVT, 1)
            {
                NOTE (0x200 + Arg0)
                If (Arg0 == 42) { Notify (PWRB, 0x80) }
            }
        }
        Device (GPO0)
        {
            Name (_HID, "ARMH0061")
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x09030000, 0x1000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 39 }
            })
            Name (_AEI, ResourceTemplate ()
            {
                GpioInt (Edge, ActiveHigh, Exclusive, PullUp, 0, "GPO0", 0) { 3 }
                GpioInt (Level, ActiveLow, Exclusive, PullUp, 0, "GPO0", 0) { 5 }
                GpioInt (Edge, ActiveHigh, Exclusive, PullUp, 0, "GPO0", 0) { 6 } // no method
            })
            Method (_E03) { NOTE (0x303) Notify (PWRB, 0x80) }
            Method (_L05) { NOTE (0x305) }
        }
        Device (UAR0)
        {
            Name (_HID, EisaId ("PNP0501"))
            Name (_CID, Package () { "COSM0501", EisaId ("PNP0500") })
            Name (_CRS, ResourceTemplate ()
            {
                IO (Decode16, 0x3F8, 0x3F8, 1, 8)
                IRQNoFlags () { 4 }
                IRQ (Level, ActiveLow, Shared) { 9 }
            })
        }
        Device (UAR1) { Name (_HID, EisaId ("PNP0501")) }
        Device (GONE)
        {
            Name (_HID, "COSM0009")
            Method (_STA) { Return (0) }
            Device (SUBD) { Name (_HID, "COSM000A") }
        }
        Device (BUSX)
        {
            Name (_HID, "ACPI0004")
            Name (_CCA, 0)
            Device (SATY) { Name (_HID, "COSM000B") Name (_CLS, Package () { 1, 6, 1 }) }
        }
        Device (CLSO) // a class and no id
        {
            Name (_ADR, 0)
            Name (_CLS, Package () { 0x0C, 0x03, 0x30 })
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                             0, 0x880000000, 0x88000FFFF, 0, 0x10000)
                DWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                             0, 0xFE000000, 0xFE0000FF, 0, 0x100)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 50, 51 }
            })
        }
    }
}
