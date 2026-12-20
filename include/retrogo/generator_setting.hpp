#pragma once
#include "retrogo/saves.hpp"

namespace retrogo {
// A separate opt-in record. Removing both copies on Off prevents recovery
// of an older On preference if a subsequent write is interrupted.
class GeneratorSetting {
public:
    explicit GeneratorSetting(const char *root = ControlsPath)
        : pair_(root, "genaudio", 0, "cfg") {}

    bool enabled() const {
        uint8_t value = 0;
        uint32_t size = 0;
        return pair_.load(&value, sizeof(value), size) == SaveStatus::Ok &&
               size == sizeof(value) && value == 1;
    }

    SaveStatus save(bool enabled) const {
        const uint8_t value = 1;
        return enabled ? pair_.write(&value, sizeof(value)) : pair_.removeAll();
    }
private:
    SavePair pair_;
};
}
