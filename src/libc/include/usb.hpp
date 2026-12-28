#ifndef USB_HPP
#define USB_HPP

#include <stdint.h>

// USB keyboards and network devices on xHCI controllers (every PC since about 2012), directly or
// behind hubs. A background task finds devices; keys arrive through usbPoll().
void usbStart();        // take the controllers over and start the task
void usbPoll();         // cheap: called wherever the kernel looks for keys
int usbList();        // prints what is plugged in

#endif
