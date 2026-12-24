#include "retrogo/audio_output.hpp"
#include "retrogo/auto_state_timer.hpp"
#include "retrogo/controls.hpp"
#include "retrogo/game_volume.hpp"
#include "retrogo/generator_setting.hpp"
#include "retrogo/menu_music.hpp"
#include "retrogo/media.hpp"
#include "retrogo/module.hpp"
#include "retrogo/profile.hpp"
#include "retrogo/radio.hpp"
#include "retrogo/saves.hpp"
#include "retrogo/usb_audio.hpp"
#include "retrogo/usb_pcm.hpp"
#include "retrogo/view.hpp"
#include "stm32h7xx_hal.h"
#include "stm32h7xx_hal_adc.h"
#include "openosc/platform/battery_monitor.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/clocks.hpp"
#include "openosc/platform/dma_memory.hpp"
#include "openosc/platform/input.hpp"
#include "openosc/platform/power.hpp"
#include "openosc/platform/system_reset.hpp"
#include "openosc/platform/usb_core.hpp"
#include "openosc/platform/watchdog.hpp"
#include "openosc/storage/filesystem.hpp"
#include "openosc/update/crc32.hpp"
#include "openosc/usb/clock_policy.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" void OTG_HS_IRQHandler() { retrogo::usbAudioIrq(); }

namespace retrogo {
namespace {
using namespace openosc;

constexpr uint32_t Accept = Keypad::Menu | Keypad::F1;
static_assert(RG_AUDIO_RATE == AudioSampleRate);
static_assert(Keypad::Mode == (1u << RG_MODE_KEY) && Keypad::HoldSave == (1u << RG_HOLD_KEY) &&
              Keypad::AutoRange == (1u << RG_AUTO_KEY) && Keypad::Relative == Input::Power);

alignas(32) uint8_t snapshot[RG_SNAPSHOT_CAPACITY] __attribute__((section(".workspace")));
alignas(32) uint8_t cartridgeWorkspace[RG_CARTRIDGE_WORKSPACE_CAPACITY] __attribute__((section(".cartridge")));

const char *describe(ModuleStatus status) {
    switch (status) {
    case ModuleStatus::Missing: return "Core missing. Copy a .rgc file to CORES.";
    case ModuleStatus::Incompatible: return "Incompatible core format or ABI.";
    case ModuleStatus::Damaged: return "Core checksum or header is invalid.";
    case ModuleStatus::Io: return "Storage error while reading core.";
    default: return "";
    }
}
const char *describe(RgResult status) {
    switch (status) {
    case RG_BAD_ROM: return "Invalid or corrupted ROM.";
    case RG_UNSUPPORTED_ROM: return "ROM size or cartridge type unsupported.";
    case RG_ROM_IO: return "Storage error while reading ROM.";
    case RG_MISSING_BIOS: return "BIOS missing or invalid. Check games/bios.";
    case RG_BAD_SAVE: return "Save file is incompatible with this core.";
    default: return "";
    }
}
const char *describe(SaveStatus status) {
    switch (status) {
    case SaveStatus::Empty: return "No save found.";
    case SaveStatus::Damaged: return "Save file is damaged.";
    case SaveStatus::NoSpace: return "Not enough free space for a new save.";
    case SaveStatus::Io: return "Storage write or read failed.";
    default: return "";
    }
}

void executableRam() {
    DmaMemory::initialize();
    // Keep the LTDC buffers uncached. Only the core and CPU workspace use
    // cacheable AXI memory. The workspace remains nonexecutable.
    const uint32_t regionCount = (MPU->TYPE >> 8) & 0xff;
    constexpr uint32_t Cacheable = (3u << 24) | (1u << 19) | (1u << 17) | (1u << 16) | 1u;
    __DMB();
    MPU->CTRL = 0;
    MPU->RNR = regionCount - 3;
    MPU->RBAR = 0x30000000;
    MPU->RASR = Cacheable | (1u << 28) | (16u << 1);
    MPU->RNR = regionCount - 2;
    MPU->RBAR = 0x24040000;
    // Exclude the overlap with the framebuffers below 0x24050000.
    MPU->RASR = Cacheable | (1u << 28) | (3u << 8) | (17u << 1);
    MPU->RNR = regionCount - 1;
    MPU->RBAR = RG_CORE_BASE;
    MPU->RASR = Cacheable | (18u << 1);
    MPU->CTRL = MPU_CTRL_PRIVDEFENA_Msk | MPU_CTRL_ENABLE_Msk;
    __DSB();
    __ISB();
}

void step(unsigned &index, unsigned size, uint32_t keys) {
    if (!size) return;
    if (keys & Keypad::Up) index = index ? index - 1 : size - 1;
    if (keys & Keypad::Down) index = index + 1 < size ? index + 1 : 0;
}

bool romEntry(const char *name) { return name[0] != '.' && *extensionOf(name); }

constexpr unsigned CpuSpeeds[] = {200, 280, 340, 360};
constexpr unsigned AutoIntervals[] = {0, 1, 5, 15};
constexpr const char *IntervalLabels[] = {"Off", "1 minute", "5 minutes", "15 minutes"};
constexpr unsigned CpuSpeedCount = sizeof(CpuSpeeds) / sizeof(CpuSpeeds[0]);
constexpr int BrightnessMin = 10, BrightnessMax = 100, BrightnessStep = 5;

SavePair brightnessRecord() { return SavePair(ControlsPath, "screen", 0, "cfg"); }

constexpr unsigned clockMode(unsigned mhz) {
    for (unsigned mode = 0; mode < RunModeCount; ++mode)
        if (RunModes[mode].coreHz == mhz * 1000000u) return mode;
    return RunModeCount;
}

static_assert(clockMode(200) == 0 && clockMode(280) < RunModeCount &&
              clockMode(340) < RunModeCount && clockMode(360) < RunModeCount);
static_assert(usb::ClockPolicy::Mode == clockMode(200));

class App {
public:
    [[noreturn]] void run();
private:
    enum class Page { Library, Cores, Playing, Pause, States, StateDelete, AutoInterval, Controls, Capture, Confirm, Settings, Brightness, CpuClock, Radio };
    enum class Exit { None, Close, Restart, PowerOff };
    enum PauseAction { Resume, Mapping, Settings, SaveCart, SaveState, LoadState, Close, Restart, PauseCount };
    enum Setting { Brightness, CpuClock, GeneratorAudio, MenuLevel, SettingCount };
    static constexpr const char *PauseLabels[PauseCount] = {
        "Resume", "Controls / Button mapping", "Settings", "Save cartridge", "Save state", "Load state",
        "Close game", "Back to OpenOSC"
    };
    static_assert(PauseCount <= View::Rows);

    void render();
    void libraryView(View &view);
    void controlsView(View &view);
    void settingsView(View &view);
    void brightnessView(View &view);
    void clockView(View &view);
    void poll(uint32_t now);
    void library(uint32_t keys);
    void cores(uint32_t keys);
    void pause(uint32_t keys);
    void controls(uint32_t keys);
#if OPENOSC_BOARD == 703
    void openRadio();
    void closeRadio();
    void radioKeys(uint32_t now);
    Radio radio_;
#endif
    void openSettings(Page parent);
    void settingsKeys(uint32_t keys);
    void brightnessKeys(uint32_t keys);
    void loadBrightness();
    void clockKeys(uint32_t keys);
    void startUsbAtActiveClock();
    bool initializeStorage();
    void countRoms();
    bool selectedRom();
    bool chooseCore();
    void launch();
    void resume();
    void stopGameAudio();
    void finish(Exit exit, bool preserve = true);
    void leave(Exit exit);
    void gameFrame(uint32_t now);
    void openControls(Page parent);
    void loadBindings();
    void persistBindings(const Bindings &newBindings);
    const char *save(RgSaveKind kind, bool quiet, bool periodic = false);
    const char *stepCheckpoint(bool drain = false);
    void loadAutoMinutes();
    const char *setAutoMinutes(unsigned minutes);
    const char *stopAutoCheckpoint();
    void restartAutoTimer() { autoTimer_.reset(Board::milliseconds()); }
    const char *restore(RgSaveKind kind, const SaveVersion *version = nullptr, bool automatic = false);
    void openStates(bool automatic = false);
    void statesView(View &view);
    void stateKeys(uint32_t keys);
    void deleteStateKeys(uint32_t keys);
    void intervalKeys(uint32_t keys);

