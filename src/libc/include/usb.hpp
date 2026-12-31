#ifndef USB_HPP
#define USB_HPP

#include <stdint.h>

// USB keyboards and network devices on xHCI controllers (every PC since about 2012), directly or
// behind hubs. A background task finds devices; keys arrive through usbPoll().
void usbStart();        // take the controllers over and start the task
void usbPoll();         // cheap: called wherever the kernel looks for keys
int usbList();        // prints what is plugged in

// For keyboards that come by other ways. report: the 8 bytes of the simple reports; last: those before, 8 zeros at first
struct HidKeys;
void usbKeys(uint8_t* last, const uint8_t* report);
void usbExtraKeys(HidKeys& k, uint16_t down);

#endif
