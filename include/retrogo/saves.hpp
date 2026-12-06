#pragma once
#include "retrogo/core.h"
#include "retrogo/media.hpp"
#include "openosc/update/crc32.hpp"

namespace retrogo {
enum class SaveStatus { Ok, Empty, Damaged, NoSpace, Io };
enum class SaveSlot { Automatic, A, B };
struct SaveVersion {
    uint32_t generation{};
    SaveSlot slot = SaveSlot::Automatic;
    uint32_t guard{}; // Binds the selection to this length and payload CRC as well.
};
class SavePair {
public:
    SavePair(const char *root, const char *id, uint32_t identity, const char *kind);
    // Enumerate the verified on-disk generations in descending order. An
    // unused entry has slot == Automatic. Selection never writes to the pair.
    SaveStatus versions(SaveVersion (&sorted)[2]) const;
    SaveStatus loadVersion(const SaveVersion &version, void *data, uint32_t capacity,
                           uint32_t &bytes) const;
    SaveStatus removeVersion(const SaveVersion &version) const;
    // Both files of this pair only, including damaged ones. Missing is OK.
    // On partial failure callers can safely retry after reviewing storage.
    SaveStatus removeAll() const;
    SaveStatus load(void *data, uint32_t capacity, uint32_t &bytes) const;
    // Protect the physical slot the emulator last successfully restored.
    SaveStatus write(const void *data, uint32_t bytes, SaveSlot preserve = SaveSlot::Automatic) const;

private:
    friend class SaveCheckpoint;
    struct Record {
        uint32_t magic, generation, payload, crc, guard;
    };
    struct Entry { Record header{}; SaveStatus status = SaveStatus::Empty; };
    struct WriteTarget { unsigned slot; Record header; bool duplicate; };
    WriteTarget writeTarget(const Entry (&entries)[2], uint32_t bytes, uint32_t crc, SaveSlot preserve) const;
    Entry inspect(unsigned slot, void *data, uint32_t capacity) const;
    SaveStatus removeSlot(unsigned slot) const;
    static unsigned newest(const Entry (&records)[2]);
    void path(unsigned slot, char (&result)[PathSize]) const;
    static constexpr uint32_t Magic = 0x31534752; // RGS1
    const char *root_;
    const char *id_;
    uint32_t identity_;
    const char *kind_;
};

// Incremental writer for periodic cartridge or emulator snapshots. Each step returns to the
// game between I/O operations; data must stay immutable until completion.
class SaveCheckpoint {
public:
    void start(const SavePair &pair, const void *data, uint32_t bytes, uint32_t crc,
               SaveSlot preserve = SaveSlot::Automatic);
    bool active() const { return phase_ != Phase::Idle; }
    SaveStatus step();
    SaveStatus cancel();

private:
    enum class Phase { Idle, InspectOpen, InspectData, Select, Open, Invalidate,
        SyncInvalid, Compare, Write, Truncate, SyncPayload, Publish, Close };
    SaveStatus completeInspection(SaveStatus result);
    SaveStatus finish(SaveStatus result);
    SaveStatus inspectChunk();
    static constexpr unsigned Block = 512; // FAT logical sector minimum
    SavePair pair_{nullptr, nullptr, 0, nullptr};
    SavePair::Entry entries_[2]{};
    SavePair::Record publication_{};
    FIL file_{};
    openosc::Crc32 crc_;
    const uint8_t *data_ = nullptr;
    uint32_t bytes_ = 0, contents_ = 0, pos_ = 0, originalBytes_ = 0;
    unsigned slot_ = 0, chunk_ = 0;
    SaveSlot preserve_ = SaveSlot::Automatic;
    Phase phase_ = Phase::Idle;
    bool open_ = false, verifying_ = false;
};
}
