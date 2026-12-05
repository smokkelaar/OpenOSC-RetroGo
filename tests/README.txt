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

Game Boy sound
--------------
Run from the Retro-Go checkout. The first two commands build native tests in
a temporary directory. They exercise the core mixer and the generator output
queue independently. Neither uses a connected instrument.

    cc -std=c11 -O2 -Icores/gb/gnuboy tests/gb_apu_host.c cores/gb/gnuboy/sound.c -lm -o /tmp/rg-apu && /tmp/rg-apu
    c++ -std=c++17 -O2 -DRETROGO_AUDIO_TEST -Iinclude tests/audio_output_test.cpp src/audio_output.cpp -o /tmp/rg-output && /tmp/rg-output

For an integration run, supply your own ROM path (repeat --rom for more).
The harness runs the actual emulator and checks the sample count, variation
in the soundtrack, mute/resume and restoring a saved game state.

    python tests/gb_audio_host.py --rom /path/to/game.gb

These are software tests. Listening through an AC-coupled line input on a
ZT703S also checks the physical generator output and speaker connection.

USB game audio
--------------
To check gain, mute, physical button edges and custom mappings:

    c++ -std=c++17 -O2 -Iinclude tests/game_volume_host.cpp src/controls.cpp -o /tmp/rg-volume && /tmp/rg-volume

The host test compares three seconds of 16 kHz USB packets with the exact
fractional input timestamp for every sample. It exercises buffering across
game frames, pause/resume, a full ring and starvation. Two additional
30-second runs use host clocks differing by ±0.3% and repeated 48 ms
emulation stalls. Every captured sample is compared with the uninterrupted
reference and the buffered lead is checked for drift.

    c++ -std=c++17 -O2 -Iinclude -I../OpenOSC-src/include tests/usb_pcm_test.cpp src/usb_pcm.cpp -o /tmp/rg-usb-pcm && /tmp/rg-usb-pcm