    NorFlash nor_;
    BlockDevice disk_{nor_};
    Filesystem fs_{disk_};
    Video video_;
    FrameClock clock_;
    BatteryMonitor battery_;
    Scaler scaler_;
    Input input_;
    Rom rom_;
    RgHostV3 services_{};
    Core core_;
    RgCoreHeader chosen_{};
    Bindings bindings_{};
    char romName_[256]{}, romPath_[PathSize]{}, corePath_[PathSize]{};
    char storageError_[64]{};
    Page page_ = Page::Library, menuParent_ = Page::Pause;
    unsigned choice_ = 0, firstVisible_ = 0, romCount_ = 0, pauseChoice_ = 0;
    unsigned settingChoice_ = 0, clockChoice_ = 0;
    unsigned action_ = 0, actionCount_ = 0, actions_[RG_ACTION_COUNT]{}, mapFirst_ = 0;
    uint8_t proposed_ = RG_UNBOUND;
    uint8_t brightness_ = 65, brightnessPreview_ = 65;
    const char *notice_ = "";
    uint32_t autosave_ = 0, resumeKeys_ = 0, gameEdges_ = 0;
    uint32_t savedRamBytes_ = 0, savedRamCrc_ = 0;
    SaveSlot loadedStateSlot_ = SaveSlot::Automatic;
    SaveVersion stateVersions_[2]{};
    unsigned stateChoice_ = 0, stateCount_ = 0;
    unsigned intervalChoice_ = 0;
    bool showingAuto_ = false, clearPair_ = false;
    char stateNotice_[48]{};
    SaveCheckpoint checkpoint_;
    AutoStateTimer autoTimer_;
    unsigned autoMinutes_ = AutoStateTimer::DefaultMinutes;
    SaveSlot loadedAutoSlot_ = SaveSlot::Automatic;
    RgSaveKind checkpointKind_ = RG_SRAM;
    const char *autoStateStatus_ = "";
    uint32_t checkpointBytes_ = 0, checkpointCrc_ = 0;
    unsigned audioLead_ = UsbPcmLead;
    bool ready_ = false, redraw_ = true, releasedToResume_ = true;
    bool generatorEnabled_ = false, generatorPlaying_ = false, skippedVideo_ = false;
#if OPENOSC_BOARD == 703
    bool testingGenerator_ = false;
    bool toneHigh_ = false, toneLow_ = false;
    uint32_t toneStarted_ = 0;
    MenuMusic music_;
    uint8_t menuLevel_ = 40;
    void serviceMenuAudio();
    void changeMusic(int direction, bool store);
    char musicNotice_[48]{};
#endif
    bool producedPcm_ = false;
    uint32_t lastGamePresentMs_ = 0;
    GameVolume volume_;
    uint32_t volumeShownAt_ = 0;
    bool volumeVisible_ = false;
    bool usbReady_ = false, usbStreaming_ = false, usbWaitingSupply_ = false;
    int16_t samples_[RG_AUDIO_FRAME_CAPACITY]{};
    Exit pendingExit_ = Exit::None;
};

void App::countRoms() {
    romCount_ = 0;
    if (!ready_) return;
    Directory list(RomsPath);
    while (list.next())
        if (romEntry(list.name())) ++romCount_;
    if (list.result() != FR_OK) notice_ = "Cannot read the ROM directory.";
    if (choice_ >= romCount_) choice_ = romCount_ ? romCount_ - 1 : 0;
    firstVisible_ = choice_ < View::Rows ? 0 : choice_ - View::Rows + 1;
}

bool App::selectedRom() {
    if (!ready_ || !romCount_) return false;
    Directory list(RomsPath);
    unsigned index = 0;
    while (list.next()) {
        if (!romEntry(list.name()) || index++ != choice_) continue;
        if (!filePath(romPath_, RomsPath, list.name())) break;
        std::strncpy(romName_, list.name(), sizeof(romName_) - 1);
        return true;
    }
    notice_ = "ROM unavailable. Check the disk.";
    return false;
}

void App::libraryView(View &view) {
    char sub[48];
    if (romCount_) std::snprintf(sub, sizeof(sub), "%u / %u   ROM LIBRARY", choice_ + 1, romCount_);
    else std::strcpy(sub, "ROM LIBRARY");
    view.start("Retro-Go", sub);
    if (!ready_) view.message("Storage unavailable", storageError_);
    else if (!romCount_) view.message("No games found", "Copy ROMs to /openosc/games/roms.");
    else {
        Directory list(RomsPath);
        unsigned index = 0;
        while (index < firstVisible_ + View::Rows && list.next()) {
            if (!romEntry(list.name())) continue;
            const unsigned i = index++;
            if (i < firstVisible_) continue;
            view.row(i - firstVisible_, list.name(), "", i == choice_);
        }
    }
#if OPENOSC_BOARD == 703
    view.footer("MENU Play F2 Setup F3 Keys F4 OpenOSC MODE Radio", notice_);
#else
    view.footer("MENU Play  F2 Settings  F3 Controls  F4 OpenOSC", notice_);
#endif
}

void App::settingsView(View &view) {
    view.start("Settings", "");
    char level[8];
    std::snprintf(level, sizeof(level), "%u%%", unsigned(brightness_));
    view.row(Brightness, "Brightness", level, settingChoice_ == Brightness);
    const auto active = ClockControl::activeMode();
    char frequency[12] = "-- MHz";
    if (active < RunModeCount)
        std::snprintf(frequency, sizeof(frequency), "%u MHz", unsigned(RunModes[active].coreHz / 1000000u));
    view.row(CpuClock, "CPU clock", frequency, settingChoice_ == CpuClock);
#if OPENOSC_BOARD == 703
    view.row(GeneratorAudio, "Generator audio", generatorEnabled_ ? "On" : "Off",
             settingChoice_ == GeneratorAudio);
    char musicLevel[10];
    std::snprintf(musicLevel, sizeof musicLevel, "%u%%", unsigned(menuLevel_));
    view.row(MenuLevel, "Menu music", musicLevel, settingChoice_ == MenuLevel);
    constexpr unsigned usbRow = SettingCount;
#else
    constexpr unsigned usbRow = GeneratorAudio;
#endif
    if (usb::ClockPolicy::allows(active)) {
        const char *status = usbReady_ ? "Ready" : usbWaitingSupply_ ? "Waiting" : "Failed";
        view.row(usbRow, "USB game audio", usbStreaming_ ? "Streaming" : status, false);
    } else {
        view.row(usbRow, "USB audio needs 200 MHz", "Off", false);
    }
#if OPENOSC_BOARD == 703
    if (settingChoice_ == MenuLevel) {
        view.footer("LEFT/RIGHT Level   MENU Save   F2 Back",
                    *notice_ ? notice_ : generatorEnabled_ ? "0% is quiet. Game volume is separate." :
                                                            "Enable Generator audio to listen.");
        return;
    }
    if (settingChoice_ == GeneratorAudio) {
        view.footer(generatorEnabled_ ? "MENU Off   F3 Test tones   F2 Back" :
                                        "MENU Enable and save   F2 Back",
                    *notice_ ? notice_ : "Powered AUX only. Disconnect test leads.");
        return;
    }
#endif
    view.footer("MENU Select   F2 Back", notice_);
}

void App::brightnessView(View &view) {
    view.start("Brightness", "");
    char level[8];
    std::snprintf(level, sizeof(level), "%u%%", unsigned(brightnessPreview_));
    view.row(0, "Level", level, true);
    view.footer("LEFT/RIGHT Adjust   MENU Save   F2 Cancel", notice_);
}

void App::clockView(View &view) {
    view.start("CPU clock", "UNTIL RESTART");
    const auto active = ClockControl::activeMode();
    for (unsigned i = 0; i < CpuSpeedCount; ++i) {
        char frequency[32];
        const unsigned speed = CpuSpeeds[i];
        std::snprintf(frequency, sizeof frequency, "%u MHz%s", speed, speed > 280 ? " (overclock)" : "");
        const bool running = clockMode(speed) == active;
        view.row(i, frequency, running ? "Active" : "", i == clockChoice_);
    }
    view.footer("UP/DOWN Choose   MENU Apply   F2 Back", notice_);
}

void App::controlsView(View &view) {
    view.start("Button mapping", chosen_.id);
    for (unsigned i = mapFirst_; i < actionCount_ && i < mapFirst_ + View::Rows; ++i) {
        const auto action = actions_[i];
        const unsigned key = bindings_[action];
        view.row(i - mapFirst_, ActionNames[action], assignable(key) ? KeyNames[key] : "Unbound",
                 action_ == i);
    }
    view.footer("MENU Change  F2 Back  F3 Clear  F4 Defaults", notice_);
}

void App::render() {
    char charge[24] = "BAT --%  --.-- V";
    const auto &battery = battery_.state();
    if (battery.measured) {
        const unsigned centivolts = (battery.millivolts + 5u) / 10u;
        std::snprintf(charge, sizeof(charge), "BAT %u%%  %u.%02u V", unsigned(battery.percent),
                      centivolts / 100, centivolts % 100);
    }
    View view{Canvas(video_.back()), charge};
    switch (page_) {
    case Page::Library: libraryView(view); break;
    case Page::Cores:
        view.start("Choose emulator", romName_);
        view.row(0, chosen_.id, "", true);
        view.row(1, "Game audio", chosen_.abi >= 4 ? "Available" : "Silent", false);
#if OPENOSC_BOARD == 703
        if (chosen_.abi >= 4)
            view.row(2, "Generator audio", generatorEnabled_ ? "On" : "Off", false);
#endif
        view.footer("UP/DOWN Core  MENU Play  F2 Back  F3 Controls", notice_);
        break;
    case Page::Pause:
        view.start("Paused", romName_);
        for (unsigned i = 0; i < PauseCount; ++i) view.row(i, PauseLabels[i], "", i == pauseChoice_);
        if (pendingExit_ == Exit::PowerOff)
            view.footer("MENU Power off without save   F2 Cancel", notice_);
        else if (pendingExit_ != Exit::None)
            view.footer("MENU Exit without save   F2 Cancel", notice_);
        else
            view.footer("MENU Select    F2 Resume", notice_);
        break;
    case Page::States: statesView(view); break;
    case Page::StateDelete:
        view.start("Confirm deletion", romName_);
        view.message(stateNotice_, showingAuto_ ? "New auto saves follow your interval." : "");
        view.footer("MENU Delete   F2 Cancel", notice_);
        break;
    case Page::AutoInterval:
        view.start("Auto-save interval", romName_);
        for (unsigned i = 0; i < 4; ++i)
            view.row(i, IntervalLabels[i], AutoIntervals[i] == autoMinutes_ ? "Current" : "", i == intervalChoice_);
        view.footer("MENU Apply   F2 Cancel", autoStateStatus_);
        break;
    case Page::Controls: controlsView(view); break;
    case Page::Settings: settingsView(view); break;
    case Page::Brightness: brightnessView(view); break;
    case Page::CpuClock: clockView(view); break;
    case Page::Capture:
        view.start("Change binding", ActionNames[actions_[action_]]);
        view.message("Press the new physical key",
                     chosen_.abi >= 4 ? "AUTO and HOLD adjust volume." : "");
        view.footer("MENU Keep current binding");
        break;
    case Page::Confirm: {
        view.start("Confirm binding", ActionNames[actions_[action_]]);
        const auto previous = std::find(bindings_.begin(), bindings_.end(), proposed_);
        const unsigned other = previous - bindings_.begin();
        const char *hint = other < bindings_.size() && other != actions_[action_]
                         ? "Swaps the two assignments." : "";
        view.message(KeyNames[proposed_], hint);
        view.footer("MENU Confirm    F2 Cancel");
        break;
    }
#if OPENOSC_BOARD == 703
    case Page::Radio: {
        Canvas canvas(video_.back());
        radio_.draw(canvas, charge, notice_);
        break;
    }
#else
    case Page::Radio: return;
#endif
    case Page::Playing: return;
    }
    video_.present();
    redraw_ = false;
}

bool App::chooseCore() {
    if (!selectedRom()) return false;
    const auto result = findCore(extensionOf(romName_), chosen_, corePath_);
    if (result != ModuleStatus::Ok) notice_ = describe(result);
    return result == ModuleStatus::Ok;
}

void App::loadBindings() {
    std::copy_n(chosen_.defaults, bindings_.size(), bindings_.begin());
    Bindings persisted{};
    uint32_t bytes = 0;
    auto result = SavePair(ControlsPath, chosen_.id, 0, "bind").load(persisted.data(), persisted.size(), bytes);
    if (result == SaveStatus::Ok && bytes == persisted.size() && validBindings(persisted, chosen_.action_mask))
        bindings_ = persisted;
    else if (result != SaveStatus::Empty)
        notice_ = "Cannot load mapping. Defaults selected.";
    reserveVolumeKeys(bindings_, chosen_.abi);
}

void App::persistBindings(const Bindings &bindings) {
    const auto result = SavePair(ControlsPath, chosen_.id, 0, "bind").write(bindings.data(), bindings.size());
    if (result == SaveStatus::Ok) {
        bindings_ = bindings;
        notice_ = "Mapping saved.";
    } else {
        notice_ = describe(result);
    }
}

void App::openControls(Page parent) {
    menuParent_ = parent;
    page_ = Page::Controls;
    action_ = actionCount_ = mapFirst_ = 0;
    for (unsigned i = 0; i < RG_ACTION_COUNT; ++i)
        if (chosen_.action_mask & (1u << i)) actions_[actionCount_++] = i;
}

void App::loadAutoMinutes() {
    autoMinutes_ = AutoStateTimer::DefaultMinutes;
    autoStateStatus_ = "";
    loadedAutoSlot_ = SaveSlot::Automatic;
    restartAutoTimer();
    if (!core_.snapshots()) {
        autoMinutes_ = 0;
        return;
    }
    const SavePair settings(SavesPath, core_.info().id, rom_.identity(), "acfg");
    uint8_t minutes = 0;
    uint32_t count = 0;
    const auto status = settings.load(&minutes, sizeof(minutes), count);
    if (status == SaveStatus::Empty) return;
    if (status == SaveStatus::Ok && count == sizeof(minutes) && AutoStateTimer::valid(minutes)) {
        autoMinutes_ = minutes;
    } else {
        autoMinutes_ = 0;
        autoStateStatus_ = "Auto setting unreadable. Select an interval.";
    }
}

const char *App::setAutoMinutes(unsigned minutes) {
    if (!AutoStateTimer::valid(minutes)) return "Unsupported autosave interval.";
    if (const char *error = stopAutoCheckpoint()) return error;
    const uint8_t stored = static_cast<uint8_t>(minutes);
    const SavePair settings(SavesPath, core_.info().id, rom_.identity(), "acfg");
    const auto status = settings.write(&stored, sizeof(stored));
    if (status != SaveStatus::Ok) {
        if (!minutes) {
            autoMinutes_ = 0;
            autoStateStatus_ = "Off for this session. Setting not saved.";
            return autoStateStatus_;
        }
        return describe(status);
    }
    autoMinutes_ = minutes;
    autoStateStatus_ = minutes ? "" : "Automatic states off.";
    return nullptr;
}

const char *App::stopAutoCheckpoint() {
    restartAutoTimer();
    if (!checkpoint_.active() || checkpointKind_ != RG_STATE) return nullptr;
    const auto status = checkpoint_.cancel();
    autoStateStatus_ = status == SaveStatus::Ok ? "" : describe(status);
    return status == SaveStatus::Ok ? nullptr : autoStateStatus_;
}

const char *App::stepCheckpoint(bool drain) {
    do {
        const auto status = checkpoint_.step();
        if (status != SaveStatus::Ok) {
            if (checkpointKind_ != RG_STATE) return describe(status);
            // Optional full-state failures must not block playing or a later
            // manual cartridge save. Report them in the save-state menu.
            autoStateStatus_ = describe(status);
            return nullptr;
        }
        Watchdog::progress();
    } while (drain && checkpoint_.active());
    if (!checkpoint_.active()) {
        if (checkpointKind_ == RG_SRAM) {
            savedRamBytes_ = checkpointBytes_;
            savedRamCrc_ = checkpointCrc_;
        } else {
            autoStateStatus_ = "Automatic state saved.";
            loadedAutoSlot_ = SaveSlot::Automatic;
        }
    }
    return nullptr;
}

const char *App::save(RgSaveKind kind, bool quiet, bool periodic) {
    if (checkpoint_.active()) {
        if (periodic) return nullptr;
        // Finish the active snapshot before reusing its buffer.
        if (const char *error = stepCheckpoint(true)) return error;
    }
    if (!core_.snapshots()) return quiet ? nullptr : "Core does not support saving.";
    const uint32_t bytes = core_.save(kind, snapshot, sizeof(snapshot));
    if (!bytes && periodic && kind == RG_STATE) {
        autoMinutes_ = 0; // Unsupported by this core; avoid repeated probes.
        return "Core does not support automatic states.";
    }
    if (!bytes)
        return quiet ? nullptr : kind == RG_SRAM ? "This cartridge has no battery save." :
                                                    "Core does not support save states.";
    if (bytes > sizeof(snapshot)) {
        if (periodic && kind == RG_STATE) autoMinutes_ = 0;
        return "Save exceeds runtime memory limit.";
    }
    // On the 90-second timer avoid reading both flash generations when SRAM
    // matches the last successfully restored or written cartridge record.
    const auto crc = periodic || kind == RG_SRAM ? Crc32::compute(snapshot, bytes) : 0u;
    if (periodic && kind == RG_SRAM && bytes == savedRamBytes_ && crc == savedRamCrc_) return nullptr;
    const char *record = kind == RG_SRAM ? "sram" : periodic ? "auto" : "state";
    const SavePair pair(SavesPath, core_.info().id, rom_.identity(), record);
    if (periodic) {
        checkpointBytes_ = bytes;
        checkpointCrc_ = crc;
        checkpointKind_ = kind;
        if (kind == RG_STATE) autoStateStatus_ = "Saving automatic state...";
        checkpoint_.start(pair, snapshot, bytes, crc, kind == RG_STATE ? loadedAutoSlot_ : SaveSlot::Automatic);
        return nullptr;
    }
    const auto result = pair.write(snapshot, bytes, kind == RG_STATE ? loadedStateSlot_ : SaveSlot::Automatic);
    if (result == SaveStatus::Ok && kind == RG_STATE) loadedStateSlot_ = SaveSlot::Automatic;
    if (result == SaveStatus::Ok && kind == RG_SRAM) {
        savedRamBytes_ = bytes;
        savedRamCrc_ = crc;
    }
    return result == SaveStatus::Ok ? nullptr : describe(result);
}

const char *App::restore(RgSaveKind kind, const SaveVersion *version, bool automatic) {
    if (checkpoint_.active()) {
        if (const char *error = stepCheckpoint(true)) return error;
    }
    if (!core_.snapshots()) return kind == RG_SRAM ? nullptr : "Core does not support loading.";
    uint32_t bytes = 0;
    const char *fileKind = automatic ? "auto" : kind == RG_STATE ? "state" : "sram";
    const SavePair pair(SavesPath, core_.info().id, rom_.identity(), fileKind);
    const auto result = version ? pair.loadVersion(*version, snapshot, sizeof(snapshot), bytes)
                                : pair.load(snapshot, sizeof(snapshot), bytes);
    if (kind == RG_SRAM && result == SaveStatus::Empty) return nullptr;
    if (result != SaveStatus::Ok) return describe(result);
    const auto loaded = core_.restore(kind, snapshot, bytes);
    if (version) {
        if (loaded == RG_ROM_IO) return "State read OK. Could not read game ROM.";
        if (loaded == RG_BAD_SAVE) return "Core rejected state. Check game and core.";
        if (loaded == RG_OK) {
            if (automatic) loadedAutoSlot_ = version->slot;
            else {
                loadedStateSlot_ = version->slot;
                loadedAutoSlot_ = SaveSlot::Automatic;
            }
            restartAutoTimer();
        }
    }
    if (loaded == RG_OK && kind == RG_SRAM) {
        savedRamBytes_ = bytes;
        savedRamCrc_ = Crc32::compute(snapshot, bytes);
    }
    return loaded == RG_OK ? nullptr : describe(loaded);
}

void App::launch() {
    savedRamBytes_ = 0;
    loadedStateSlot_ = SaveSlot::Automatic;
    profile::loadStart();
    const auto result = core_.load(corePath_);
    if (result != ModuleStatus::Ok) {
        notice_ = describe(result);
        return;
    }
    chosen_ = core_.info();
    if (!rom_.open(romPath_)) {
        notice_ = "Storage error while opening ROM.";
        core_.unload();
        return;
    }
    services_ = {rom_.services(chosen_), nullptr, 0};
    if (chosen_.abi >= 3) {
        services_.workspace = core_.snapshots() ? cartridgeWorkspace : snapshot;
        services_.workspace_bytes = core_.snapshots() ? sizeof(cartridgeWorkspace) : sizeof(snapshot);
    }
    const auto started = core_.open(services_, rom_.size());
    core_.setVideoMode(rom_.finishOpen());
    if (started != RG_OK) {
        notice_ = describe(started);
        finish(Exit::Close, false);
        return;
    }
    if (const auto message = restore(RG_SRAM)) notice_ = message;
    loadAutoMinutes();
    loadBindings();
    autosave_ = Board::milliseconds();
    const auto &mode = core_.videoMode();
    scaler_.configure(mode.width, mode.height);
    releasedToResume_ = true;
    resume();
}

void App::resume() {
    audioQuiet();
    if (generatorEnabled_ && core_.info().abi >= 4) {
        generatorPlaying_ = audioStart();
        if (!generatorPlaying_) {
            generatorEnabled_ = false;
            notice_ = "Generator audio could not start.";
            page_ = Page::Pause;
            redraw_ = true;
            return;
        }
    }
    resumeKeys_ = input_.held();
    volumeVisible_ = false;
    skippedVideo_ = false;
    producedPcm_ = false;
    lastGamePresentMs_ = Board::milliseconds();
    autoTimer_.resume(lastGamePresentMs_);
    gameEdges_ = 0;
    page_ = Page::Playing;
    profile::resumed();
    const auto &mode = core_.videoMode();
    clock_.begin(mode.period_num, mode.period_den);
}

void App::stopGameAudio() {
    audioQuiet();
    generatorPlaying_ = false;
    audioLead_ = UsbPcmLead;
    usbPcmReset();
}

void App::finish(Exit exit, bool preserve) {
    stopGameAudio();
    redraw_ = true;
    if (!preserve) checkpoint_.cancel();
    if (preserve) {
        if (const auto message = save(RG_SRAM, true)) {
            notice_ = message;
            pendingExit_ = exit;
            page_ = Page::Pause;
            return;
        }
    }
    pendingExit_ = Exit::None;
    core_.unload();
    rom_.close();
    if (exit != Exit::Close) leave(exit);
    page_ = Page::Library;
    countRoms();
}

void App::leave(Exit exit) {
    audioStop();
    if (!fs_.unmount()) {
        notice_ = "Storage sync failed. Retry before leaving.";
        return;
    }
    ready_ = false;
    if (!nor_.restoreLegacyAddressing()) {
        notice_ = "Cannot reset SPI flash address mode.";
        return;
    }
    usbAudioStop();
    if (exit == Exit::PowerOff) PowerControl::powerOff();
    // A library exit uses F4. Hand the boot selector a released key.
    View view{Canvas(video_.back())};
    view.start("Back to OpenOSC", "");
    view.message("Release F4 to restart.");
    video_.present();
    unsigned released = 0;
    while (released < 20) {
        released = (Keypad::read() & Keypad::F4) ? 0 : released + 1;
        Watchdog::heartbeat();
        Board::delay(1);
    }
    SystemReset::now();
}

void App::library(uint32_t keys) {
#if OPENOSC_BOARD == 703
    if (keys & Keypad::Mode) {
        openRadio();
        return;
    }
#endif
    if (keys & Keypad::F4) {
        finish(Exit::Restart);
        return;
    }
    step(choice_, romCount_, keys);
    if (choice_ < firstVisible_) firstVisible_ = choice_;
    if (choice_ >= firstVisible_ + View::Rows) firstVisible_ = choice_ - View::Rows + 1;
    if ((keys & Accept) && chooseCore()) {
        RgCoreHeader second{};
        char path[PathSize];
        if (findCore(extensionOf(romName_), second, path, chosen_.id) == ModuleStatus::Ok)
            page_ = Page::Cores;
        else
            launch();
    } else if ((keys & Keypad::F3) && chooseCore()) {
        loadBindings();
        openControls(Page::Library);
    } else if (keys & Keypad::F2) {
        openSettings(Page::Library);
    }
}

void App::cores(uint32_t keys) {
    if (keys & Keypad::F2) {
        page_ = Page::Library;
    } else if (keys & Accept) {
        launch();
    } else if (keys & Keypad::F3) {
        loadBindings();
        openControls(Page::Cores);
    } else if (keys & (Keypad::Up | Keypad::Down)) {
        RgCoreHeader next{};
        char path[PathSize];
        const auto *extension = extensionOf(romName_);
        const bool reverse = keys & Keypad::Up;
        auto result = findCore(extension, next, path, chosen_.id, reverse);
        if (result == ModuleStatus::Missing) result = findCore(extension, next, path, nullptr, reverse);
        if (result == ModuleStatus::Ok) {
            chosen_ = next;
            std::strcpy(corePath_, path);
        } else {
            notice_ = describe(result);
        }
    }
}

void App::pause(uint32_t keys) {
    if (!releasedToResume_) return;
    if (pendingExit_ != Exit::None) {
        if (keys & Accept) finish(pendingExit_, false);
        else if (keys & Keypad::F2) {
            pendingExit_ = Exit::None;
            notice_ = "";
        }
        return;
    }
    step(pauseChoice_, PauseCount, keys);
    if (keys & Keypad::F2) {
        resume();
        return;
    }
    if (!(keys & Accept)) return;
    switch (pauseChoice_) {
    case Resume: resume(); break;
    case Mapping: openControls(Page::Pause); break;
    case Settings: openSettings(Page::Pause); break;
    case SaveCart: notice_ = save(RG_SRAM, false); if (!notice_) notice_ = "Cartridge saved."; break;
    case SaveState: notice_ = save(RG_STATE, false); if (!notice_) notice_ = "State saved."; break;
    case LoadState: openStates(); break;
    case Close: finish(Exit::Close); break;
    case Restart: finish(Exit::Restart); break;
    }
}

void App::openStates(bool automatic) {
    if (!core_.snapshots()) {
        notice_ = "Core does not support loading.";
        return;
    }
    if (checkpoint_.active()) {
        if (const char *error = stepCheckpoint(true)) {
            notice_ = error;
            return;
        }
    }
    showingAuto_ = automatic;
    const SavePair pair(SavesPath, core_.info().id, rom_.identity(), automatic ? "auto" : "state");
    const auto status = pair.versions(stateVersions_);
    stateChoice_ = 0;
    stateCount_ = status == SaveStatus::Ok ? (stateVersions_[1].slot == SaveSlot::Automatic ? 1 : 2) : 0;
    notice_ = status == SaveStatus::Ok ? "" : status == SaveStatus::Empty ? "No states in this list." : describe(status);
    page_ = Page::States;
}

void App::statesView(View &view) {
    view.start(showingAuto_ ? "Auto states" : "Manual states", romName_);
    for (unsigned i = 0; i < stateCount_; ++i) {
        char number[12];
        std::snprintf(number, sizeof(number), "#%lu", static_cast<unsigned long>(stateVersions_[i].generation));
        view.row(i, i == 0 ? "Latest" : "Previous", number, i == stateChoice_);
    }
    char interval[12] = "Off";
    if (autoMinutes_) std::snprintf(interval, sizeof(interval), "%u min", autoMinutes_);
    view.row(stateCount_, "Auto-save interval", interval, stateChoice_ == stateCount_);
    view.row(stateCount_ + 1, showingAuto_ ? "Clear auto states" : "Clear manual states", "", stateChoice_ == stateCount_ + 1);
    view.footer(stateChoice_ < stateCount_ ? "L/R Manual/Auto  MENU Load  F3 Delete  F2 Back" :
                                             "L/R Manual/Auto  MENU Select  F2 Back",
                showingAuto_ && !*notice_ ? autoStateStatus_ : notice_);
}

void App::stateKeys(uint32_t keys) {
    if (keys & Keypad::F2) {
        page_ = Page::Pause;
        return;
    }
    if (keys & (Keypad::Left | Keypad::Right)) {
        openStates(!showingAuto_);
        return;
    }
    step(stateChoice_, stateCount_ + 2, keys);
    const bool one = stateChoice_ < stateCount_;
    if ((one && (keys & Keypad::F3)) || (stateChoice_ == stateCount_ + 1 && (keys & Accept))) {
        clearPair_ = !one;
        const char *name = showingAuto_ ? "auto" : "manual";
        if (clearPair_) std::snprintf(stateNotice_, sizeof(stateNotice_), "Delete all %s states for this game?", name);
        else std::snprintf(stateNotice_, sizeof(stateNotice_), "Delete %s state #%lu?", name,
                           static_cast<unsigned long>(stateVersions_[stateChoice_].generation));
        page_ = Page::StateDelete;
        return;
    }
    if (!(keys & Accept)) return;
    if (stateChoice_ == stateCount_) {
        intervalChoice_ = 0;
        for (unsigned i = 0; i < 4; ++i)
            if (AutoIntervals[i] == autoMinutes_) intervalChoice_ = i;
        page_ = Page::AutoInterval;
        return;
    }
    const auto &version = stateVersions_[stateChoice_];
    if (const auto error = restore(RG_STATE, &version, showingAuto_)) {
        notice_ = error;
        return;
    }
    std::snprintf(stateNotice_, sizeof(stateNotice_), "Loaded %s state #%lu.", showingAuto_ ? "auto" : "manual",
                  static_cast<unsigned long>(version.generation));
    notice_ = stateNotice_;
    page_ = Page::Pause;
}

void App::deleteStateKeys(uint32_t keys) {
    if (keys & Keypad::F2) { page_ = Page::States; return; }
    if (!(keys & Accept)) return;
    if (showingAuto_) {
        if (const auto error = stopAutoCheckpoint()) { notice_ = error; return; }
    }
    const SavePair pair(SavesPath, core_.info().id, rom_.identity(), showingAuto_ ? "auto" : "state");
    const SaveSlot removed = clearPair_ ? SaveSlot::Automatic : stateVersions_[stateChoice_].slot;
    const auto result = clearPair_ ? pair.removeAll() : pair.removeVersion(stateVersions_[stateChoice_]);
    auto &protectedSlot = showingAuto_ ? loadedAutoSlot_ : loadedStateSlot_;
    if (result == SaveStatus::Ok && (clearPair_ || protectedSlot == removed)) protectedSlot = SaveSlot::Automatic;
    openStates(showingAuto_);
    notice_ = result == SaveStatus::Ok ? "Deleted." : describe(result);
}

void App::intervalKeys(uint32_t keys) {
    if (keys & Keypad::F2) { page_ = Page::States; return; }
    step(intervalChoice_, 4, keys);
    if (!(keys & Accept)) return;
    const char *error = setAutoMinutes(AutoIntervals[intervalChoice_]);
    page_ = Page::States;
    notice_ = error ? error : "Auto-save interval saved.";
}

void App::openSettings(Page parent) {
    menuParent_ = parent;
    settingChoice_ = Brightness;
    page_ = Page::Settings;
}

#if OPENOSC_BOARD == 703
namespace {
SavePair musicPreference() { return SavePair(ControlsPath, "menubgm", 0, "cfg"); }
}

void App::serviceMenuAudio() {
    // When enabled, drive midscale even at 0% instead of floating the AUX input.
    if (!generatorEnabled_ || testingGenerator_) return;
    if (!audioRunning() && !audioStart()) {
        generatorEnabled_ = false;
        notice_ = "Generator unavailable. Check Settings.";
        redraw_ = true;
        return;
    }
    constexpr unsigned Block = 128;
    if (audioQueued() < 1024) {
        music_.render(samples_, Block, menuLevel_);
        audioSubmit(samples_, Block);
    }
}

void App::changeMusic(int direction, bool store) {
    menuLevel_ = uint8_t(std::clamp(int(menuLevel_) + 10 * direction, 0, 100));
    if (store) {
        const auto result = ready_ ? musicPreference().write(&menuLevel_, 1) : SaveStatus::Io;
        notice_ = result == SaveStatus::Ok ? "Menu level saved." : "Level not saved.";
    } else {
        std::snprintf(musicNotice_, sizeof musicNotice_, "Menu music %u%%", unsigned(menuLevel_));
        notice_ = musicNotice_;
    }
}
#endif

#if OPENOSC_BOARD == 703
namespace {
SavePair radioPreference() { return SavePair(ControlsPath, "radio", 0, "cfg"); }
static_assert(sizeof(cartridgeWorkspace) >= Radio::SampleMemory);
static_assert(sizeof(snapshot) >= sizeof(RadioSpectrum::Memory));
}

// Only from the library: no game or save is using the workspaces then.
void App::openRadio() {
    if (checkpoint_.active()) return;
    Radio::Settings settings;
    uint32_t bytes = 0;
    if (ready_ && (radioPreference().load(&settings, sizeof settings, bytes) != SaveStatus::Ok ||
                   bytes != sizeof settings)) settings = {};
    if (generatorEnabled_ && !audioRunning() && !audioStart()) generatorEnabled_ = false;
    if (!radio_.start(cartridgeWorkspace, *reinterpret_cast<RadioSpectrum::Memory *>(snapshot), settings)) {
        notice_ = "Scope input could not start.";
        return;
    }
    radio_.sound(generatorEnabled_);
    page_ = Page::Radio;
}

void App::closeRadio() {
    const auto settings = radio_.stop();
    if (ready_) radioPreference().write(&settings, sizeof settings);
    page_ = Page::Library;
    redraw_ = true;
}

void App::radioKeys(uint32_t now) {
    const auto keys = input_.pressed();
    if (keys) notice_ = "";
    if (keys & Keypad::F2) {
        closeRadio();
        return;
    }
    if (keys & Keypad::F3) {
        // The same explicit switch as in Settings, for this session only.
        generatorEnabled_ = !generatorEnabled_;
        if (generatorEnabled_) {
            generatorEnabled_ = audioStart();
            notice_ = generatorEnabled_ ? "Powered AUX input only. Generator jack is live." : "Generator unavailable.";
            radio_.sound(generatorEnabled_);
        } else {
            radio_.sound(false);
            audioStop();
        }
    }
    radio_.keys(keys, input_.held(), now);
    if (radio_.poll(now)) redraw_ = true;
    if (!radio_.running()) {
        closeRadio();
        notice_ = "Scope input stopped.";
    }
}
#endif

void App::settingsKeys(uint32_t keys) {
#if OPENOSC_BOARD == 703
    if (testingGenerator_) {
        audioQuiet();
        testingGenerator_ = false;
    }
#endif
    if (keys & Keypad::F2) {
        page_ = menuParent_;
        return;
    }
#if OPENOSC_BOARD == 703
    if (settingChoice_ == GeneratorAudio && (keys & Keypad::F3)) {
        if (!generatorEnabled_) {
            notice_ = "Press MENU to enable generator audio first.";
        } else {
            audioQuiet();
            if (!audioStartTestTone()) {
                notice_ = "Could not start generator test.";
                return;
            }
            toneStarted_ = Board::milliseconds();
            toneHigh_ = toneLow_ = false;
            testingGenerator_ = true;
            notice_ = "Testing generator output...";
        }
        return;
    }
    step(settingChoice_, SettingCount, keys);
    if (settingChoice_ == MenuLevel) {
        const int direction = bool(keys & Keypad::Right) - bool(keys & Keypad::Left);
        if (direction || (keys & Accept)) changeMusic(direction, keys & Accept);
        return;
    }
#else
    step(settingChoice_, GeneratorAudio, keys);
#endif
    if (!(keys & Accept)) return;
    if (settingChoice_ == Brightness) {
        brightnessPreview_ = brightness_;
        page_ = Page::Brightness;
    } else if (settingChoice_ == GeneratorAudio) {
        if (menuParent_ == Page::Pause && core_.info().abi < 4) {
            notice_ = "Select the updated gb emulator for audio.";
            return;
        }
        generatorEnabled_ = !generatorEnabled_;
        if (!generatorEnabled_) audioStop();
        if (!ready_ || GeneratorSetting().save(generatorEnabled_) != SaveStatus::Ok)
            notice_ = "Not saved. Check setting after restart.";
        else
            notice_ = generatorEnabled_ ? "Saved. Use gb and a powered AUX input." :
                                          "Generator audio off. Saved.";
    } else {
        const auto active = ClockControl::activeMode();
        clockChoice_ = 0;
        for (unsigned i = 0; i < CpuSpeedCount; ++i)
            if (clockMode(CpuSpeeds[i]) == active) clockChoice_ = i;
        page_ = Page::CpuClock;
    }
}

void App::loadBrightness() {
    if (ready_) {
        uint8_t saved = 0;
        uint32_t bytes = 0;
        if (brightnessRecord().load(&saved, sizeof(saved), bytes) == SaveStatus::Ok &&
            bytes == sizeof(saved) && saved >= BrightnessMin && saved <= BrightnessMax)
            brightness_ = saved;
    }
    PowerControl::brightness(brightness_);
}

void App::brightnessKeys(uint32_t keys) {
    if (keys & Keypad::F2) {
        PowerControl::brightness(brightness_);
        page_ = Page::Settings;
        return;
    }
    const int direction = bool(keys & Keypad::Right) - bool(keys & Keypad::Left);
    if (direction) {
        brightnessPreview_ = std::clamp(brightnessPreview_ + direction * BrightnessStep,
                                        BrightnessMin, BrightnessMax);
        PowerControl::brightness(brightnessPreview_);
    }
    if (!(keys & Accept)) return;
    if (brightnessPreview_ != brightness_) {
        const auto result = brightnessRecord().write(&brightnessPreview_, sizeof(brightnessPreview_));
        if (result != SaveStatus::Ok) {
            notice_ = describe(result);
            return;
        }
        brightness_ = brightnessPreview_;
        notice_ = "Brightness saved.";
    }
    page_ = Page::Settings;
}

void App::startUsbAtActiveClock() {
    const bool allowed = usb::ClockPolicy::allows(ClockControl::activeMode());
    usbReady_ = allowed && usbAudioStart();
    usbWaitingSupply_ = allowed && !usbReady_ && !(PWR->CR3 & PWR_CR3_USB33RDY);
}

void App::clockKeys(uint32_t keys) {
    if (keys & Keypad::F2) {
        page_ = Page::Settings;
        notice_ = "";
        return;
    }
    step(clockChoice_, CpuSpeedCount, keys);
    if (!(keys & Accept)) return;
    const auto previous = ClockControl::activeMode();
    const auto wanted = clockMode(CpuSpeeds[clockChoice_]);
    if (wanted == previous) return;

    // Match OpenOSC's USB clock policy. The emulator is paused; detach the
    // host before retiming and use the actual clock after any recovery.
    audioStop();
    if (usbReady_) usbAudioStop();
    usbReady_ = usbStreaming_ = false;
    clock_.stop();
    const auto apply = [this](unsigned mode) {
        if (!ClockControl::selectPerformance(mode)) return false;
        PowerControl::retime();
        return clock_.initialize();
    };
    if (apply(wanted)) notice_ = "CPU clock applied.";
    else if (apply(previous)) notice_ = "Clock change failed. Previous speed restored.";
    else if (apply(clockMode(200))) notice_ = "Clock change failed. 200 MHz restored.";
    else SystemReset::now();
    startUsbAtActiveClock();
}

void App::controls(uint32_t keys) {
    if (page_ == Page::Capture) {
        if (keys & Keypad::Menu) page_ = Page::Controls;
        else
            for (unsigned key = 0; key < RG_KEY_COUNT; ++key)
                if (gameAssignable(key, chosen_.abi) && (keys & (1u << key))) {
                    proposed_ = key;
                    page_ = Page::Confirm;
                    break;
                }
        return;
    }
    if (page_ == Page::Confirm) {
        if (keys & Accept) {
            auto updated = bindings_;
            assign(updated, actions_[action_], proposed_);
            persistBindings(updated);
            page_ = Page::Controls;
        } else if (keys & Keypad::F2) {
            page_ = Page::Controls;
        }
        return;
    }
    if (keys & Keypad::F2) {
        page_ = menuParent_;
        return;
    }
    step(action_, actionCount_, keys);
    if (action_ < mapFirst_) mapFirst_ = action_;
    if (action_ >= mapFirst_ + View::Rows) mapFirst_ = action_ - View::Rows + 1;
    if (keys & Accept) page_ = Page::Capture;
    else if (keys & Keypad::F3) {
        auto updated = bindings_;
        assign(updated, actions_[action_], RG_UNBOUND);
        persistBindings(updated);
    } else if (keys & Keypad::F4) {
        Bindings defaults{};
        std::copy_n(chosen_.defaults, defaults.size(), defaults.begin());
        reserveVolumeKeys(defaults, chosen_.abi);
        persistBindings(defaults);
    }
}

void App::gameFrame(uint32_t now) {
    if (input_.menuLong(now) && !(resumeKeys_ & Keypad::Menu)) {
        stopGameAudio();
        page_ = Page::Pause;
        pauseChoice_ = Resume;
        releasedToResume_ = false;
        redraw_ = true;
        return;
    }
    const auto edges = input_.pressed();
    const uint32_t volumeKeys = core_.info().abi >= 4 ? GameVolume::Keys : 0;
    if (volume_.press(edges & volumeKeys & ~resumeKeys_)) {
        volumeShownAt_ = now;
        volumeVisible_ = true;
    }
    if (edges & ~(Keypad::Menu | volumeKeys)) profile::button();
    gameEdges_ |= edges & ~volumeKeys;
    const bool hostPaced = producedPcm_ && usbStreaming_ && usbAudioHostClockActive();
    const bool generatorPaced = producedPcm_ && generatorPlaying_ &&
                                (checkpoint_.active() || audioLead_ > UsbPcmLead);
    const bool queuePaced = hostPaced || generatorPaced;
    const bool needsFrame = (hostPaced && usbPcmNeedsFrame(audioLead_)) ||
                            (generatorPaced && audioQueued() < audioLead_);
    if (queuePaced ? !needsFrame : !clock_.due()) return;
    const uint16_t *pixels = nullptr;
    const uint32_t start = profile::counter();
    RgAudioFrame audio{samples_, RG_AUDIO_FRAME_CAPACITY, 0};
    const bool outputAudio = generatorPlaying_ || (usbStreaming_ && core_.info().abi >= 4);
    const auto gameKeys = (input_.held() | gameEdges_) & ~(resumeKeys_ | volumeKeys);
    const auto status = core_.run(translate(bindings_, gameKeys),
                                  &pixels, outputAudio ? &audio : nullptr);
    gameEdges_ = 0;
    if (status != RG_OK) {
        notice_ = describe(status);
        finish(Exit::Close, false);
        redraw_ = true;
        return;
    }
    producedPcm_ = outputAudio && audio.frames && audio.frames <= RG_AUDIO_FRAME_CAPACITY;
    if (producedPcm_) {
        volume_.apply(samples_, audio.frames);
        if (usbAudioStreaming()) usbPcmSubmit(samples_, audio.frames);
        if (generatorPlaying_) audioSubmit(samples_, audio.frames);
    }
    const uint32_t emulated = profile::counter();
    // If a ROM read drained the queue, replenish it before scaling more
    // pictures. Still show progress while catching up on a demanding scene.
    const bool refill = (hostPaced && usbPcmNeedsFrame(audioLead_)) ||
                        (generatorPaced && audioQueued() < audioLead_);
    skippedVideo_ = queuePaced ? refill && now - lastGamePresentMs_ < 50
                              : outputAudio && !skippedVideo_ && clock_.nextFrameDue();
    uint16_t *back = nullptr;
    if (!skippedVideo_) back = queuePaced ? video_.backIfReady() : video_.back();
    if (back) {
        scaler_.draw(back, pixels);
        if (volumeVisible_) {
            volumeVisible_ = now - volumeShownAt_ < 1000;
            if (volumeVisible_) {
                char level[20];
                std::snprintf(level, sizeof(level), "Volume %u%%", volume_.percent());
                Canvas canvas(back);
                canvas.rect(174, 4, 142, 22, 0x10e6);
                canvas.text(179, 8, level, 0xffff, 2);
            }
        }
        video_.present();
        lastGamePresentMs_ = now;
    }
    const uint32_t presented = profile::counter();
    profile::frame(start, emulated, presented);
    if (profile::needsCopyBenchmark())
        profile::copyBenchmark(video_.back(), pixels, core_.videoMode().width, core_.videoMode().height);
    clock_.advance(queuePaced);
    const bool autoDue = autoTimer_.due(now, autoMinutes_);
    const char *saveError = nullptr;
    bool audioReady = true;
    if (checkpoint_.active() || autoDue) {
        // Build reserve before taking a full snapshot and between flash I/O.
        // A stopped USB capture never blocks an offline or analog-only game.
        audioLead_ = std::min(UsbPcmCheckpointLead, audioLead_ + 64u);
        constexpr unsigned Reserve = UsbPcmCheckpointLead - RG_AUDIO_FRAME_CAPACITY;
        audioReady = (!hostPaced || usbPcmQueued() >= Reserve) &&
                     (!(generatorPlaying_ && producedPcm_) || audioQueued() >= Reserve);
    }
    if (checkpoint_.active()) {
        if (audioReady) saveError = stepCheckpoint();
    } else if (now - autosave_ >= 90000) {
        autosave_ = now;
        saveError = save(RG_SRAM, true, true);
    } else if (autoDue) {
        if (audioReady) {
            autoTimer_.reset(now);
            if (const char *error = save(RG_STATE, true, true)) autoStateStatus_ = error;
        }
    } else if (audioLead_ > UsbPcmLead) {
        // Keep polling inputs and rendering while the extra audio lead drains.
        audioLead_ = std::max(UsbPcmLead, audioLead_ - 32u);
    }
    if (saveError) {
        notice_ = saveError;
        stopGameAudio();
        page_ = Page::Pause;
        pauseChoice_ = SaveCart;
        redraw_ = true;
    }
}

void App::poll(uint32_t now) {
#if OPENOSC_BOARD == 703
    if (testingGenerator_) {
        // Check the latched conversion, not the sample scheduled for later.
        // This verifies the digital path only, not the contacts or amplifier.
        const uint32_t code = DAC2->DOR1 & 0xfff;
        toneHigh_ |= code >= 2080;
        toneLow_ |= code <= 2016;
        const bool drained = audioQueued() == 0;
        if (drained || now - toneStarted_ >= 500) {
            if (drained) audioQuiet();
            else audioStop();
            testingGenerator_ = false;
            notice_ = !drained ? "DAC timer stalled. Restart Retro-Go." :
                      toneHigh_ && toneLow_ ? "DAC data OK. F3 repeats both tones." :
                                              "DAC data not confirmed. F3 retries.";
            redraw_ = true;
        }
    }
#endif
    if (usbWaitingSupply_ && (PWR->CR3 & PWR_CR3_USB33RDY)) {
        startUsbAtActiveClock();
        if (page_ == Page::Settings) redraw_ = true;
    }
    const bool streaming = usbAudioStreaming();
    if (streaming != usbStreaming_) {
        usbStreaming_ = streaming;
        if (page_ == Page::Settings) redraw_ = true;
    }
    input_.poll(Keypad::read(), now);
    if (input_.powerOffRequested(now)) {
#if OPENOSC_BOARD == 703
        if (page_ == Page::Radio) closeRadio();
#endif
        finish(Exit::PowerOff);
        return;
    }
    resumeKeys_ &= input_.held();
    if (page_ == Page::Playing) {
        gameFrame(now);
        return;
    }
#if OPENOSC_BOARD == 703
    if (page_ == Page::Radio) {
        radioKeys(now);
        return;
    }
#endif
    if (checkpoint_.active()) {
        if (const char *error = stepCheckpoint()) {
            notice_ = error;
            redraw_ = true;
        }
    }
    const auto keys = input_.pressed();
#if OPENOSC_BOARD == 703
    if (generatorEnabled_ && (page_ == Page::Library || page_ == Page::Pause) &&
        (keys & GameVolume::Keys) && !(keys & ~GameVolume::Keys)) {
        changeMusic(bool(keys & GameVolume::Up) - bool(keys & GameVolume::Down), false);
        redraw_ = true;
        return;
    }
#endif
    if (page_ == Page::Pause && !(input_.held() & Keypad::Menu)) releasedToResume_ = true;
    if (!keys) return;
    if (pendingExit_ == Exit::None) notice_ = "";
    redraw_ = true;
    switch (page_) {
    case Page::Library: library(keys); break;
    case Page::Cores: cores(keys); break;
    case Page::Pause: pause(keys); break;
    case Page::States: stateKeys(keys); break;
    case Page::StateDelete: deleteStateKeys(keys); break;
    case Page::AutoInterval: intervalKeys(keys); break;
    case Page::Controls: case Page::Capture: case Page::Confirm: controls(keys); break;
    case Page::Settings: settingsKeys(keys); break;
    case Page::Brightness: brightnessKeys(keys); break;
    case Page::CpuClock: clockKeys(keys); break;
    case Page::Playing: case Page::Radio: break;
    }
}

bool App::initializeStorage() {
    if (!nor_.initialize() || !disk_.initialize()) {
        std::snprintf(storageError_, sizeof storageError_, "%s [%06lX]",
                      nor_.error() ? nor_.error() : "Flash read failed",
                      static_cast<unsigned long>(nor_.geometry().jedecId));
        return false;
    }
    if (!fs_.mount(false)) {
        std::snprintf(storageError_, sizeof storageError_, "FAT mount error %u", unsigned(fs_.result()));
        return false;
    }
    const char *path = nullptr;
    const auto result = prepareMedia(path);
    if (result == FR_OK) return true;
    std::snprintf(storageError_, sizeof storageError_, "FAT %u at %s", unsigned(result), path);
    return false;
}

void App::run() {
    profile::stackStart();
    if (!Board::initialize() || !clock_.initialize()) SystemReset::now();
    UsbCore::powerOff();
    executableRam();
    if (!video_.initialize()) SystemReset::now();
    battery_.initialize();
    ready_ = initializeStorage();
#if OPENOSC_BOARD == 703
    generatorEnabled_ = ready_ && GeneratorSetting().enabled();
    uint8_t level = 0;
    uint32_t length = 0;
    if (ready_ && musicPreference().load(&level, 1, length) == SaveStatus::Ok &&
        length == 1 && level <= 100 && level % 10 == 0) menuLevel_ = level;
#endif
    loadBrightness();
    countRoms();
    if (ready_ && fs_.refreshFree() && fs_.freeBytes() < 16384) notice_ = "Disk is low on free space.";
    render();
    profile::libraryReady();
    // Let local SPI/FAT probing, directory setup and the first display update
    // finish before Windows begins enumerating the audio interface.
    startUsbAtActiveClock();
    while (true) {
        const uint32_t now = Board::milliseconds();
        Watchdog::heartbeat();
        const auto previousVoltage = battery_.state().millivolts;
        const bool previouslyMeasured = battery_.state().measured;
        battery_.poll(now);
        if (page_ != Page::Playing &&
            (previousVoltage != battery_.state().millivolts || previouslyMeasured != battery_.state().measured))
            redraw_ = true;
        poll(now);
#if OPENOSC_BOARD == 703
        if (page_ != Page::Playing && page_ != Page::Radio) serviceMenuAudio();
#endif
        if (redraw_ && page_ != Page::Playing) render();
        Board::delay(1);
    }
}
}
}

int main() {
    static retrogo::App app;
    app.run();
}
