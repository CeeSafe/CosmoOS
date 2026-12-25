// power.asl - What a machine's own preparation for being turned off looks like, as a second table for QEMU
// (tests/boot/platform_test.py, "acpi-prepare"): it and a device's start say so on the first serial port. test_aml.c
// loads it too.
DefinitionBlock ("", "SSDT", 2, "COSMO", "POWER", 1)
{
    OperationRegion (COM1, SystemIO, 0x3F8, 8)
    Field (COM1, ByteAcc, NoLock, Preserve) { DATA, 8 }
    Method (SAY, 1, Serialized)
    {
        Name (AT, 0)
        Local0 = ToBuffer (Arg0)
        While (LLess (AT, SizeOf (Local0) - 1))
        {
            DATA = DerefOf (Local0 [AT])
            Stall (100)
            AT++
        }
    }
    Name (UPS, 0)
    Scope (\_SB)
    {
        Device (AAA0)
        {
            Name (_HID, "COSM0001")
            Method (_STA) { Return (0x0F) }
            Method (_INI) { \UPS = 7 \SAY ("\r\naml: AAA0 starts\r\n") }
        }
        Device (AAB0)
        {
            Name (_HID, "COSM0002")
            Method (_STA) { Return (0) }
            Method (_INI) { \SAY ("\r\naml: AAB0 is not there and starts\r\n") }
            Device (AAC0)
            {
                Name (_HID, "COSM0003")
                Method (_INI) { \SAY ("\r\naml: AAC0 is under what is not there and starts\r\n") }
            }
        }
    }
    Method (\_PTS, 1)
    {
        If (LAnd (LEqual (Arg0, 5), LEqual (UPS, 7))) { SAY ("\r\naml: ready to be turned off\r\n") }
        Else { SAY ("\r\naml: _PTS with something else\r\n") }
    }
}
