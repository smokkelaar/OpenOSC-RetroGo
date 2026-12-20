#include "retrogo/saves.hpp"
#include "retrogo/generator_setting.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/watchdog.hpp"
#include "openosc/update/crc32.hpp"
#include "diskio.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using Bytes = std::vector<uint8_t>;
using retrogo::SaveCheckpoint;
using retrogo::SavePair;
using retrogo::SaveStatus;
using retrogo::SaveSlot;
using retrogo::SaveVersion;
constexpr const char *targetPath = "/save/a/gb.sram";
const SavePair pair("/save", "gb", 42, "sram");
FATFS fs{};
Bytes disk(8 * 1024 * 1024);
unsigned sectorSize;
struct Write { LBA_t lba; Bytes data; };
constexpr LBA_t Sync = (LBA_t)-1;
std::vector<Write> writes;
bool trace;
LBA_t corruptSector = (LBA_t)-1;
LBA_t unreadableSector = (LBA_t)-1;
unsigned readsUntilFailure = 0;

void remount() {
    assert(f_mount(nullptr, "", 0) == FR_OK);
    fs = {};
    assert(f_mount(&fs, "", 1) == FR_OK);
}
void format(unsigned bytes) {
    sectorSize = bytes;
    std::fill(disk.begin(), disk.end(), 0xff);
    assert(f_mount(nullptr, "", 0) == FR_OK);
    MKFS_PARM options{};
    options.fmt = FM_FAT | FM_SFD;
    options.au_size = 4096;
    std::array<uint8_t,4096> scratch{};
    assert(f_mkfs("", &options, scratch.data(), scratch.size()) == FR_OK);
    remount();
    for (const char *name : {"/save", "/save/a", "/save/b"})
        assert(f_mkdir(name) == FR_OK);
}
uint32_t crc(const Bytes &data) { return openosc::Crc32::compute(data.data(), data.size()); }

Bytes load(SaveStatus &status) {
    Bytes result(RG_SNAPSHOT_CAPACITY);
    uint32_t count = 0;
    status = pair.load(result.data(), result.size(), count);
    result.resize(count);
    return result;
}
void expect(const Bytes &expected) {
    SaveStatus status;
    assert(load(status) == expected && status == SaveStatus::Ok);
}
unsigned run(const Bytes &next, SaveStatus expected = SaveStatus::Ok, const SavePair &target = pair,
             SaveSlot preserve = SaveSlot::Automatic) {
    SaveCheckpoint task;
    task.start(target, next.data(), next.size(), crc(next), preserve);
    assert(task.active());
    unsigned steps = 0;
    auto status = SaveStatus::Ok;
    while (task.active()) {
        assert(status == SaveStatus::Ok && ++steps < 4096);
        status = task.step();
    }
    assert(status == expected);
    return steps;
}

// Replay every durable logical sector write, including writes inside one
// FatFs call. On each restart all FatFs objects and caches are discarded.
// The model assumes an individual logical sector write is atomic.
void powerCuts(const Bytes &previous, const Bytes &next) {
    const auto before = disk;
    writes.clear();
    trace = true;
    run(next);
    trace = false;
    const auto complete = disk;
    assert(!writes.empty());
    disk = before;
    for (const auto &write : writes) {
        if (write.lba == Sync) continue;
        remount();
        SaveStatus status;
        const auto data = load(status);
        if (previous.empty()) {
            assert((status == SaveStatus::Ok && data == next) ||
                   status == SaveStatus::Empty || status == SaveStatus::Damaged);
        } else {
            assert(status == SaveStatus::Ok && (data == previous || data == next));
        }
        std::copy(write.data.begin(), write.data.end(), disk.begin() + size_t(write.lba) * sectorSize);
    }
    assert(disk == complete);
    remount();
    expect(next);
}

