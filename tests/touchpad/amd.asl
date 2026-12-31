DefinitionBlock ("", "SSDT", 2, "MRHK", "AMDPAD", 1) {
  Scope (\_SB) {
    Name (PWON, 0)
    OperationRegion (LOGP, SystemIO, 0x2F8, 1) Field (LOGP, ByteAcc, NoLock, Preserve) { LOGB, 8 }
    PowerResource (PRTP, 0, 0) { Method (_STA) { Return (PWON) } Method (_ON) { PWON = 1 LOGB = 0x4F } Method (_OFF) { PWON = 0 } }
    Device (I2CD) {
      Name (_HID, "AMDI0010") Name (_UID, 3)
      Name (_CRS, ResourceTemplate () { IRQ (Edge, ActiveHigh, Exclusive) {6} Memory32Fixed (ReadWrite, 0xFEDC5000, 0x1000) })
      Method (_STA) { Return (0x0F) }
      Method (_PS0) { LOGB = 0x43 }
    }
    Device (I2CX) { Name (_HID, "AMDI0019") Name (_CRS, ResourceTemplate () { Memory32Fixed (ReadWrite, 0xFEDC4000, 0x1000) }) }
    Scope (I2CX) { Device (TSCR) { Name (_HID, "ELAN9008") Name (_CID, "PNP0C50")
       Name (_CRS, ResourceTemplate () { I2cSerialBusV2 (0x0010, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.I2CX") }) } }
    Scope (I2CD) {
      Device (TPD0) {
        Name (_HID, "ELAN0718") Name (_CID, "PNP0C50")
        Name (_PR0, Package () { PRTP })
        Name (HID2, 0)
        Name (SBFB, ResourceTemplate () { I2cSerialBusV2 (0x0000, ControllerInitiated, 400000, AddressingMode7Bit, "\\_SB.I2CD", 0x00, ResourceConsumer, BADR, Exclusive) })
        Name (SBFG, ResourceTemplate () { GpioInt (Level, ActiveLow, ExclusiveAndWake, PullUp, 0, "\\_SB.GPIO", 0,) {9} })
        CreateWordField (SBFB, BADR._ADR, BAD0)
        Method (_INI) { BAD0 = 0x15 HID2 = 1 }
        Method (_STA) { Return (0x0F) }
        Method (_PS0) { LOGB = 0x50 }
        Method (_DSM, 4) {
          If (Arg0 == ToUUID ("3cdff6f7-4267-4555-ad05-b30a3d8938de")) {
            If (Arg2 == 0) { Return (Buffer () {3}) }
            If (Arg2 == 1 && Arg1 == 1) { Return (HID2) } }
          Return (Buffer () {0}) }
        Method (_CRS) { Return (ConcatenateResTemplate (SBFB, SBFG)) }
      }
    }
  }
}
