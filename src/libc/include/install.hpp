#ifndef INSTALL_HPP
#define INSTALL_HPP

#include <stdint.h>
#include <drives.hpp>

// Putting the system on a hard disk, and bringing an installed one up to date.
// Only the system goes there. What the user does stays in memory, or in the encrypted storage (keep.hpp).
struct DiskChoice { char name[8], model[42], size[16], holds[24]; bool can, usb; }; // holds: "MrHakOS 14.0" or ""; can: it may be installed there
int installDisks(DiskChoice* out, int most, bool* hidden); // looks for disks and lets go of them again

enum InstallState : uint8_t { IN_REST, IN_WORKS, IN_DONE, IN_FAILED };
struct InstallNews { volatile InstallState state; volatile int part; char text[160]; }; // part: of a thousand
extern InstallNews g_install;
extern bool g_secureBoot;               // the loader says so
extern bool g_bootedUefi, g_bootedDisk;  // how this start came about; g_bootedDisk: from an installed system
bool installStart(const char* disk);     // in a task of its own; false: it is at work already
static const uint32_t KEEP_AT = 194u * 2048;  // sector where the storage begins
bool installRoom(Drive& d, uint64_t* sectors, uint32_t* version); // MrHakOS is on d; how much room is free behind it
bool installClaim(Drive& d, uint64_t sectors);
int cmdMrhak(int argc, char** argv);

#endif
