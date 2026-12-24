# Pocket Sessions

A standalone ABI 4 music player for Retro-Go. The album is rendered offline.
It uses one 512-byte sector per 15.625 ms frame at 16,384 Hz. The FFT uses
256 windowed samples before the runtime applies the volume setting.

From the Retro-Go root with an ARM toolchain, Python, NumPy and SciPy installed:

```sh
make OPENOSC=../OpenOSC-src build/dist/mix.rgc
python3 tools/pocket_sessions.py build/album
g++ -std=c++17 -O2 -Iinclude -I../OpenOSC-src/include -Itests/support tests/mix_host.cpp cores/mix/player.cpp src/controls.cpp src/module_format.cpp ../OpenOSC-src/src/update/crc32.cpp -o build/mix-test
build/mix-test "build/album/Pocket Sessions.mix" build/dist/mix.rgc build/frame.rgb
```

Copy mix.rgc to openosc/games/cores and Pocket Sessions.mix to
openosc/games/roms. Enable Generator audio in the game library on the ZT703S.
Use a powered speaker at low volume with an AC-coupled line input and remove
measurement leads. The USB audio endpoint also works if a host is listening.

Left/right selects tracks, up/down seeks five seconds forward/back.
F1 pauses, F2 repeats a track, F3 switches a 3.2 kHz low-pass filter
and F4 restarts the current track. Hold MENU to leave via Close game.

The little-endian file starts with a 512-byte header (see Album and Track
in player.cpp). Every subsequent block contains 256 signed PCM16 mono samples.
Track offsets are relative to the first audio block and must be contiguous.
The last track repeats four bars at 128 BPM, adding instruments every 7.5 s.
