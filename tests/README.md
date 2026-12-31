# Tests

| Command | What it does | Needs |
|---|---|---|
| `make test` | starts both systems in QEMU, types commands, checks the answers; then the key functions of Bluetooth | QEMU, internet for one of them |
| `tests/run.py shell files` | only these, on both systems; `--bits 64` for one | `make all64 all32` |
| `tests/bluetooth/pair.py` | pairs simulated keyboards and mice, honest and dishonest ones | python-cryptography, QEMU with usbredir |
| `tests/bluetooth/keys.sh` | the examples of the Bluetooth specification, and damaged descriptions of reports | clang |
| `tests/kernel/heap.sh` | the heap of the kernel with random work | clang |
| `tests/scans/scans.sh [FILE.jp2...]` | pictures from scanners: JBIG2 pages it makes itself, and JPEG 2000 files you give it, whole and damaged | clang, python3 |
| `tests/browser/cookies.sh` | dates, deleting and sharing of cookies | clang |
| `tests/fonts/letters.sh EAST.ttf EMOJI.ttf` | the reader of fonts with thousands of damaged ones | clang, the two fonts |
| `tests/hardware/devices.py IMAGE` | five network cards, an SD card and a USB headset, simulated | KVM, mtools |
| `tests/cores/threads.sh IMAGE 4` | a program with many threads on several cores | KVM, a C compiler |
| `tests/touchpad/gestures.sh` | taps, double taps, holding and dragging with simulated fingers | clang |
| `tests/touchpad/run.sh` | the touchpad driver against a model of the hardware | clang, iasl |
| `make smoke`, `make smoke64-net`, ... | older quick tests with screenshots; their helpers are in `tests/smoke` | QEMU |
| `make check-docs` | every source file has its row in a README, and all links work | |

What the systems said is in `bin/tests`.

## A new test

A file in `tests/steps` is a list of commands with what has to come:

```
# The language of the shell
i=0; while [ $i -lt 3 ]; do i=$((i+1)); echo -n "$i "; done; echo
? ^1 2 3
```

`? TEXT` has to be in the answer, `! TEXT` must not be, both as regular expressions. `@ 60` gives the next command 60 seconds instead of 30. That is all.

## Simulated devices

There is no Bluetooth adapter and no I2C touchpad in QEMU, so the tests bring their own: `bluetooth/air.py` is a USB adapter with devices behind it, `touchpad/model.cpp` a controller with a pad.
They show that the driver keeps to the specification. **They do not show that real hardware does**: say in the documentation when something was only simulated.

## What is not covered

The desktop, the browser and the installer are tried by hand with screenshots so far. A test that clicks through them would be very welcome.