// For steady-state saves in already allocated slots, also model the Zoyi's
// one-block write cache, 4 KiB erases and 256-byte programming steps.
void preallocatedNorCuts(const Bytes &original, const Bytes &previous, const Bytes &next) {
    const auto complete = disk;
    disk = original;
    LBA_t block = Sync;
    std::array<uint8_t,4096> cache{};
    const auto flush = [&] {
        if (block == Sync) return;
        auto *region = disk.data() + size_t(block) * cache.size();
        if (!std::equal(cache.begin(), cache.end(), region)) {
            std::fill_n(region, cache.size(), 0xff);
            for (size_t pos = 0; pos <= cache.size(); pos += 256) {
                remount();
                SaveStatus status;
                const auto data = load(status);
                assert(status == SaveStatus::Ok && (data == previous || data == next));
                if (pos < cache.size()) std::copy_n(cache.data() + pos, 256, region + pos);
            }
        }
        block = Sync;
    };
    for (const auto &write : writes) {
        if (write.lba == Sync) { flush(); continue; }
        const auto address = size_t(write.lba) * sectorSize;
        const auto nextBlock = LBA_t(address / cache.size());
        if (nextBlock != block) {
            flush();
            block = nextBlock;
            std::copy_n(disk.data() + size_t(block) * cache.size(), cache.size(), cache.data());
        }
        std::copy(write.data.begin(), write.data.end(), cache.data() + address % cache.size());
    }
    flush();
    assert(disk == complete);
    remount();
    expect(next);
}
LBA_t sectorAt(unsigned index, const char *path = targetPath) {
    FIL file{};
    assert(f_open(&file, path, FA_READ) == FR_OK);
    assert(f_lseek(&file, index * sectorSize + 1) == FR_OK);
    const auto sector = file.sect;
    assert(sector && f_close(&file) == FR_OK);
    return sector;
}
void formatGameSaves(unsigned sectorBytes) {
    format(sectorBytes);
    for (const char *name : {"/openosc", "/openosc/games", retrogo::SavesPath,
                            "/openosc/games/saves/a", "/openosc/games/saves/b"})
        assert(f_mkdir(name) == FR_OK);
}
void checkStateVersions(unsigned sectorBytes) {
    formatGameSaves(sectorBytes);
    const SavePair state(retrogo::SavesPath, "gb", 42, "state");
    const SavePair otherRom(retrogo::SavesPath, "gb", 43, "state");
    const Bytes first(12000, 0x11), second(13000, 0x22), third(14000, 0x33);
    SaveVersion versions[2];
    Bytes buffer(16000);
    uint32_t bytes = 0;
    const auto expectVersion = [&](const SaveVersion &v, const Bytes &expected) {
        assert(state.loadVersion(v, buffer.data(), buffer.size(), bytes) == SaveStatus::Ok);
        assert(bytes == expected.size() && std::equal(expected.begin(), expected.end(), buffer.begin()));
    };
    assert(state.versions(versions) == SaveStatus::Empty && versions[0].slot == SaveSlot::Automatic);
    assert(state.write(first.data(), first.size()) == SaveStatus::Ok);
    assert(state.versions(versions) == SaveStatus::Ok && versions[1].slot == SaveSlot::Automatic);
    const auto savedFirst = versions[0];
    assert(savedFirst.slot == SaveSlot::A && savedFirst.generation == 1);
    expectVersion(savedFirst, first);
    assert(state.write(second.data(), second.size()) == SaveStatus::Ok);
    assert(otherRom.versions(versions) == SaveStatus::Empty);
    assert(state.versions(versions) == SaveStatus::Ok);
    const auto savedSecond = versions[0];
    assert(savedSecond.slot == SaveSlot::B && savedSecond.generation == 2);
    expectVersion(versions[1], first);
    expectVersion(savedSecond, second);

    // Fail the newest payload read after both files already passed selection.
    // Automatic loads retry. An exact choice must return the I/O error.
    const auto secondSector = sectorAt(1, "/openosc/games/saves/b/gb-0000002A.state");
    unreadableSector = secondSector;
    readsUntilFailure = 1;
    assert(state.loadVersion(savedSecond, buffer.data(), buffer.size(), bytes) == SaveStatus::Io && bytes == 0);
    readsUntilFailure = 2;
    assert(state.load(buffer.data(), buffer.size(), bytes) == SaveStatus::Ok);
    assert(bytes == first.size() && std::equal(first.begin(), first.end(), buffer.begin()));
    unreadableSector = Sync;

    // When the user resumes the older version, replacing the newer slot must
    // preserve that working version at every sector-write boundary.
    const auto original = disk;
    writes.clear();
    trace = true;
    assert(state.write(third.data(), third.size(), savedFirst.slot) == SaveStatus::Ok);
    trace = false;
    const auto complete = disk;
    disk = original;
    for (const auto &write : writes) {
        if (write.lba == Sync) continue;
        remount();
        expectVersion(savedFirst, first);
        std::copy(write.data.begin(), write.data.end(), disk.begin() + size_t(write.lba) * sectorSize);
    }
    assert(disk == complete);
    remount();
    assert(state.versions(versions) == SaveStatus::Ok);
    assert(versions[0].generation == 3 && versions[0].slot == savedSecond.slot);
    expectVersion(versions[0], third);
    expectVersion(versions[1], first);
    assert(state.loadVersion(savedSecond, buffer.data(), buffer.size(), bytes) == SaveStatus::Damaged && bytes == 0);

    // A repeat save while pinned to the older copy must actually publish and
    // verify before the caller clears its protection of that copy.
    assert(state.write(third.data(), third.size(), savedFirst.slot) == SaveStatus::Ok);
    assert(state.versions(versions) == SaveStatus::Ok && versions[0].generation == 4);
    expectVersion(savedFirst, first);

    // Manual repeat save repairs a missing/damaged sibling even if the
    // running game serializes to exactly the surviving bytes.
    disk = original;
    disk[size_t(secondSector) * sectorSize + 19] ^= 0x80;
    remount();
    assert(state.versions(versions) == SaveStatus::Ok && versions[1].slot == SaveSlot::Automatic);
    expectVersion(versions[0], first);
    assert(state.loadVersion(savedSecond, buffer.data(), buffer.size(), bytes) == SaveStatus::Damaged && !bytes);
    assert(state.write(first.data(), first.size(), savedFirst.slot) == SaveStatus::Ok);
    assert(state.versions(versions) == SaveStatus::Ok && versions[1].slot != SaveSlot::Automatic);
    expectVersion(versions[0], first);
    expectVersion(versions[1], first);
    // Repair can legitimately reuse the damaged generation number. A stale
    // menu choice for the former contents still cannot open the repaired file.
    assert(versions[0].generation == savedSecond.generation && versions[0].slot == savedSecond.slot);
    assert(state.loadVersion(savedSecond, buffer.data(), buffer.size(), bytes) == SaveStatus::Damaged && !bytes);
    assert(state.removeVersion(savedSecond) == SaveStatus::Damaged);
    expectVersion(versions[0], first);
    assert(state.removeVersion(versions[1]) == SaveStatus::Ok);
    assert(state.removeVersion(versions[1]) == SaveStatus::Empty);
    assert(state.versions(versions) == SaveStatus::Ok && versions[1].slot == SaveSlot::Automatic);
    expectVersion(versions[0], first);
    std::printf("state generations %u B sectors: exact selection, isolation, interrupted writes, fallback and repair verified\n",
                sectorBytes);
}
DWORD freeClusters() {
    DWORD count = 0;
    FATFS *mounted = nullptr;
    assert(f_getfree("", &count, &mounted) == FR_OK && mounted == &fs);
    return count;
}

