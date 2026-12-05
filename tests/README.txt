Combined NET1 / Retro-Go host validation
======================================

Run from the repository root:
    python -m unittest discover -s tests -v

OPENOSC_ROOT may select the OpenOSC checkout (default: ../OpenOSC-src).
CXX may select a host C++ compiler. On this Windows workspace the adjacent
../msys2/ucrt64/bin/g++.exe is detected automatically. Outputs stay under the
ignored build/host-validation directory. No PlatformIO build directory is used.
On Linux, RETROGO_SANITIZE=1 also enables AddressSanitizer/UndefinedBehaviorSanitizer.

The test compiles the production retro_go_image.hpp, retro_go_boot.cpp and
OpenOSC image.cpp/crc32.cpp separately for both board IDs. Host-only substitutes
replace Board::service, LTDC state and Handoff::jump. The game slot address is
reserved as ordinary RAM in the host process so the actual F4 gate can run.
This never accesses a connected scope, serial port or USB endpoint.

Checks include Python-to-C++ image compatibility, old/new slot addresses,
exact Flash boundaries, application overlap, application build-marker CRC,
header/payload corruption, wrong board, stack/reset vectors, serviced CRC
chunks, F2 priority over F4, default OpenOSC boot and format-2 resource retention.
The ARM FatFs timestamp callback is linked without the companion service and
returns unknown time (zero), matching upstream Recovery. Retro-Go has no
synchronized clock; this check does not claim accurate save-file dates.

Limits: synthetic payloads are not runnable ARM code. The tests do not execute
the ARM handoff, install through Recovery, measure real Flash programming,
verify LCD/key electrical behaviour, test game compatibility, or certify the
NET measurements. The upstream runtime/FAT/full-installer harness was absent
from this checkout; these tests do not claim to replace it.
