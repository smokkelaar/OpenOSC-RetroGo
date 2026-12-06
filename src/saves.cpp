#include "retrogo/saves.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/watchdog.hpp"
#include "openosc/update/crc32.hpp"
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace retrogo {
namespace {
SaveStatus append(FIL &file, const void *bytes, UINT size) {
    UINT wrote = 0;
    if (f_write(&file, bytes, size, &wrote) != FR_OK) return SaveStatus::Io;
    return wrote == size ? SaveStatus::Ok : SaveStatus::NoSpace;
}
}

SavePair::SavePair(const char *root, const char *id, uint32_t identity, const char *kind)
    : root_(root), id_(id), identity_(identity), kind_(kind) {}

void SavePair::path(unsigned slot, char (&result)[PathSize]) const {
    if (!std::strcmp(root_, SavesPath))
        std::snprintf(result, sizeof(result), "%s/%c/%s-%08lX.%s", root_, 'a' + slot, id_,
                      static_cast<unsigned long>(identity_), kind_);
    else
        std::snprintf(result, sizeof(result), "%s/%c/%s.%s", root_, 'a' + slot, id_, kind_);
}

SavePair::Entry SavePair::inspect(unsigned slot, void *data, uint32_t capacity) const {
    char location[PathSize];
    path(slot, location);
    FIL file{};
    const auto opened = f_open(&file, location, FA_READ);
    if (opened == FR_NO_FILE) return {};
    Entry entry{};
    entry.status = SaveStatus::Io;
    if (opened != FR_OK) return entry;
    auto &h = entry.header;
    UINT got = 0;
    if (f_read(&file, &h, sizeof(h), &got) == FR_OK) {
        entry.status = SaveStatus::Damaged;
        if (got == sizeof(h) && h.magic == Magic && h.payload && h.payload <= capacity &&
            h.guard == openosc::Crc32::compute(&h, sizeof(h) - sizeof(h.guard)) &&
            f_size(&file) == sizeof(h) + h.payload) {
            uint8_t scratch[1024];
            openosc::Crc32 crc;
            entry.status = SaveStatus::Ok;
            for (uint32_t pos = 0; pos < h.payload;) {
                const UINT bytes = h.payload - pos > sizeof(scratch) ? sizeof(scratch) : h.payload - pos;
                auto *destination = data ? static_cast<uint8_t *>(data) + pos : scratch;
                if (f_read(&file, destination, bytes, &got) != FR_OK || got != bytes) {
                    entry.status = SaveStatus::Io;
                    break;
                }
                crc.update(destination, bytes);
                pos += bytes;
                openosc::Watchdog::progress();
            }
            if (entry.status == SaveStatus::Ok && h.crc != crc.value()) entry.status = SaveStatus::Damaged;
        }
    }
    if (f_close(&file) != FR_OK) entry.status = SaveStatus::Io;
    return entry;
}

unsigned SavePair::newest(const Entry (&records)[2]) {
    if (records[0].status != SaveStatus::Ok) return 1;
    if (records[1].status != SaveStatus::Ok) return 0;
    const uint32_t distance = records[1].header.generation - records[0].header.generation;
    return distance && distance < 0x80000000u;
}

SaveStatus SavePair::versions(SaveVersion (&sorted)[2]) const {
    sorted[0] = sorted[1] = {};
    const Entry entries[] = {inspect(0, nullptr, RG_SNAPSHOT_CAPACITY), inspect(1, nullptr, RG_SNAPSHOT_CAPACITY)};
    const auto latest = newest(entries);
    if (entries[latest].status != SaveStatus::Ok) {
        if (entries[0].status == SaveStatus::Io || entries[1].status == SaveStatus::Io) return SaveStatus::Io;
        if (entries[0].status == SaveStatus::Damaged || entries[1].status == SaveStatus::Damaged)
            return SaveStatus::Damaged;
        return SaveStatus::Empty;
    }
    const unsigned other = latest ^ 1u;
    sorted[0] = {entries[latest].header.generation, latest ? SaveSlot::B : SaveSlot::A, entries[latest].header.guard};
    if (entries[other].status == SaveStatus::Ok &&
        entries[other].header.generation != sorted[0].generation)
        sorted[1] = {entries[other].header.generation, other ? SaveSlot::B : SaveSlot::A, entries[other].header.guard};
    return SaveStatus::Ok;
}

SaveStatus SavePair::loadVersion(const SaveVersion &version, void *data, uint32_t capacity, uint32_t &bytes) const {
    bytes = 0;
    if (version.slot == SaveSlot::Automatic) return SaveStatus::Empty;
    const auto read = inspect(version.slot == SaveSlot::A ? 0u : 1u, data, capacity);
    if (read.status != SaveStatus::Ok) return read.status;
    if (read.header.generation != version.generation || read.header.guard != version.guard) return SaveStatus::Damaged;
    bytes = read.header.payload;
    return SaveStatus::Ok;
}

SaveStatus SavePair::removeSlot(unsigned slot) const {
    char location[PathSize];
    path(slot, location);
    FILINFO info{};
    const auto found = f_stat(location, &info);
    if (found == FR_NO_FILE || found == FR_NO_PATH) return SaveStatus::Empty;
    if (found != FR_OK || (info.fattrib & AM_DIR)) return SaveStatus::Io;
    return f_unlink(location) == FR_OK ? SaveStatus::Ok : SaveStatus::Io;
}

SaveStatus SavePair::removeVersion(const SaveVersion &version) const {
    // No writer may run on this pair while selecting, validating and deleting.
    uint32_t bytes;
    const auto status = loadVersion(version, nullptr, RG_SNAPSHOT_CAPACITY, bytes);
    if (status != SaveStatus::Ok) return status;
    return removeSlot(version.slot == SaveSlot::A ? 0u : 1u);
}

SaveStatus SavePair::removeAll() const {
    const auto first = removeSlot(0);
    const auto second = removeSlot(1);
    return first == SaveStatus::Io || second == SaveStatus::Io ? SaveStatus::Io : SaveStatus::Ok;
}

SaveStatus SavePair::load(void *data, uint32_t capacity, uint32_t &bytes) const {
    bytes = 0;
    SaveVersion sorted[2];
    auto status = versions(sorted);
    if (status != SaveStatus::Ok) return status;
    status = loadVersion(sorted[0], data, capacity, bytes);
    // Retry an automatic load if the latest slot failed during the final read.
    // Menu selections use loadVersion directly so they always get the chosen file.
    if (status != SaveStatus::Ok && sorted[1].slot != SaveSlot::Automatic)
        status = loadVersion(sorted[1], data, capacity, bytes);
    return status;
}

SavePair::WriteTarget SavePair::writeTarget(const Entry (&entries)[2], uint32_t bytes, uint32_t crc,
                                           SaveSlot preserve) const {
    const auto current = newest(entries);
    auto keep = current;
    if (preserve != SaveSlot::Automatic) {
        const unsigned pinned = preserve == SaveSlot::A ? 0u : 1u;
        if (entries[pinned].status == SaveStatus::Ok) keep = pinned;
    }
    const auto target = keep ^ 1u;
    const bool existing = entries[current].status == SaveStatus::Ok;
    const auto &last = entries[current].header;
    const bool repairState = entries[target].status != SaveStatus::Ok &&
                             (!std::strcmp(kind_, "state") || !std::strcmp(kind_, "auto"));
    Record header{Magic, existing ? last.generation + 1u : 1u, bytes, crc, 0};
    header.guard = openosc::Crc32::compute(&header, sizeof(header) - sizeof(header.guard));
    const bool duplicate = existing && keep == current && !repairState && last.crc == crc && last.payload == bytes;
    return {target, header, duplicate};
}

SaveStatus SavePair::write(const void *data, uint32_t bytes, SaveSlot preserve) const {
    if (!data || !bytes || bytes > RG_SNAPSHOT_CAPACITY) return SaveStatus::Damaged;
    const Entry entries[] = {inspect(0, nullptr, RG_SNAPSHOT_CAPACITY), inspect(1, nullptr, RG_SNAPSHOT_CAPACITY)};
    if (entries[0].status == SaveStatus::Io || entries[1].status == SaveStatus::Io) return SaveStatus::Io;
    const auto target = writeTarget(entries, bytes, openosc::Crc32::compute(data, bytes), preserve);
    if (target.duplicate) return SaveStatus::Ok;

    char location[PathSize];
    path(target.slot, location);
    FIL file{};
    const auto opened = f_open(&file, location, FA_WRITE | FA_OPEN_ALWAYS);
    if (opened != FR_OK) return opened == FR_DENIED ? SaveStatus::NoSpace : SaveStatus::Io;
    // Invalidate this generation before changing its data. Keep the previous
    // generation in a different directory and publish this header after sync.
    const Record invalid{};
    auto status = append(file, &invalid, sizeof(invalid));
    if (status == SaveStatus::Ok && f_sync(&file) != FR_OK) status = SaveStatus::Io;
    for (uint32_t pos = 0; status == SaveStatus::Ok && pos < bytes;) {
        const UINT count = bytes - pos > 4096 ? 4096 : bytes - pos;
        status = append(file, static_cast<const uint8_t *>(data) + pos, count);
        pos += count;
        openosc::Watchdog::progress();
        openosc::Board::service();
    }
    if (status == SaveStatus::Ok &&
        (f_truncate(&file) != FR_OK || f_sync(&file) != FR_OK || f_lseek(&file, 0) != FR_OK))
        status = SaveStatus::Io;
    const auto &publication = target.header;
    if (status == SaveStatus::Ok) status = append(file, &publication, sizeof(publication));
    if (f_close(&file) != FR_OK) status = SaveStatus::Io;
    if (status != SaveStatus::Ok) return status;
    const auto readback = inspect(target.slot, nullptr, RG_SNAPSHOT_CAPACITY);
    return readback.status == SaveStatus::Ok && !std::memcmp(&readback.header, &publication, sizeof(Record))
           ? SaveStatus::Ok : SaveStatus::Io;
}

void SaveCheckpoint::start(const SavePair &pair, const void *data, uint32_t bytes, uint32_t crc, SaveSlot preserve) {
    if (active()) return; // The current immutable snapshot is still in use.
    pair_ = pair;
    data_ = static_cast<const uint8_t *>(data);
    bytes_ = bytes;
    contents_ = crc;
    preserve_ = preserve;
    entries_[0] = entries_[1] = {};
    verifying_ = false;
    slot_ = 0;
    phase_ = Phase::InspectOpen;
}

SaveStatus SaveCheckpoint::finish(SaveStatus result) {
    if (open_ && f_close(&file_) != FR_OK) result = SaveStatus::Io;
    open_ = false;
    phase_ = Phase::Idle;
    return result;
}

SaveStatus SaveCheckpoint::cancel() { return finish(SaveStatus::Ok); }

SaveStatus SaveCheckpoint::completeInspection(SaveStatus result) {
    if (open_ && f_close(&file_) != FR_OK) result = SaveStatus::Io;
    open_ = false;
    if (verifying_) {
        const auto &h = entries_[slot_].header;
        const bool same = h.generation == publication_.generation && h.crc == contents_ && h.payload == bytes_;
        return finish(result == SaveStatus::Ok && same ? SaveStatus::Ok : SaveStatus::Io);
    }
    if (result == SaveStatus::Io) return finish(result);
    entries_[slot_].status = result;
    if (slot_ == 0) { slot_ = 1; phase_ = Phase::InspectOpen; }
    else phase_ = Phase::Select;
    return SaveStatus::Ok;
}

SaveStatus SaveCheckpoint::inspectChunk() {
    auto &record = entries_[slot_].header;
    UINT got = 0;
    if (phase_ == Phase::InspectOpen) {
        char path[PathSize];
        pair_.path(slot_, path);
        const auto r = f_open(&file_, path, FA_READ);
        if (r != FR_OK) return completeInspection(r == FR_NO_FILE ? SaveStatus::Empty : SaveStatus::Io);
        open_ = true;
        if (f_read(&file_, &record, sizeof record, &got) != FR_OK) return completeInspection(SaveStatus::Io);
        if (got != sizeof record || record.magic != SavePair::Magic || !record.payload ||
            record.payload > RG_SNAPSHOT_CAPACITY || f_size(&file_) != sizeof record + record.payload ||
            record.guard != openosc::Crc32::compute(&record, sizeof record - sizeof record.guard))
            return completeInspection(SaveStatus::Damaged);
        pos_ = 0;
        crc_ = {};
        phase_ = Phase::InspectData;
    } else {
        uint8_t buffer[2048];
        const auto count = std::min<uint32_t>(sizeof buffer, record.payload - pos_);
        if (f_read(&file_, buffer, count, &got) != FR_OK || got != count) return completeInspection(SaveStatus::Io);
        crc_.update(buffer, count);
        pos_ += count;
        if (pos_ == record.payload)
            return completeInspection(crc_.value() == record.crc ? SaveStatus::Ok : SaveStatus::Damaged);
    }
    return SaveStatus::Ok;
}

SaveStatus SaveCheckpoint::step() {
    if (!active()) return SaveStatus::Ok;
    if (!data_ || !bytes_ || bytes_ > RG_SNAPSHOT_CAPACITY) return finish(SaveStatus::Damaged);
    switch (phase_) {
    case Phase::InspectOpen: case Phase::InspectData: return inspectChunk();
    case Phase::Select: {
        const auto target = pair_.writeTarget(entries_, bytes_, contents_, preserve_);
        if (target.duplicate) return finish(SaveStatus::Ok);
        slot_ = target.slot;
        publication_ = target.header;
        phase_ = Phase::Open;
        break;
    }
    case Phase::Open: {
        char path[PathSize];
        pair_.path(slot_, path);
        const auto result = f_open(&file_, path, FA_READ | FA_WRITE | FA_OPEN_ALWAYS);
        if (result != FR_OK) return finish(result == FR_DENIED ? SaveStatus::NoSpace : SaveStatus::Io);
        open_ = true;
        originalBytes_ = f_size(&file_);
        phase_ = Phase::Invalidate;
        break;
    }
    case Phase::Invalidate: {
        const SavePair::Record invalid{};
        const auto s = append(file_, &invalid, sizeof invalid);
        if (s != SaveStatus::Ok) return finish(s);
        phase_ = Phase::SyncInvalid;
        break;
    }
    case Phase::SyncInvalid:
        if (f_sync(&file_) != FR_OK) return finish(SaveStatus::Io);
        pos_ = 0;
        phase_ = Phase::Compare;
        break;
    case Phase::Compare: {
        if (pos_ == bytes_) { phase_ = Phase::Truncate; break; }
        const uint32_t offset = sizeof publication_ + pos_;
        chunk_ = std::min<uint32_t>(Block - offset % Block, bytes_ - pos_);
        if (f_tell(&file_) != offset) return finish(SaveStatus::Io);
        if (offset + chunk_ <= originalBytes_) {
            uint8_t buffer[Block];
            UINT got;
            if (f_read(&file_, buffer, chunk_, &got) != FR_OK || got != chunk_) return finish(SaveStatus::Io);
            if (!std::memcmp(data_ + pos_, buffer, chunk_)) { pos_ += chunk_; break; }
        }
        phase_ = Phase::Write;
        break;
    }
    case Phase::Write: {
        const auto offset = sizeof publication_ + pos_;
        if (f_tell(&file_) != offset && f_lseek(&file_, offset) != FR_OK) return finish(SaveStatus::Io);
        const auto s = append(file_, data_ + pos_, chunk_);
        if (s != SaveStatus::Ok) return finish(s);
        pos_ += chunk_;
        phase_ = Phase::Compare;
        break;
    }
    case Phase::Truncate:
        if (f_size(&file_) > f_tell(&file_) && f_truncate(&file_) != FR_OK) return finish(SaveStatus::Io);
        phase_ = Phase::SyncPayload;
        break;
    case Phase::SyncPayload:
        if (f_sync(&file_) != FR_OK) return finish(SaveStatus::Io);
        phase_ = Phase::Publish;
        break;
    case Phase::Publish: {
        if (f_lseek(&file_, 0) != FR_OK) return finish(SaveStatus::Io);
        const auto s = append(file_, &publication_, sizeof publication_);
        if (s != SaveStatus::Ok) return finish(s);
        phase_ = Phase::Close;
        break;
    }
    case Phase::Close: {
        const auto result = f_close(&file_);
        open_ = false;
        if (result != FR_OK) return finish(SaveStatus::Io);
        verifying_ = true;
        phase_ = Phase::InspectOpen;
        break;
    }
    case Phase::Idle: break;
    }
    return SaveStatus::Ok;
}
}
