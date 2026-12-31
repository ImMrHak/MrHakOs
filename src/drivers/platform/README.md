# Platform: PCI, ACPI and power

What belongs to the PC as a whole: which devices there are, what the firmware says about them, battery, lid and brightness.

**Start reading at** `pci.cpp`, then `acpi.cpp`.

| File | What it does |
|---|---|
| `pci.cpp` | Lists the devices and reads their settings |
| `acpi.cpp` | The firmware's tables: switching off, restarting, clocks |
| `aml.cpp` | Runs the programs inside those tables (ACPI Machine Language) |
| `power.cpp` | Battery, charger, lid, brightness, sleep; the only task that may call `aml.cpp` |
| `firmware.cpp` | Finds the files that Wi-Fi and Bluetooth cards need from their makers |
| `spoof.cpp` | The made-up identity of each start: network address, name, serial numbers |

## Good to know

Laptops: `aml.cpp` runs the programs in the firmware's tables (ACPI Machine Language) and touches the machine only through an `AmlDoor`, so it can be built and tested as a normal program. It was compared with `acpiexec` on the public tables of 150 laptops: 98 of 100 answers are the same, and the others we looked at are repairs `acpiexec` makes to wrong tables, or memory that two regions share. `power.cpp` is a task that asks for battery, charger, lid and buttons by turns; no ACPI interrupt is used, and only this task may call the interpreter. Sleep (`sleepNow`) blackens the screen, slows the clock to 20 interrupts a second (`timerSlow`) and rests the processor with MWAIT. The sleep state S3 is not used: afterwards the graphics card would have to be started from nothing. The embedded controller and the brightness registers of Intel graphics have not been tried on real hardware.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