void checkAutoStates(unsigned sectorBytes) {
    formatGameSaves(sectorBytes);
    const SavePair manual(retrogo::SavesPath, "gb", 42, "state");
    const SavePair automatic(retrogo::SavesPath, "gb", 42, "auto");
    const SavePair battery(retrogo::SavesPath, "gb", 42, "sram");
    const SavePair otherGame(retrogo::SavesPath, "gb", 43, "auto");
    Bytes first(83 * 1024);
    for (size_t i = 0; i < first.size(); ++i) first[i] = uint8_t(i * 19 + (i >> 7));
    auto latest = first, next = first;
    latest[29748] ^= 0x99;
    next[2980] ^= 0x55;
    next.back() ^= 9;
    const Bytes unrelated(530, 7);
    for (const auto &unaffected : {manual, battery, otherGame})
        assert(unaffected.write(unrelated.data(), unrelated.size()) == SaveStatus::Ok);
    const auto initialFree = freeClusters();
    run(first, SaveStatus::Ok, automatic);
    run(latest, SaveStatus::Ok, automatic);
    assert(freeClusters() + 2 * ((20 + first.size() + 4095) / 4096) == initialFree);
    const auto before = disk;
    writes.clear();
    trace = true;
    run(next, SaveStatus::Ok, automatic);
    trace = false;
    assert(!writes.empty());
    const auto complete = disk;
    Bytes readback(first.size());
    uint32_t bytes;
    disk = before;
    for (const auto &write : writes) {
        if (write.lba == Sync) continue;
        remount();
        assert(automatic.load(readback.data(), readback.size(), bytes) == SaveStatus::Ok);
        assert(bytes == first.size() && (readback == latest || readback == next));
        std::copy(write.data.begin(), write.data.end(), disk.begin() + size_t(write.lba) * sectorSize);
    }
    assert(disk == complete);
    remount();
    assert(automatic.load(readback.data(), readback.size(), bytes) == SaveStatus::Ok && readback == next);
    assert(automatic.removeAll() == SaveStatus::Ok && automatic.removeAll() == SaveStatus::Ok);
    assert(automatic.load(readback.data(), readback.size(), bytes) == SaveStatus::Empty);
    assert(freeClusters() == initialFree);

    // Resuming an older auto-save pins its physical data through publication,
    // even if the next automatic save is interrupted between FatFs writes.
    disk = before;
    remount();
    SaveVersion versions[2];
    assert(automatic.versions(versions) == SaveStatus::Ok);
    const auto selected = versions[1];
    writes.clear();
    trace = true;
    run(next, SaveStatus::Ok, automatic, selected.slot);
    trace = false;
    disk = before;
    for (const auto &write : writes) {
        if (write.lba == Sync) continue;
        remount();
        assert(automatic.loadVersion(selected, readback.data(), readback.size(), bytes) == SaveStatus::Ok);
        assert(bytes == first.size() && readback == first);
        std::copy(write.data.begin(), write.data.end(), disk.begin() + size_t(write.lba) * sectorSize);
    }
    remount();
    assert(automatic.versions(versions) == SaveStatus::Ok && versions[1].guard == selected.guard);
    assert(versions[0].generation == 3 && versions[0].slot != selected.slot);
    assert(automatic.load(readback.data(), readback.size(), bytes) == SaveStatus::Ok && readback == next);

    // Both auto payloads damaged. Exact deletion refuses to remove damaged
    // data, while the separate, explicitly confirmed whole-pair action works.
    disk = complete;
    remount();
    assert(automatic.versions(versions) == SaveStatus::Ok);
    for (const char *name : {"/openosc/games/saves/a/gb-0000002A.auto", "/openosc/games/saves/b/gb-0000002A.auto"})
        disk[size_t(sectorAt(1, name)) * sectorSize + 42] ^= 0x42;
    remount();
    assert(automatic.removeVersion(versions[0]) == SaveStatus::Damaged);
    assert(automatic.versions(versions) == SaveStatus::Damaged);
    assert(automatic.removeAll() == SaveStatus::Ok && freeClusters() == initialFree);
    for (const auto &unaffected : {manual, battery, otherGame}) {
        assert(unaffected.load(readback.data(), readback.size(), bytes) == SaveStatus::Ok && bytes == unrelated.size());
        assert(std::equal(unrelated.begin(), unrelated.end(), readback.begin()));
    }

    // A foreign directory at a reserved filename is left alone. Removing the
    // other slot still releases it; after resolution an idempotent retry works.
    disk = complete;
    remount();
    const char *pathA = "/openosc/games/saves/a/gb-0000002A.auto";
    assert(f_unlink(pathA) == FR_OK && f_mkdir(pathA) == FR_OK);
    assert(automatic.removeAll() == SaveStatus::Io);
    FILINFO info{};
    assert(f_stat(pathA, &info) == FR_OK && (info.fattrib & AM_DIR));
    assert(f_stat("/openosc/games/saves/b/gb-0000002A.auto", &info) == FR_NO_FILE);
    assert(f_unlink(pathA) == FR_OK && automatic.removeAll() == SaveStatus::Ok);

    // At low free space the first attempt to allocate a second recovery
    // snapshot must report the shortage and leave the first one readable.
    run(first, SaveStatus::Ok, automatic);
    FIL filler{};
    assert(f_open(&filler, "/full.bin", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    const FSIZE_t fillBytes = FSIZE_t(freeClusters()) * fs.csize * sectorSize;
    assert(f_lseek(&filler, fillBytes) == FR_OK && f_tell(&filler) == fillBytes);
    assert(f_close(&filler) == FR_OK && freeClusters() == 0);
    run(latest, SaveStatus::NoSpace, automatic);
    remount();
    assert(automatic.load(readback.data(), readback.size(), bytes) == SaveStatus::Ok && readback == first);
    std::printf("automatic state %u B sectors: verified 83 KiB checkpoints, interruption, isolated cleanup and reclaimed space\n",
                sectorBytes);
}
void check(unsigned sectorBytes) {
    format(sectorBytes);
    Bytes first(32808);
    for (size_t i = 0; i < first.size(); ++i) first[i] = uint8_t(i * 31 + (i >> 10));
    auto previous = first;
    previous[123] ^= 0xa5;
    auto next = previous;
    next[4900] ^= 0x33;
    powerCuts({}, first);
    powerCuts(first, previous);
    const auto original = disk;
    const auto affected = sectorAt((20 + 4900) / sectorSize);
    std::vector<LBA_t> untouched;
    // Choose distant full 4 KiB regions unmodified in both save generations.
    for (unsigned pos = 16384; pos < first.size() - 4096; pos += sectorSize)
        untouched.push_back(sectorAt(pos / sectorSize));
    powerCuts(previous, next);
    preallocatedNorCuts(original, previous, next);
    for (auto sector : untouched)
        assert(std::none_of(writes.begin(), writes.end(), [sector](const Write &w) { return w.lba == sector; }));
    writes.clear();
    trace = true;
    run(next);
    trace = false;
    assert(writes.empty());

    // Silently corrupt one target payload sector as it is written; verification
    // must detect the damaged file and the previous generation must still load.
    disk = original;
    remount();
    corruptSector = affected;
    run(next, SaveStatus::Io);
    corruptSector = (LBA_t)-1;
    remount();
    expect(previous);
    run(next);
    expect(next);

    // Exercise explicit cancellation at every cooperative step. The caller
    // may immediately reuse its snapshot buffer and manually save a new game.
    disk = original;
    remount();
    const unsigned steps = run(next);
    Bytes manual = next;
    manual.resize(15001);
    manual[84]++;
    for (unsigned stop = 0; stop < steps; ++stop) {
        disk = original;
        remount();
        SaveCheckpoint task;
        auto snapshot = next;
        task.start(pair, snapshot.data(), snapshot.size(), crc(snapshot));
        for (unsigned n = 0; n < stop; ++n) assert(task.step() == SaveStatus::Ok);
        assert(task.cancel() == SaveStatus::Ok);
        assert(!task.active());
        std::fill(snapshot.begin(), snapshot.end(), 0);
        SaveStatus status;
        const auto restored = load(status);
        assert(status == SaveStatus::Ok && (restored == previous || restored == next));
        assert(pair.write(manual.data(), manual.size()) == SaveStatus::Ok);
        remount();
        expect(manual);
    }
    // Both targets start short, then both become long. The third update
    // therefore truncates a long file on the same slot that first grew.
    format(sectorBytes);
    auto otherShort = manual;
    otherShort.back()++;
    assert(pair.write(manual.data(), manual.size()) == SaveStatus::Ok);
    assert(pair.write(otherShort.data(), otherShort.size()) == SaveStatus::Ok);
    powerCuts(otherShort, next);
    powerCuts(next, previous);
    powerCuts(previous, manual);
    std::printf("checkpoint %u B sectors: verified completed saves, fallback, cancellation and %u steps\n",
                sectorSize, steps);
}
}

void openosc::Watchdog::progress() {}
void openosc::Board::service() {}
extern "C" DWORD get_fattime() { return 0x5c010000; }
extern "C" DSTATUS disk_initialize(BYTE drive) { return drive ? STA_NOINIT : 0; }
extern "C" DSTATUS disk_status(BYTE drive) { return disk_initialize(drive); }
extern "C" DRESULT disk_read(BYTE drive, BYTE *out, LBA_t lba, UINT count) {
    if (drive || uint64_t(lba) + count > disk.size() / sectorSize) return RES_PARERR;
    if (readsUntilFailure && unreadableSector >= lba && unreadableSector - lba < count && --readsUntilFailure == 0)
        return RES_ERROR;
    std::memcpy(out, disk.data() + size_t(lba) * sectorSize, size_t(count) * sectorSize);
    return RES_OK;
}
extern "C" DRESULT disk_write(BYTE drive, const BYTE *in, LBA_t lba, UINT count) {
    if (drive || uint64_t(lba) + count > disk.size() / sectorSize) return RES_PARERR;
    for (unsigned i = 0; i < count; ++i, in += sectorSize) {
        auto *out = disk.data() + size_t(lba + i) * sectorSize;
        std::memcpy(out, in, sectorSize);
        if (lba + i == corruptSector) out[23] ^= 0x80;
        if (trace) writes.push_back({lba + i, Bytes(out, out + sectorSize)});
    }
    return RES_OK;
}
extern "C" DRESULT disk_ioctl(BYTE drive, BYTE command, void *out) {
    if (drive) return RES_PARERR;
    switch (command) {
    case CTRL_SYNC:
        if (trace && !writes.empty()) writes.push_back({Sync, {}});
        break;
    case GET_SECTOR_COUNT: *static_cast<LBA_t *>(out) = disk.size() / sectorSize; break;
    case GET_SECTOR_SIZE: *static_cast<WORD *>(out) = sectorSize; break;
    case GET_BLOCK_SIZE: *static_cast<DWORD *>(out) = 4096 / sectorSize; break;
    default: return RES_PARERR;
    }
    return RES_OK;
}

void checkGeneratorSetting(unsigned bytes) {
    format(bytes);
    retrogo::GeneratorSetting setting("/save");
    assert(!setting.enabled());
    assert(setting.save(true) == SaveStatus::Ok);
    remount();
    assert(setting.enabled());
    assert(setting.save(false) == SaveStatus::Ok);
    remount();
    assert(!setting.enabled());
    assert(setting.save(true) == SaveStatus::Ok);
    FIL file{};
    assert(f_open(&file, "/save/a/genaudio.cfg", FA_WRITE) == FR_OK);
    assert(f_lseek(&file, f_size(&file)-1) == FR_OK);
    UINT done;
    const uint8_t bad = 2;
    assert(f_write(&file, &bad, 1, &done) == FR_OK && done == 1);
    assert(f_close(&file) == FR_OK);
    remount();
    assert(!setting.enabled());
    assert(setting.save(true) == SaveStatus::Ok && setting.enabled());
    assert(setting.save(false) == SaveStatus::Ok && !setting.enabled());
    std::printf("Generator preference: %u-byte sectors passed\n", bytes);
}

int main() {
    checkGeneratorSetting(512);
    checkGeneratorSetting(4096);
    check(512);
    check(4096);
    checkStateVersions(512);
    checkStateVersions(4096);
    checkAutoStates(512);
    checkAutoStates(4096);
}
