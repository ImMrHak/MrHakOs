# Roadmap

What is missing, roughly in the order of how useful it would be. **Easy** means: a good first contribution.

## Try it on real hardware

Much of this was only tested in virtual machines and with simulated devices. A report from a real PC helps more than any new feature. **Easy**

- [ ] Sound, touchpad gestures, battery and brightness keys, sleep
- [ ] Intel graphics of 2014 to 2020
- [ ] Bluetooth keyboards and mice
- [ ] Installing on a disk, Secure Boot
- [ ] Wi-Fi cards other than the Intel 9560

How: [open an issue](https://github.com/ImMrHak/MrHakOs/issues/new) with the model of the PC and photos of `sys devices` and `sys log | tail -n 30`.

## Safer

- [ ] TLS, the network protocols, Wi-Fi frames and USB devices are read inside the kernel: move them behind the [wall](../src/cage/README.md)
- [ ] The commands of the system in processes of their own
- [ ] An audit of the cryptography and of the Tor client

## Hardware

- [ ] Wi-Fi: Realtek and Atheros (there are [drafts](../src/drivers/wifi/README.md)), Intel BE200
- [ ] Bluetooth: devices without Low Energy, headphones, Intel AX210 and newer
- [ ] SD card readers by Realtek and others that do not follow the standard; microphones; USB sound of version 2
- [ ] The deep sleep of laptops (S3). The picture is gone afterwards, so it needs a real graphics driver first

## Browser

- [ ] Pages that look wrong. **Easy** to find, and often small to fix
- [ ] VP9 and AV1 video
- [ ] Thai, Indian and other scripts whose letters join; emoji and Chinese in the names of files and tabs

## System

- [ ] Make the parts of `desktop.cpp`, `browser.cpp` and `shell.cpp` (their `.inc` files) independent of each other
- [ ] More tests in `tests/steps`. **Easy**

## Will not come

- Pretending to be another browser, or getting around the checks of websites. That is why YouTube stops after about 40 seconds.
