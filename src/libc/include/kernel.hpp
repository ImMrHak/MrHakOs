#ifndef KERNEL_HPP
#define KERNEL_HPP

#include <stdint.h>
#include <network.hpp>

extern Network* g_net;
void systemFiles();             // directory layout, /proc, /dev, /etc
extern uint32_t g_ramKiB;       // detected RAM
#define MRHAKOS_VERSION "13.0"

#endif
