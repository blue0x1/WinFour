/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * The PS4's DSDT (SIE ORBIS 0x20121002), with a PCI root that Windows takes:
 * Sony's PCI0 _CRS lists only the 0xCF8 config ports, and Windows stops with
 * ACPI_BIOS_ERROR 0x2 (no usable root bus resources). Here it also gets bus
 * numbers 0-0x3F (the MCFG range), all other I/O ports and the PCI memory
 * the loader reports (0x80000000-0xFBFFFFFF) minus the MCFG window, and
 * 0xFC080000 up (below: the IOMMU's registers at 0xFC000000).
 */
DefinitionBlock ("", "DSDT", 2, "SIE   ", "ORBIS   ", 0x20121003)
{
    Scope (_PR)
    {
        Processor (C000, 0x00, 0x00000000, 0x00) {}
        Processor (C001, 0x01, 0x00000000, 0x00) {}
        Processor (C002, 0x02, 0x00000000, 0x00) {}
        Processor (C003, 0x03, 0x00000000, 0x00) {}
        Processor (C004, 0x04, 0x00000000, 0x00) {}
        Processor (C005, 0x05, 0x00000000, 0x00) {}
        Processor (C006, 0x06, 0x00000000, 0x00) {}
        Processor (C007, 0x07, 0x00000000, 0x00) {}
    }
    Name (_S0, Package (0x04) { Zero, Zero, Zero, Zero })
    Name (_S5, Package (0x04) { 0x05, 0x05, Zero, Zero })
    Scope (_GPE) {}
    Name (GINT, One)
    Scope (_SB)
    {
        Method (_PIC, 1, NotSerialized)
        {
            GINT = Arg0
        }
        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_UID, Zero)
            Name (_SEG, Zero)
            Name (_BBN, Zero)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
            Name (_PRT, Package (0x01)
            {
                Package (0x04) { 0x0014FFFF, Zero, Zero, 0x13 }   // v43: 00:14.5 (the virtual e1000), INTA -> GSI 19
                // was { 0x0007FFFF }
            })
            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0x0000, 0x0000, 0x003F, 0x0000, 0x0040)
                IO (Decode16, 0x0CF8, 0x0CF8, 0x01, 0x08)
                WordIO (ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
                    0x0000, 0x0000, 0x0CF7, 0x0000, 0x0CF8)
                WordIO (ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
                    0x0000, 0x0D00, 0xFFFF, 0x0000, 0xF300)
                DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                    0x00000000, 0x80000000, 0xF7FFFFFF, 0x00000000, 0x78000000)
                DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                    0x00000000, 0xFC080000, 0xFEBFFFFF, 0x00000000, 0x02B80000)
            })
        }
    }
}
