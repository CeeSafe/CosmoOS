/* ops.asl - What test_aml.c runs: every operator, against what ACPICA's own interpreter answers (tools/aml-cases.py).
 * MAIN gives how many checks failed; LAST has the first eight that did. */
DefinitionBlock ("", "DSDT", 2, "COSMO", "OPS", 1)
{
    Name (BAD, 0)
    Name (LAST, Package (8) {})
    Name (N64, 0x1122334455667788)
    Name (STR0, "hello")
    Name (BUF0, Buffer () { 1, 2, 3, 4, 5, 6, 7, 8, 9 })
    Name (PKG0, Package () { 1, "two", Buffer () { 3 }, Package () { 4, 5 }, N64, LATE, 7 })
    Name (LATE, 0x66)

    Method (IS, 3)
    {
        If (LNotEqual (Arg1, Arg2))
        {
            If (LLess (BAD, 8)) { Store (Arg0, LAST [BAD]) }
            Increment (BAD)
        }
    }

    Method (ARIT)
    {
        IS (1, Add (3, 4), 7)
        IS (2, Add (Ones, 1), 0)
        IS (3, Subtract (3, 4), 0xFFFFFFFFFFFFFFFF)
        IS (4, Multiply (0x100000000, 0x100000001), 0x100000000)
        Local0 = 0
        Local1 = 0
        Divide (100, 7, Local0, Local1)
        IS (5, Local0, 2)
        IS (6, Local1, 14)
        IS (7, Mod (100, 7), 2)
        IS (8, ShiftLeft (1, 63), 0x8000000000000000)
        IS (9, ShiftRight (0x8000000000000000, 63), 1)
        IS (10, And (0xFF, 0x3C), 0x3C)
        IS (11, Or (0xF0, 0x0F), 0xFF)
        IS (12, XOr (0xFF, 0x0F), 0xF0)
        IS (13, NAnd (0xF, 0x3), 0xFFFFFFFFFFFFFFFC)
        IS (14, NOr (0xF0, 0x0F), 0xFFFFFFFFFFFFFF00)
        IS (15, Not (0), Ones)
        IS (16, FindSetLeftBit (0x90), 8)
        IS (17, FindSetRightBit (0x90), 5)
        IS (18, FindSetLeftBit (0), 0)
        IS (19, FromBCD (0x1234), 1234)
        IS (20, ToBCD (1234), 0x1234)
        Local2 = 5
        Local2++
        IS (21, Local2, 6)
        Local2--
        Local2--
        IS (22, Local2, 4)
        IS (23, ShiftLeft (3, 63), 0x8000000000000000)
    }

    Method (LOGI)
    {
        IS (30, LAnd (1, 2), Ones)
        IS (31, LAnd (1, 0), 0)
        IS (32, LOr (0, 0), 0)
        IS (33, LOr (0, 4), Ones)
        IS (34, LNot (0), Ones)
        IS (35, LLess (1, 2), Ones)
        IS (36, LGreater (1, 2), 0)
        IS (37, LEqual ("abc", "abc"), Ones)
        IS (38, LLess ("abc", "abd"), Ones)
        IS (39, LGreater ("abcd", "abc"), Ones)
        IS (40, LEqual (Buffer () { 1, 2 }, Buffer () { 1, 2 }), Ones)
        IS (41, LLess (Buffer () { 1, 2 }, Buffer () { 1, 2, 0 }), Ones)
        IS (42, LLessEqual (2, 2), Ones)
        IS (43, LGreaterEqual (1, 2), 0)
    }

    Method (LOOP)
    {
        Local0 = 0
        Local1 = 0
        While (LLess (Local0, 10))
        {
            Local0++
            If (LEqual (Local0, 3)) { Continue }
            If (LEqual (Local0, 8)) { Break }
            Local1 += Local0
        }
        IS (50, Local0, 8)
        IS (51, Local1, 25)
        Local2 = 0
        If (LEqual (Local0, 1)) { Local2 = 1 }
        ElseIf (LEqual (Local0, 8)) { Local2 = 2 }
        Else { Local2 = 3 }
        IS (52, Local2, 2)
        If (LEqual (Local0, 8)) { Local2 = 4 }
        Else { Local2 = 5 }
        IS (53, Local2, 4)
        Switch (ToInteger (Local1))
        {
            Case (24) { Local2 = 24 }
            Case (25) { Local2 = 25 }
            Default { Local2 = 0 }
        }
        IS (54, Local2, 25)
        Local3 = 0
        Local0 = 0
        While (LLess (Local0, 3))
        {
            Local1 = 0
            While (One)
            {
                If (LEqual (Local1, 2)) { Break }
                Local1++
                Local3++
            }
            Local0++
        }
        IS (55, Local3, 6)
    }

    Method (TEXT)
    {
        IS (60, SizeOf (STR0), 5)
        IS (61, SizeOf (BUF0), 9)
        IS (62, SizeOf (PKG0), 7)
        IS (63, Concatenate ("ab", "cd"), "abcd")
        IS (64, Concatenate (Buffer () { 1 }, Buffer () { 2, 3 }), Buffer () { 1, 2, 3 })
        IS (65, Concatenate (1, 2), Buffer () { 1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0 })
        IS (66, Concatenate ("n", 0x1F), "n000000000000001F")
        IS (67, Mid ("abcdef", 2, 3), "cde")
        IS (68, Mid ("abcdef", 4, 9), "ef")
        IS (69, Mid (Buffer () { 1, 2, 3 }, 1, 1), Buffer () { 2 })
        IS (70, ToInteger ("0x1F"), 31)
        IS (71, ToInteger ("31"), 31)
        IS (72, ToInteger (Buffer () { 0x34, 0x12 }), 0x1234)
        IS (73, ToHexString (0xAB), "00000000000000AB")
        IS (74, ToDecimalString (1234), "1234")
        IS (75, ToHexString (Buffer () { 1, 0xAB }), "0x01,0xAB")
        IS (76, ToDecimalString (Buffer () { 1, 200 }), "1,200")
        IS (77, ToString (Buffer () { 0x61, 0x62, 0, 0x63 }), "ab")
        IS (78, ToString (Buffer () { 0x61, 0x62, 0x63 }, 2), "ab")
        IS (79, ToBuffer (0x1234), Buffer () { 0x34, 0x12, 0, 0, 0, 0, 0, 0 })
        IS (80, ToBuffer ("ab"), Buffer () { 0x61, 0x62, 0 })
        IS (81, Add ("1F", 1), 0x20)
        IS (82, ToDecimalString (0), "0")
        IS (83, ObjectType (STR0), 2)
        IS (84, ObjectType (N64), 1)
        IS (85, ObjectType (PKG0), 4)
        IS (86, ObjectType (ARIT), 8)
        IS (87, ObjectType (\_SB), 6)
        IS (88, Add (Buffer () { 0x10, 0x01 }, 1), 0x111)
    }

    Method (PACK, 0, Serialized)
    {
        IS (90, DerefOf (Index (PKG0, 0)), 1)
        IS (91, DerefOf (Index (PKG0, 1)), "two")
        IS (92, DerefOf (Index (DerefOf (Index (PKG0, 3)), 1)), 5)
        IS (93, DerefOf (Index (PKG0, 4)), N64)
        IS (94, DerefOf (Index (PKG0, 5)), 0x66)
        Local0 = PKG0
        Local0 [0] = 77
        IS (95, DerefOf (Local0 [0]), 77)
        IS (96, DerefOf (PKG0 [0]), 1)
        PKG0 [6] = 78
        IS (97, DerefOf (PKG0 [6]), 78)
        Local1 = Buffer (4) { 1, 2 }
        IS (98, DerefOf (Local1 [1]), 2)
        Local1 [3] = 0x1FF
        IS (99, Local1, Buffer () { 1, 2, 0, 0xFF })
        Local2 = RefOf (Local1)
        IS (100, SizeOf (DerefOf (Local2)), 4)
        Name (VARP, Package (Add (1, 2)) { 1 })
        IS (101, SizeOf (VARP), 3)
        IS (102, Match (Package () { 1, 3, 5, 7 }, MEQ, 5, MTR, 0, 0), 2)
        IS (103, Match (Package () { 1, 3, 5, 7 }, MGT, 1, MLT, 7, 2), 2)
        IS (104, Match (Package () { 1, 3, 5, 7 }, MEQ, 4, MTR, 0, 0), Ones)
        Local3 = "abc"
        IS (105, DerefOf (Local3 [1]), 0x62)
        CopyObject (PKG0, Local4)
        IS (106, SizeOf (Local4), 7)
        Local5 = PKG0 [2]
        IS (107, DerefOf (Local5), Buffer () { 3 })
        IS (108, CondRefOf (NONE, Local6), 0)
        IS (109, CondRefOf (LATE, Local6), Ones)
        IS (110, DerefOf (Local6), 0x66)
    }

    Method (PASS, 2)
    {
        Arg0 = 9
        Arg1 = 10
        Return (Add (Arg0, Arg1))
    }
    Name (OUTR, 1)
    Method (VREF, 1) { Arg0 = 0x55 }
    Method (FACT, 1)
    {
        If (LLess (Arg0, 2)) { Return (1) }
        Return (Multiply (Arg0, FACT (Subtract (Arg0, 1))))
    }
    Method (TEMP, 0, Serialized)
    {
        Name (TMP0, 5)
        Name (TMP1, Buffer () { 1, 2, 3 })
        TMP0++
        Return (Add (TMP0, SizeOf (TMP1)))
    }
    Method (GIVB) { Return (Buffer () { 7, 8 }) }
    Method (CALL)
    {
        Local0 = 1
        Local1 = 2
        IS (120, PASS (Local0, Local1), 0x13)
        IS (121, Local0, 1)
        VREF (RefOf (Local0))
        IS (122, Local0, 0x55)
        VREF (RefOf (OUTR))
        IS (123, OUTR, 0x55)
        IS (124, FACT (10), 3628800)
        IS (125, TEMP (), 9)
        IS (126, TEMP (), 9)
        IS (128, DerefOf (GIVB () [1]), 8)
        IS (129, \_OSI ("Windows 2009"), Ones)
        IS (130, \_OSI ("Some other"), 0)
        IS (131, _REV, 2)
    }

    OperationRegion (MEMR, SystemMemory, 0x100000, 0x100)
    Field (MEMR, ByteAcc, NoLock, Preserve)
    {
        FB0, 8,
        FB1, 4,
        FB2, 3,
        FB3, 9,
        Offset (0x10),
        FW0, 16,
        FD0, 32,
        FQ0, 64,
        Offset (0x20),
        FBIG, 128,
        Offset (0x40),
        FBIT, 1,
        , 6,
        FBI2, 1
    }
    Field (MEMR, DWordAcc, NoLock, WriteAsZeros)
    {
        Offset (0x50),
        WZ0, 8,
        WZ1, 8
    }
    Field (MEMR, DWordAcc, NoLock, Preserve)
    {
        Offset (0x50),
        WZA, 32
    }
    Field (MEMR, WordAcc, NoLock, WriteAsOnes)
    {
        Offset (0x54),
        WO0, 4
    }
    Field (MEMR, AnyAcc, NoLock, Preserve)
    {
        Offset (0x54),
        WOA, 32,
        AN0, 5,
        AN1, 30
    }
    OperationRegion (PORT, SystemIO, 0x70, 4)
    Field (PORT, ByteAcc, NoLock, Preserve) { IDXR, 8, DATR, 8 }
    IndexField (IDXR, DATR, ByteAcc, NoLock, Preserve)
    {
        Offset (0x05),
        CM05, 8,
        CM06, 4,
        CM07, 12
    }
    Field (PORT, ByteAcc, NoLock, Preserve) { Offset (2), BNK, 8, BV, 8 }
    BankField (PORT, BNK, 3, ByteAcc, NoLock, Preserve) { Offset (3), BNKD, 8 }

    Method (REGS)
    {
        FB0 = 0x12
        IS (140, FB0, 0x12)
        FB1 = 0xA
        FB2 = 5
        FB3 = 0x1AB
        IS (141, FB1, 0xA)
        IS (142, FB2, 5)
        IS (143, FB3, 0x1AB)
        FW0 = 0x1234
        FD0 = 0xAABBCCDD
        FQ0 = 0x1122334455667788
        IS (144, FW0, 0x1234)
        IS (145, FD0, 0xAABBCCDD)
        IS (146, FQ0, 0x1122334455667788)
        FBIG = Buffer () { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 }
        IS (147, FBIG, Buffer () { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 })
        FBIG = 0x55
        IS (148, FBIG, Buffer (16) { 0x55 })
        FBI2 = 0
        FBIT = 1
        IS (149, FBIT, 1)
        IS (150, FBI2, 0)
        FBI2 = 1
        IS (151, FBIT, 1)
        WZA = 0xFFFFFFFF
        WZ1 = 0x12
        IS (152, WZA, 0x1200)
        WOA = 0
        WO0 = 2
        IS (153, WOA, 0xFFF2)
        AN0 = 0x15
        AN1 = 0x2AAAAAAA
        IS (154, AN0, 0x15)
        IS (155, AN1, 0x2AAAAAAA)
    }
    Method (BUFS, 0, Serialized)
    {
        Name (BF, Buffer (16) {})
        CreateByteField (BF, 0, B0)
        CreateWordField (BF, 1, B1)
        CreateDWordField (BF, 3, B2)
        CreateQWordField (BF, 7, B3)
        CreateBitField (BF, 121, B4)
        CreateField (BF, 124, 3, B5)
        B0 = 0x11
        B1 = 0x2233
        B2 = 0x44556677
        B3 = 0x8899AABBCCDDEEFF
        B4 = 1
        B5 = 6
        IS (160, B0, 0x11)
        IS (161, B1, 0x2233)
        IS (162, B2, 0x44556677)
        IS (163, B3, 0x8899AABBCCDDEEFF)
        IS (164, B4, 1)
        IS (165, B5, Buffer () { 6 })
        IS (166, BF, Buffer () { 0x11, 0x33, 0x22, 0x77, 0x66, 0x55, 0x44, 0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x99, 0x88, 0x62 })
        BF = Buffer () { 1, 2 }
        IS (167, B0, 1)
        IS (168, SizeOf (BF), 16)
        IS (169, ConcatenateResTemplate (ResourceTemplate () { IRQNoFlags () {3} }, ResourceTemplate () { IRQNoFlags () {4} }),
            ResourceTemplate () { IRQNoFlags () {3} IRQNoFlags () {4} })
    }

    Device (\_SB.DEV0)
    {
        Name (_HID, EisaId ("PNP0C0F"))
        Name (_STR, Unicode ("x"))
        Method (_STA) { Return (0x0F) }
        Device (SUB0) { Name (_ADR, 1) Method (UPWD) { Return (^^_STA ()) } }
    }
    Scope (\_SB.DEV0) { Name (MORE, 0x4D) }
    If (LEqual (\_SB.DEV0.MORE, 0x4D)) { Name (MODL, 1) }
    Else { Name (MODM, 2) }
    Alias (\_SB.DEV0.MORE, ALI0)
    Mutex (MTX0, 0)
    Event (EVT0)
    Method (NAMS)
    {
        IS (180, \_SB.DEV0._STA (), 0x0F)
        IS (181, \_SB.DEV0.SUB0.UPWD (), 0x0F)
        IS (182, \_SB.DEV0._HID, 0x0F0CD041)
        IS (183, MODL, 1)
        IS (184, ALI0, 0x4D)
        ALI0 = 0x4E
        IS (185, \_SB.DEV0.MORE, 0x4E)
        IS (186, Acquire (MTX0, 0xFFFF), 0)
        Release (MTX0)
        Signal (EVT0)
        IS (187, Wait (EVT0, 0), 0)
        IS (188, Wait (EVT0, 0), Ones)
        Sleep (1)
        Stall (1)
        IS (189, ObjectType (\_SB.DEV0), 6)
        IS (190, ObjectType (MTX0), 9)
        IS (191, ObjectType (FB0), 5)
        IS (192, ObjectType (MEMR), 10)
        ALI0 = 0x4D
    }

    Method (CONV, 0, Serialized)
    {
        Name (INT0, 5)
        Name (STR1, "xyz")
        Name (BUF1, Buffer (3) { 9, 9, 9 })
        INT0 = "12"
        IS (200, INT0, 0x12)
        STR1 = 0x1F
        IS (201, STR1, "000000000000001F")
        BUF1 = 0x0102
        IS (202, BUF1, Buffer () { 2, 1, 0 })
        CopyObject ("now", INT0)
        IS (203, INT0, "now")
        Local0 = "abc"
        Local0 = 5
        IS (204, Local0, 5)
        INT0 = Buffer () { 1 }
        IS (205, INT0, "0x01")
    }

    Method (MAIN)
    {
        ARIT ()
        LOGI ()
        LOOP ()
        TEXT ()
        PACK ()
        CALL ()
        REGS ()
        BUFS ()
        NAMS ()
        CONV ()
        Return (BAD)
    }
}
