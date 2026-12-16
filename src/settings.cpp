// Derived from DS5Dongle config.cpp by awalol. Only the USB rate is configurable.
#include "settings.h"
#include "utils.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico/btstack_flash_bank.h"
#include "pico/flash.h"
#include <cstring>

namespace {
// Use the sector immediately before BTstack's link-key storage.
constexpr uint32_t offset = PICO_FLASH_BANK_STORAGE_OFFSET - FLASH_SECTOR_SIZE;
constexpr uint32_t magic = 0x33524244; // Polling settings record signature

struct Record {
    uint32_t signature;
    uint32_t mode;
    uint32_t checksum;
};
static_assert(sizeof(Record) == 12 && offset % FLASH_SECTOR_SIZE == 0);

const auto *stored = reinterpret_cast<const Record *>(XIP_BASE + offset);

uint32_t checksum(const Record &r) {
    return crc32_seeded(reinterpret_cast<const uint8_t *>(&r), offsetof(Record, checksum), 0);
}

// flash_safe_execute parks the audio core before we touch the XIP flash.
void program(void *data) {
    const uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(offset, FLASH_SECTOR_SIZE);
    flash_range_program(offset, static_cast<const uint8_t *>(data), FLASH_PAGE_SIZE);
    restore_interrupts(irq);
}
}

uint8_t load_rate() {
    if (stored->signature != magic || stored->mode >= rate_count ||
        checksum(*stored) != stored->checksum) return default_rate;
    return static_cast<uint8_t>(stored->mode);
}

bool save_rate(uint8_t mode) {
    if (mode >= rate_count) return false;
    Record r{magic, mode, 0};
    r.checksum = checksum(r);

    alignas(4) uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xff, sizeof(page));
    memcpy(page, &r, sizeof(r));
    return flash_safe_execute(program, page, 1000) == PICO_OK &&
           memcmp(stored, &r, sizeof(r)) == 0;
}
