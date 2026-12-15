#pragma once

#include <stdbool.h>
#include <stdint.h>

#define RF_USB_DUMPS_DIR "sdmc:/retrocartlan/usb-dumps"

typedef struct {
    char title[49];
    char code[17];
    char platform[8], file_id[20];
    char header_sha256[65];
    uint32_t rom_size;
    uint8_t type, mapper;
    bool waiting_for_cart;
} RfUsbCart;

typedef struct {
    char folder[160];
    char rom_sha256[65], save_sha256[65];
    uint32_t save_size;
    const char *save_error;
} RfUsbDump;

/* Returns false to cancel. The callback runs on the calling thread. */
typedef bool (*RfUsbProgress)(const char *phase, uint32_t done, uint32_t total);
const char *rf_usb_probe(RfUsbCart *cart, const RfUsbCart *cached, RfUsbProgress progress);
const char *rf_usb_dump(const RfUsbCart *expected, bool include_save, RfUsbDump *dump, RfUsbProgress progress);
const char *rf_usb_rom_extension(const RfUsbCart *cart);
void rf_usb_saved_header_range(const RfUsbCart *cart, uint32_t *offset, uint32_t *length);
