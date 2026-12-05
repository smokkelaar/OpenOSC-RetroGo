#include "retrogo/saves.hpp"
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
unsigned run(const Bytes &next, SaveStatus expected = SaveStatus::Ok) {
    SaveCheckpoint task;
    task.start(pair, next.data(), next.size(), crc(next));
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
LBA_t sectorAt(unsigned index) {
    FIL file{};
    assert(f_open(&file, targetPath, FA_READ) == FR_OK);
    assert(f_lseek(&file, index * sectorSize + 1) == FR_OK);
    const auto sector = file.sect;
    assert(sector && f_close(&file) == FR_OK);
    return sector;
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

int main() {
    check(512);
    check(4096);
}
