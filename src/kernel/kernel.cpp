// MrHakOS Kernel in C++
#include <cores.hpp>
#include <touch.hpp>
#include <install.hpp>
#include <keep.hpp>
#include <power.hpp>
#include <stick.hpp>
#include <gpu.hpp>
#include <sound.hpp>
#include <stddef.h>
#include <stdint.h>
#include <string.hpp>
#include <vga.hpp>

#include <terminal.hpp>
#include <acpi.hpp>
#include <cpu.hpp>
#include <splash.hpp>
#include <desktop.hpp>
#include <console.hpp>
#include <interrupts.hpp>
#include <filesystem.hpp>
#include <serial.hpp>
#include <network.hpp>
#include <heap.hpp>
#include <kernel.hpp>
#include <memory.hpp>
#include <nettools.hpp>
#include <shell.hpp>
#include <task.hpp>
#include <usb.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <spoof.hpp>
#include <firmware.hpp>

inline void* operator new(size_t, void* at) noexcept { return at; }

static Network kernelNetwork;
Network* g_net = &kernelNetwork;
uint32_t g_ramKiB;
Vga* g_screen = nullptr;

// Scan the Multiboot2 info structure for a command-line option.
static bool mb2_cmdline_has(uint32_t mb_info_addr, const char* needle) {
    if (mb_info_addr == 0 || !needle || needle[0] == '\0') return false;
    uint32_t total = *(volatile uint32_t*)(uintptr_t)mb_info_addr;
    uint8_t* ptr   = (uint8_t*)((uintptr_t)mb_info_addr + 8);
    uint8_t* end   = (uint8_t*)(uintptr_t)mb_info_addr + total;
    while (ptr < end) {
        uint32_t tag_type = *(uint32_t*)ptr;
        uint32_t tag_size = *(uint32_t*)(ptr + 4);
        if (tag_type == 0 || tag_size < 8) break;
        if (tag_type == 1) {
            const char* cmdline = (const char*)(ptr + 8);
            for (uint32_t i = 0; i + 8 < tag_size && cmdline[i]; i++) {
                uint32_t j = 0;
                while (needle[j] && i + j + 8 < tag_size && cmdline[i + j] == needle[j]) j++;
                if (needle[j] == '\0') return true;
            }
            return false;
        }
        ptr += (tag_size + 7) & ~7u;
    }
    return false;
}

// Scan the Multiboot2 info structure for a framebuffer tag and wire it up.
static void mb2_init_fb(Vga& vga, uint32_t mb_info_addr) {
    Serial::writeString("[kernel] scanning MB2 tags for framebuffer\n");
    uint32_t total = *(volatile uint32_t*)(uintptr_t)mb_info_addr;
    uint8_t* ptr   = (uint8_t*)((uintptr_t)mb_info_addr + 8);
    uint8_t* end   = (uint8_t*)(uintptr_t)mb_info_addr + total;
    while (ptr < end) {
        uint32_t tag_type = *(uint32_t*)ptr;
        uint32_t tag_size = *(uint32_t*)(ptr + 4);
        if (tag_type == 0) break;
        if (tag_type == 8) {
            uint64_t fb_addr  = *(uint64_t*)(ptr + 8);
            uint32_t fb_pitch = *(uint32_t*)(ptr + 16);
            uint32_t fb_w     = *(uint32_t*)(ptr + 20);
            uint32_t fb_h     = *(uint32_t*)(ptr + 24);
            uint8_t  fb_bpp   = *(uint8_t* )(ptr + 28);
            uint8_t  fb_type  = *(uint8_t* )(ptr + 29);
            uint8_t  red = 16, blue = 0;
            if (fb_type == 1 && tag_size >= 38) { red = ptr[32]; blue = ptr[36]; }
            uintptr_t at = fb_type == 1 && fb_bpp >= 24 ? mapScreen(fb_addr, fb_pitch * fb_h) : 0;
            if (at) {
                Serial::writeString("[kernel] linear framebuffer found -> FB mode\n");
                vga.init_fb(at, fb_pitch, fb_w, fb_h, fb_bpp, red, blue);
            } else if (fb_type == 2) {
                Serial::writeString("[kernel] EGA text framebuffer (VGA text mode kept)\n");
            } else {
                Serial::writeString("[kernel] framebuffer tag unsuitable -> VGA text mode kept\n");
            }
            break;
        }
        ptr += (tag_size + 7) & ~7u;
    }
}

