#pragma once
#include <stddef.h>
#include <stdint.h>

// Bluetooth Low Energy: keyboards and mice. usb.cpp carries the packets to the adapter,
// bluetooth.cpp does all the rest in the task "bluetooth". Off until the user wants it.

struct BtRadio {                        // an adapter, from usb.cpp
    bool (*command)(const uint8_t* d, uint32_t n);
    bool (*write)(const uint8_t* d, uint32_t n);
    int (*read)(int pipe, uint8_t* to, int cap); // pipe 0: events, 1: data. The bytes that came, 0: none, -1: it is gone
    uint16_t vendor, product;
};
void btOffer(const BtRadio* r);         // null: it was pulled out

struct BtDevice { uint8_t address[6], kind; char name[32]; bool keyboard, mouse, linked; };
struct BtView {                         // for the desktop and the command
    enum State { NONE, OFF, STARTING, ON, BROKEN } state;
    char problem[96];                   // why it is BROKEN
    char doing[96];                     // what it is busy with, or how that went
    uint32_t passkey;                   // to be typed on the keyboard that is being paired; 0xFFFFFFFF: none
    bool searching, busy;
    BtDevice seen[12]; int seenCount;   // found by the search, not paired
    BtDevice mine[8]; int mineCount;    // paired
};
extern BtView g_bt;
extern bool g_btOn;                     // a setting
void btSearch();                        // for 20 seconds
void btPair(const uint8_t* address);    // one of g_bt.seen
void btForget(const uint8_t* address);  // one of g_bt.mine
void btLoad();                          // the encrypted storage was opened: read what is paired
int cmdBluetooth(int argc, char** argv);
