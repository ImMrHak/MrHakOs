#pragma once
#include <network.hpp>
#include <pci.hpp>

// Wired cards that have a file of their own. Each start function returns what the network needs,
// or null if the card did not start.
struct WiredCard {
    EthernetPort port;                          // sending and receiving, and the address it was built with
    bool (*linked)();                           // is a cable connected?
    void (*use)(const uint8_t mac[6]);          // listen for this address
};
WiredCard* realtekStart(const PciDeviceInfo& d); // realtek.cpp
bool realtekKnown(uint16_t device);
WiredCard* e1000Start(const PciDeviceInfo& d);  // intel_e1000.cpp: single cards, laptops, boards
WiredCard* intelStart(const PciDeviceInfo& d);  // intel_gigabit.cpp: I210, I350, I225 and relatives
WiredCard* virtioStart(const PciDeviceInfo& d); // virtio_net.cpp: virtual machines
// Which driver an Intel card needs: 0 none, 1 e1000Start, 2 and 3 intelStart
int intelKind(uint16_t device);