extern "C" void kernel_main(unsigned int mb_magic, unsigned int mb_info_addr) {
    Serial::init();
    // Floating point, for the scripts of web pages. All the rest is built without it,
    // and tasks are switched by a function call, so nobody has to save its registers.
    uintptr_t reg;
    asm volatile("mov %%cr0, %0\n and $~0xC, %0\n or $0x22, %0\n mov %0, %%cr0\n mov %%cr4, %0\n or $0x600, %0\n mov %0, %%cr4\n fninit" : "=r"(reg));
    Serial::writeString("[kernel] MrHakOS booting\n");
    initKernelMemoryProtection();
    Serial::writeString("[kernel] memory protection initialized\n");
    bool have_mb2 = (mb_magic == 0x36D76289 && mb_info_addr != 0);
    g_ramKiB = heapSetup(have_mb2 ? mb_info_addr : 0);
    acpiInit(have_mb2 ? mb_info_addr : 0);
    // A fresh random machine identity for this boot. The network card gets its
    // address below.
    initSystemSpoofer();
    blockRealHardwareReads();
    guardStacks();

    static uint8_t room[sizeof(Vga)] __attribute__((aligned(16))); // no global constructors here
    Vga& vga = *new (room) Vga(&g_consoles[0].grid);
    g_screen = &vga;
    if (have_mb2 && !mb2_cmdline_has(mb_info_addr, "mrhakos.nofb")) mb2_init_fb(vga, mb_info_addr);

    Interrupts interrupts;
    Terminal terminal;
    taskInit();
    shellLocals();
    taskLocal(&g_torOnce, sizeof(g_torOnce));
    taskLocal(&g_torQuiet, sizeof(g_torQuiet));
    taskLocal(&g_torSite, sizeof(g_torSite));
    interrupts.init();
    cpuFullSpeed();
    interrupts.enable();
    // Some machines have no working PIT; everything that waits needs a clock.
    calibrateTimerLiveness();
    Serial::writeString(timerInterruptsLive() ? "[kernel] timer interrupts live\n" : "[kernel] no timer interrupts\n");
    terminal.init(&vga, &kernelNetwork);
    interrupts.registerHandler(0, splashTimer);
    splashStart(&vga);
    splashStage("Preparing the files");
    g_fs.init();
    systemFiles();
    splashStage("Waking the network card");

    // Only what the first prompt needs: keyboard and network. Everything else,
    // such as looking for wireless cards, waits until it is used.
    FirmwareLoader::fromGrub = have_mb2;
    kernelNetwork.init();
    kernelNetwork.overrideMac(getSpoofProfile().mac); // never the card's real one
    interrupts.seal(); // every IRQ handler is registered by now
    splashStage("Looking for USB and sound");
    if (!(have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.nousb"))) usbStart();
    if (!(have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.nosound"))) soundStart();
    splashStage("Connecting");
    // Runs on by itself in the background.
    if (!(have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.nonet")) && kernelNetwork.getInfo().rtl8139Present && kernelNetwork.refreshLink()) kernelNetwork.startDhcp();
    splashStage("Painting the desktop");
    g_bootedDisk = have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.from=disk");
    g_secureBoot = have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.secure");
    g_bootedUefi = have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.uefi");
    if (vga.graphical() && !(have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.nogpu"))) {
        const Glass s = vga.glass(0);
        gpuStart(s.base, s.pitch, vga.pixelWidth(), vga.pixelHeight());
    }
    g_touchOff = have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.nopad");
    g_keepNever = have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.nokeep");
    g_powerNever = have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.noacpi");
    powerStart();
    g_coresNever = have_mb2 && mb2_cmdline_has(mb_info_addr, "mrhakos.onecore");
    coresStart();
    stickStart();
    taskStart([](void*) { keepLook(); }, nullptr, "storage", 256u << 10);
    deskPrepare(&vga);
    splashStage("Ready");
    splashEnd(deskFits(&vga));
    Serial::writeString("[kernel] entering terminal\n");
    terminal.run();
}
