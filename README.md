# OpenOSC-RetroGo

> **Questions about this repository?** Join [Server of Smokkelaar](https://discord.gg/XTkCwmTa97) and use `#openosc`. Dutch and English are welcome.

My nephew loves playing with my scopemeter, so I put together this build to give him a few retro games to try. It's just a little side project for fun.

The build combines OpenOSC and Retro-Go for the ZT703S and ZT706S. It installs through stock OpenOSC Recovery and loads emulator cores from the scopemeter's FAT volume.

| At power-on | Opens |
| --- | --- |
| No key held | OpenOSC |
| **F4** | Retro-Go |
| **F2** | OpenOSC Recovery. F2 also takes priority if both keys are held. |

## Install

Use the `.osc` file for your model (`openosc-retro-go-zt703s.osc` or `openosc-retro-go-zt706s.osc`) and the `.rgc` modules for the systems you want to play. Both are available in release downloads and local builds. Use the Recovery bootloader for your model from the matching OpenOSC release.

1. Boot with **F2**. Copy the matching `.osc` to `/openosc/UPDATE` on the scopemeter's USB drive and eject it.
2. Choose **Update Firmware** in Recovery, check the target model, and confirm. The package updates both OpenOSC and Retro-Go.
3. Stay in Recovery when prompted to start the application. On older Recovery versions, press **F4** to return to the menu. Reconnect the drive and copy the `.rgc` modules to `/openosc/games/cores`, ROMs to `/openosc/games/roms`, and any required BIOS files to `/openosc/games/bios`. You can create the directories on your computer. Retro-Go also creates them on its first launch.
4. Eject the drive and restart with **F4** held until the library appears. Release it, select a ROM with the directional keys, and press **F1** to play.

If the library finds multiple emulators for a file, use **Up/Down** and **F1** to choose one.

## Supported cores

| Module | Systems | Game images |
| --- | --- | --- |
| `a2600.rgc` | Atari 2600 | `.a26`, `.a2600` |
| `a7800.rgc` | Atari 7800 | `.a78`, `.a7800` |
| `cpc.rgc` | Amstrad CPC6128 | `.dsk` |
| `fceumm.rgc` | NES (FCEUmm) | `.nes` |
| `gb.rgc` | Game Boy and Game Boy Color (GnuBoy) | `.gb`, `.gbc` |
| `gw.rgc` | Game & Watch LCD | `.gw` |
| `md.rgc` | Mega Drive and Genesis | `.md`, `.gen` |
| `msx.rgc` | MSX, MSX2, and MSX2+ | `.msx`, `.mx2`, `.mxp`, `.dsk` |
| `nes.rgc` | NES (Nofrendo) | `.nes` |
| `pce.rgc` | PC Engine and TurboGrafx-16 | `.pce` |
| `sms.rgc` | Master System, Game Gear, SG-1000, and ColecoVision | `.sms`, `.gg`, `.sg`, `.col` |
| `tama.rgc` | Tamagotchi P1 | `.tama` |
| `tgbdual.rgc` | Game Boy and Game Boy Color (TGB Dual) | `.gb`, `.gbc` |
| `videopac.rgc` | Videopac and Odyssey² | `.o2`, `.videopac` |
| `wsv.rgc` | Watara Supervision | `.wsv`, `.sv` |

Place any required BIOS files under `/openosc/games/bios`.

| System | Required files |
| --- | --- |
| Amstrad CPC6128 | `cpc6128-os.rom`, `cpc6128-basic.rom`, `amsdos.rom` (16 KiB each) |
| ColecoVision | `colecovision.rom` (8 KiB) |
| MSX | `msx.rom` (32 KiB) |
| MSX2 | `msx2.rom` (32 KiB), `msx2-ext.rom` (16 KiB), and `msx-disk.rom` (16 KiB) for disks |
| MSX2+ | `msx2plus.rom` (32 KiB) and `msx2plus-ext.rom` (16 KiB) |
| Videopac and Odyssey² | `odyssey2.rom` (1 KiB) and `odyssey2-vdc.bin` (512 bytes) |
| Philips Videopac+ | A compatible G7400 BIOS as `odyssey2.rom`, plus `odyssey2-vdc.bin` and `videopac-vpp.bin` (2.5 KiB) |

## Play and save

The directional pad handles movement by default. F1/F2 are Start/Select, and F3/F4 are A/B. On Mega Drive and Genesis, F1/F2 are C/Start. Hold **MENU** for half a second to pause. In menus, **MENU** or F1 confirms and F2 goes back or cancels.

Choose **Controls / Button mapping** from the pause menu or press F3 in the library to edit the selected core's bindings. Select an action, press **MENU**, then press the physical key you want to assign. Cores with game audio reserve **AUTO RANGE** and **HOLD SAVE** for volume. Other cores allow both keys in the button mapping. Press **MENU** to confirm the new binding or F2 to cancel at the confirmation screen. On a conflict the two actions exchange their bindings. If the selected action was unbound, the other action becomes unbound. Use F3 to clear a binding and F4 to restore the defaults.

Press **F2** in the library or select **Settings** in the pause menu to adjust the display or CPU clock. Under **Brightness**, use Left and Right to preview levels from 10% to 100% and **MENU** to save your choice. The menu header shows the estimated battery charge and voltage.

Under **CPU clock**, choose 200, 280, 340, or 360 MHz and press **MENU** to apply the speed until the next restart. The 340 and 360 MHz settings are experimental overclocks. Retro-Go starts at 200 MHz after a restart.

Cores with battery-backed SRAM load it when you open a game. Use **Save cartridge** to save it on demand. Retro-Go also saves it when exiting a game and every 90 seconds during play. Choose **Back to OpenOSC** in the pause menu or press F4 in the library to restart into OpenOSC.

**Save state** takes a snapshot of the running game on cores that support it. A separate automatic snapshot runs every five minutes of play by default. In the pause menu, open **Load state → Auto-save interval** to choose Off, 1, 5 or 15 minutes for this game and emulator. Time spent in menus does not count.

Hold **MENU** during play and select **Load state**. Use **Left/Right** to switch between **Manual states** and **Auto states**. Each list shows up to two readable generations, newest first. Select a number with **Up/Down**, press **MENU** or **F1** to load it and press **F2** in the pause menu to resume. After loading an older version, the next save in that list protects the selected copy while it writes the other slot.

To delete one version, highlight it and press **F3**. **Clear manual states** and **Clear auto states** clear the selected list for the current game and emulator. Confirm with **MENU**, or cancel with **F2**. Choose **Off** to keep an emptied automatic list from filling again. The in-game cartridge save is stored separately.

The slots live under `/openosc/games/saves/a` and `/openosc/games/saves/b`. Each snapshot has a generation number and CRC checks for its header and contents. To keep an older version indefinitely, copy both folders to your PC from Recovery before making more saves. Mappings live under `/openosc/games/controls`.

Hold the power button for two seconds to shut down from a game or menu. Retro-Go saves cartridge data and flushes storage before switching off.

During play, the 90-second cartridge save captures a snapshot in RAM. The
runtime checks the two existing save files, updates the older copy in small
steps between frames and verifies the result. It temporarily queues extra
game audio for flash writes. This also applies when a game uses cartridge
RAM as scratch space while its title screen is running.

### Game sound over USB

While playing, press **AUTO RANGE** to lower the game volume or **HOLD SAVE**
to raise it by ten percentage points. The level appears briefly in the
upper-right corner. At 0% both USB and generator audio are silent. The level
starts at 100% on boot and carries over when pausing or changing games.

Connect the Zoyi to the PC with a USB data cable and boot with **F4** held.
The Retro-Go library registers a USB Audio Class 1 recording device. In
Windows, open `mmsys.cpl`, select the Zoyi recording device under
**Recording → Properties → Listen**, enable **Listen to this device**, and
select your speakers or headphones. Choose your Pokémon ROM and select the
updated **gb** core if prompted. Retro-Go supplies mono 16-bit PCM at 16 kHz.
Game sound starts when you play and goes silent when you pause. Under **F2 →
Settings**, **USB game audio** shows **Ready** after USB initialization and
**Streaming** when the computer has opened the recording stream. The
**Generator audio** switch controls the physical jack independently.
While the computer is listening, the game follows the USB audio clock. The
updated **gb.rgc** keeps fourteen switchable 16 KiB ROM banks in RAM to
reduce pauses while loading music and graphics. Install the combined firmware
and this core together.
USB audio uses the default **200 MHz** CPU clock. Choosing a faster clock
disconnects the USB audio device. Returning to 200 MHz reconnects it.

### Game sound through the generator output

On the ZT703S, the updated `gb` core plays Game Boy audio in mono through
the signal generator port on the side. Install the matching combined firmware
and `gb.rgc` together. Existing cartridge saves stay with the same core ID.
In the game library press F2, select **Generator audio** and press MENU to
switch it on. Choose **gb** when starting the game. You can also reach this
setting by holding MENU during a game and choosing **Settings**. The first
boot defaults to Off. Retro-Go remembers your choice in the controls folder.
Only a running game with audio or a manual speaker test drives the jack.
Other cores, including `tgbdual`, play silently. If **gb** says **Silent**,
replace the older `gb.rgc` with the audio-capable module.

With **Generator audio** selected and On, press **F3** to play two short
tones. **DAC data OK** confirms that the timer drained the queue and the DAC
data register changed. Check the physical contacts, cable and speaker
separately. The test bypasses game volume. Begin at low speaker volume.

Use the signal generator output and its ground with the **AC-coupled line
input** of a powered speaker. If using a cable adapter for a DC-coupled input,
insert a DC-blocking capacitor in the signal lead. Begin with the speaker
volume low. Disconnect measuring leads while using the audio cable, as the
generator ground is shared with the scope inputs.

## AM radio (ZT703S, experimental)

Press **MODE** in the game library to use the scope input as a radio receiver.
The instrument samples CH1 without gaps at 4 MS/s, demodulates on its own
processor and plays through the signal generator output. No phone or computer
is needed. **This feature has been tested in simulation, not yet on hardware.**

The scope input is far less sensitive than a radio. Connect a tuned loop or
ferrite antenna to CH1. A long wire alone also lets strong stations above
2 MHz fold into the picture. As a rough guide from simulation, a 1 mV carrier
gives usable speech and 0.3 mV is very noisy. Never connect the antenna to
mains wiring.

| Key | Action |
| --- | --- |
| **Left/Right** | Scroll, faster while held. 9 kHz steps, or 1 kHz below 150 kHz |
| **Up/Down** | Next or previous station found, or known time or data signal |
| **F1** | Band: all (0 to 1800 kHz), VLF/LF (0 to 160 kHz), long wave, medium wave |
| **F2** | Back to the library. The frequency is remembered |
| **F3** | Sound through the generator output on or off |
| **F4** | AM, AM narrow, or tone |
| **AUTO RANGE/HOLD SAVE** | Volume down/up |

After you stop scrolling, the radio takes the strongest carrier near the
cursor and tunes to it precisely. The display then shows **LOCKED** and the
measured frequency. White markers are on the broadcast raster or belong to a
known time signal, grey ones may be interference. Use **tone** for carriers
without speech, such as the DCF77 time signal on 77.5 kHz: you hear one short
dip per second.

Known time and data signals, such as 77.5 kHz, are fixed stops while scrolling,
even when no carrier is visible there.

On DCF77 the time, date and summer or winter time appear in place of the
spectrum, in any sound mode. The first time takes one to two minutes of good
reception, because the transmitter sends one bit per second. A minute with
wrong check bits or an impossible date is ignored. The time is grey until two
minutes in a row agree. The bars show each received bit and the line below
names the current one. The weather bits are encrypted and are not decoded. The
clock of the instrument is not changed.

Sound follows the **Generator audio** setting and the same precautions: only
use the AC-coupled line input of a powered speaker. The generator ground is
shared with the scope inputs and so with the antenna. The radio is also
audible over the USB audio device. The lower right line shows the V/div range,
the processor load and the number of lost capture blocks, which should stay 0.

## Build locally

This build reserves more application flash for the custom OpenOSC 0.23.4
NET1 firmware, including its CP and PLC features. It matches the
`zt703s-cp7menu1` release. Build against the exact OpenOSC base of that
release to preserve those changes:

```sh
make OPENOSC=../OpenOSC OPENOSC_REF=a402b6937858f71309e6508fe3b735c4d17d05f0
```

That commit is the `zt703s-cp7menu1` tag in
[smokkelaar/OpenOSC](https://github.com/smokkelaar/OpenOSC/tree/zt703s-cp7menu1).

The OpenOSC application vectors remain at `0x08040400`, with 1,571,840 bytes
available before the Retro-Go image header at `0x081C0000`. Retro-Go vectors
start at `0x081C0400`, followed by at most 255 KiB of payload, ending at
`0x08200000`. The package generator, boot validator and runtime linker use this
same layout. Both applications must be rebuilt together; an upstream runtime
linked at `0x081A0400` cannot be reused. Emulator core addresses and the FAT
data directories are unchanged. The Recovery bootloader is not replaced.

The upstream release packages contain upstream OpenOSC instead of NET1.
Installing one replaces the custom application until the NET1 package is
reinstalled through Recovery. Keep a copy of the NET1 package and back up the
instrument's `/openosc` directory before changing firmware.

For host validation of the relocated slot and the real boot selector, run
`OPENOSC_ROOT=../OpenOSC python -m unittest discover -s tests -v` with the
OpenOSC checkout at that commit. See [test coverage and limits](tests/README.txt).
On Linux, `RETROGO_SANITIZE=1` enables ASAN and UBSAN for these checks.
These tests do not require a connected instrument. The upstream `make check`
target references additional runtime/installer test files absent from this
source release; it is not the test command for this branch.

ROMs, cartridge saves, calibration records and instrument backups are private
user data and are not included in this repository.

Use Linux with Git, GNU Make, Python 3.9 or later, PlatformIO, and a checkout of [OpenOSC](https://github.com/bve/OpenOSC).

```sh
make OPENOSC=../OpenOSC
```

The build compares the local OpenOSC `main` against `origin/main`. It selects local `main` if it contains the remote tip and selects the remote tip otherwise. To pin the source, set `OPENOSC_REF` to a local tag or commit. PlatformIO installs the ARM toolchain selected by OpenOSC. Set `ARM_PREFIX` to use another installation.

The two combined packages, all built core modules, build provenance, and checksums go to `build/combined/dist`. Use `make PROFILE=1` for an instrumented build under `build/profile/combined`.

## Automated releases

GitHub Actions checks for new stable OpenOSC releases every 10 minutes and when build sources, the release workflow, or `VERSION` change on `main`. It builds both board packages, includes the OpenOSC font pack when the base firmware provides one, and verifies the release checksums before publishing with all core modules and source code. [Release workflow](.github/workflows/release.yml)

## Licenses

See the [license and component notices](LICENSES/README.md).
