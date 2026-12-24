#include "retro_go_image.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/handoff.hpp"
#include "openosc/platform/input.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif

using namespace openosc;
namespace {
unsigned checks = 0, services = 0, jumps = 0;
uint32_t keys = 0, target = 0;
bool clockOn = true;
HostLtdc display;
void check(bool value, const char *description) {
    ++checks;
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", description); std::exit(1); }
}
void service() { ++services; }
void word(std::vector<uint8_t> &data, size_t offset, uint32_t value) {
    std::memcpy(data.data() + offset, &value, sizeof value);
}
std::vector<uint8_t> payload(size_t size = 8208) {
    std::vector<uint8_t> data(size, 0x55);
    word(data, 0, 0x2001ff00);
    word(data, 4, RetroGoVectors + 9);
    return data;
}
ImageHeader header(const std::vector<uint8_t> &data) {
    ImageHeader h{};
    std::memcpy(h.magic, ImageMagic, sizeof h.magic);
    h.format = 1; h.headerBytes = sizeof h; h.boardId = layout::BoardId;
    h.loadAddress = RetroGoVectors; h.payloadBytes = uint32_t(data.size());
    std::strcpy(h.version, "host-fixture");
    h.payloadCrc = Crc32::compute(data.data(), data.size());
    h.headerCrc = ImageValidator::headerCrc(h);
    return h;
}
void reject(ImageHeader h, const std::vector<uint8_t> &data, const char *description, bool repair = true) {
    if (repair) h.headerCrc = ImageValidator::headerCrc(h);
    check(!retroGoImageValid(h, data.data(), data.size(), service), description);
}
void *mapSlot() {
    void *wanted = reinterpret_cast<void *>(uintptr_t(RetroGoBase));
#if defined(_WIN32)
    return VirtualAlloc(wanted, layout::HeaderBytes + RetroGoMaxPayload,
                        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *result = mmap(wanted, layout::HeaderBytes + RetroGoMaxPayload,
                        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    return result == MAP_FAILED ? nullptr : result;
#endif
}
void unmapSlot(void *slot) {
#if defined(_WIN32)
    VirtualFree(slot, 0, MEM_RELEASE);
#else
    munmap(slot, layout::HeaderBytes + RetroGoMaxPayload);
#endif
}
void selfTest() {
    check(RetroGoBase == 0x081c0000 && RetroGoVectors == 0x081c0400 &&
          RetroGoMaxPayload == 255 * 1024 && RetroGoVectors + RetroGoMaxPayload == layout::FlashEnd,
          "NET1 slot exactly occupies final 256 KiB sector reservation");
    auto data = payload(); const auto valid = header(data);
    check(retroGoImageValid(valid, data.data(), data.size(), service), "valid CRC/vector/header image");
    check(services == 3, "long CRC verification services watchdog every 4096 bytes");
    check(retroGoImageValid(valid, data.data(), data.size()), "optional service callback may be null");
    auto bad = valid; bad.magic[0] ^= 1; reject(bad, data, "bad magic");
    bad = valid; bad.format = 2; reject(bad, data, "wrong embedded image format");
    bad = valid; --bad.headerBytes; reject(bad, data, "wrong header size");
    bad = valid; bad.version[31] = 'x'; reject(bad, data, "unterminated version");
    bad = valid; bad.boardId ^= 0x10000; reject(bad, data, "wrong hardware board");
    bad = valid; bad.loadAddress = 0x081a0400; reject(bad, data, "obsolete 383 KiB slot rejected");
    bad = valid; bad.loadAddress = layout::VectorBase; reject(bad, data, "OpenOSC vector address cannot masquerade as Retro-Go");
    for (unsigned n = 0; n < 8; ++n) { bad = valid; bad.payloadBytes = n; reject(bad, data, "short vector header"); }
    bad = valid; bad.payloadBytes = RetroGoMaxPayload + 1; reject(bad, data, "payload crosses physical flash end");
    check(!retroGoImageValid(valid, data.data(), data.size() - 1), "truncated available payload");
    check(!retroGoImageValid(valid, nullptr, 0), "empty unavailable storage rejected before pointer access");
    bad = valid; bad.headerCrc ^= 1; reject(bad, data, "header CRC corruption", false);
    auto damaged = data; damaged.back() ^= 1; reject(valid, damaged, "payload CRC corruption", false);
    for (uint32_t sp : {0x20000000U, 0x2001ff08U, 0x2001ff01U, 0x24010000U}) {
        damaged = data; word(damaged, 0, sp); reject(header(damaged), damaged, "invalid DTCM/alignment stack");
    }
    for (uint32_t pc : {RetroGoVectors + 8, RetroGoVectors + 7, RetroGoVectors + uint32_t(data.size()) + 1, 0x08040409U}) {
        damaged = data; word(damaged, 4, pc); reject(header(damaged), damaged, "invalid Thumb or reset target");
    }
    auto maximum = payload(RetroGoMaxPayload);
    word(maximum, 4, RetroGoVectors + RetroGoMaxPayload - 1);
    services = 0;
    check(retroGoImageValid(header(maximum), maximum.data(), maximum.size(), service), "last complete Thumb instruction and maximum payload fit");
    check(services == 64, "full relocated slot CRC callback count");

    // This address belongs to this test process only. No device or USB API is used.
    void *slot = mapSlot();
    check(slot == reinterpret_cast<void *>(uintptr_t(RetroGoBase)), "reserve host RAM at the firmware's virtual flash address");
    std::memcpy(slot, &valid, sizeof valid);
    std::memcpy(static_cast<uint8_t *>(slot) + layout::HeaderBytes, data.data(), data.size());
    for (uint32_t mask = 0; mask < 16; ++mask) {
        keys = mask; jumps = services = 0; target = 0; clockOn = true; display.GCR = LTDC_GCR_LTDCEN;
        tryRetroGo();
        const bool selected = (mask & Keypad::F4) && !(mask & Keypad::F2);
        check(jumps == unsigned(selected), "actual F1-F4 boot gate: F2 wins and default remains OpenOSC");
        check(selected ? target == RetroGoVectors : target == 0, "handoff only targets relocated vector table");
        check(selected ? services == 3 : services == 0, "non-F4/F2 paths never read or CRC the game slot");
        check(display.GCR == (selected ? 0U : LTDC_GCR_LTDCEN), "LTDC is disabled only for validated game handoff");
    }
    keys = Keypad::F4; jumps = 0; clockOn = false; display.GCR = LTDC_GCR_LTDCEN;
    tryRetroGo();
    check(jumps == 1 && display.GCR == LTDC_GCR_LTDCEN, "disabled LTDC clock is never accessed for shutdown");
    auto *mapped = static_cast<uint8_t *>(slot);
    mapped[layout::HeaderBytes + data.size() - 1] ^= 1;
    jumps = 0; tryRetroGo(); check(jumps == 0, "F4 with damaged game remains in OpenOSC");
    mapped[layout::HeaderBytes + data.size() - 1] ^= 1;
    bad = valid; bad.boardId ^= 0x10000; bad.headerCrc = ImageValidator::headerCrc(bad);
    std::memcpy(slot, &bad, sizeof bad); jumps = 0; tryRetroGo();
    check(jumps == 0, "F4 with wrong board remains in OpenOSC");
    unmapSlot(slot);
    std::printf("PASS: %u native checks; board %08x, Retro-Go vectors %08x\n", checks, layout::BoardId, RetroGoVectors);
}
}
HostLtdc *LTDC = &display;
bool hostLtdcClockEnabled() { return clockOn; }
void Board::service() { ::service(); }
uint32_t Keypad::read() { return keys; }
void Handoff::jump(uint32_t address) { ++jumps; target = address; }

int main(int argc, char **argv) {
    if (argc == 1) { selfTest(); return 0; }
    if (argc != 2) return 3;
    std::ifstream input(argv[1], std::ios::binary);
    if (!input) return 3;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (bytes.size() < sizeof(ImageHeader)) return 2;
    ImageHeader h; std::memcpy(&h, bytes.data(), sizeof h);
    return retroGoImageValid(h, bytes.data() + sizeof h, bytes.size() - sizeof h) ? 0 : 2;
}
