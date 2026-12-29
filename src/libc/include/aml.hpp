#pragma once
#include <stddef.h>
#include <stdint.h>

// The programs in the firmware's tables (ACPI Machine Language, ACPI 6.5 chapters 19 and
// 20). They know how this computer reports its battery, its lid and its keys. aml.cpp runs
// them; it reaches the machine only through an AmlDoor, so it can be tested without one.

// The numbers are those ObjectType() answers with; the ones from A_REF on are our own.
enum AmlType : uint8_t { A_NONE, A_INT, A_STR, A_BUF, A_PKG, A_UNIT, A_DEVICE, A_EVENT, A_METHOD, A_MUTEX, A_REGION, A_POWER, A_CPU, A_THERMAL, A_BITS, A_TABLE, A_DEBUG, A_REF, A_BOX, A_PATH };

struct AmlName;
struct AmlObj;
struct AmlRef { // counts who uses an object
    AmlObj* p = nullptr;
    AmlRef() {}
    explicit AmlRef(AmlObj* fresh) : p(fresh) {} // takes over the count of 1 it was made with
    AmlRef(const AmlRef& o);
    AmlRef(AmlRef&& o) : p(o.p) { o.p = nullptr; }
    ~AmlRef();
    AmlRef& operator=(AmlRef o) { AmlObj* t = p; p = o.p; o.p = t; return *this; }
    AmlObj* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};
struct AmlObj {
    int uses;
    AmlType type;
    uint8_t space, access, update, args, kind; // region and field; method: number of arguments
    uint32_t len;                       // text, bytes; elements of a package; bits of a field
    uint64_t num;                       // number; start of a region; bank value
    uint64_t size;                      // of a region
    uint32_t at;                        // field: first bit; reference: which element
    uint32_t pci;                       // region: bus, device and function, once known
    uint8_t* data;                      // text (with a zero behind it), bytes
    const uint8_t* code;                // of a method
    AmlRef* item;                       // of a package
    AmlRef of, index;                   // what a field, a reference or a box refers to
    AmlName* name;                      // device, method, region: its place
};
struct AmlName {
    uint32_t word;                      // four letters
    AmlName *up, *first, *next, *same;  // same: this is another name for that one
    AmlRef box;
};

struct AmlDoor {
    // One access of 8 to 64 bits; pci: bus << 8 | device << 3 | function. false: not possible.
    bool (*move)(uint8_t space, uint64_t at, int bits, uint64_t* value, bool write, uint32_t pci);
    void (*notify)(AmlName* who, uint32_t what);
    void (*wait)(uint32_t us);
    uint32_t (*clock)();                // milliseconds
    bool (*lock)(bool take);            // the lock shared with the firmware
    size_t (*stackLeft)();
};
void amlOpen(const AmlDoor& door, bool wide); // wide: numbers have 64 bits (the DSDT says so)
bool amlLoad(const uint8_t* table, uint32_t size);
void amlInit(bool devices = true);      // _REG and _INI, once after all tables; false: only _REG

AmlName* amlRoot();
AmlName* amlFind(AmlName* from, const char* path); // "_BST", "\\_SB.PCI0"; only below `from`
AmlObj* amlHeld(AmlName* n);            // what it stands for; may be null
void amlPath(AmlName* n, char* out, size_t cap);
void amlEach(AmlName* from, void (*look)(AmlName* n, void* arg), void* arg);
bool amlHasId(AmlName* device, const char* id); // _HID or _CID, "PNP0C0A"
uint32_t amlStatus(AmlName* device);    // _STA; 15 if it has none

uint32_t amlPci(AmlName* device);        // bus << 8 | device << 3 | function

AmlRef amlInt(uint64_t v);
AmlRef amlBytes(const void* p, uint32_t n);
AmlRef amlPack(uint32_t n);
// Runs a method, or reads a name. Null: there is no answer; amlTrouble() says why, or is null.
AmlRef amlCall(AmlName* n, AmlRef* args = nullptr, int count = 0);
AmlRef amlAsk(AmlName* device, const char* name, AmlRef* args = nullptr, int count = 0);
uint64_t amlNumber(const AmlRef& r, uint64_t otherwise);
const char* amlTrouble();
int amlLive();                          // objects in memory
