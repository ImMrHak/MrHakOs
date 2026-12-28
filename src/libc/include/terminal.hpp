#ifndef _LIBC_TERMINAL_H
#define _LIBC_TERMINAL_H

#include <stddef.h>
#include <vga.hpp>
#include <network.hpp>

// The text console: line editor and login session. The
// commands are in shell.cpp, coreutils.cpp, nettools.cpp, system.cpp, users.cpp
// and torcmd.cpp.
class Terminal {
    Vga* vga;
    Network* network;

    public:
    Terminal();
    void init(Vga* vga, Network* network);
    void run();
    void shell();
};

extern Terminal* g_terminal;

#endif // _LIBC_TERMINAL_H
