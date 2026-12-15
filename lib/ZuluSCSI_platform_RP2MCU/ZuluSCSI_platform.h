/**
 * ZuluSCSI™ - Copyright (c) 2022-2025 Rabbit Hole Computing™
 *
 * ZuluSCSI™ firmware is licensed under the GPL version 3 or any later version.
 *
 * https://www.gnu.org/licenses/gpl-3.0.html
 * ----
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

// Platform-specific definitions for ZuluSCSI RP2040 hardware.

#pragma once

#include <stdint.h>
#include <Arduino.h>
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_platform_network.h"
#include <ZuluSCSI_settings.h>

#ifdef ZULUSCSI_PICO
// ZuluSCSI Pico carrier board variant
#include "ZuluSCSI_platform_gpio_Pico.h"
#elif defined(ZULUSCSI_PICO_2)
// ZuluSCSI Pico 2 carrier board variant
#include "ZuluSCSI_platform_gpio_Pico_2.h"
#elif defined(ZULUSCSI_BS2)
// BS2 hardware variant, using Raspberry Pico board on a carrier PCB
#include "ZuluSCSI_platform_gpio_BS2.h"
#elif defined(ZULUSCSI_BLASTER)
// RP2350B variant, using mcu chip directly
#include "ZuluSCSI_platform_gpio_Blaster.h"
#elif defined(ZULUSCSI_WIDE)
// RP2350B variant, support for 16-bit SCSI bus
#include "ZuluSCSI_platform_gpio_Wide.h"
#else
// Normal RP2040 variant, using RP2040 chip directly
#include "ZuluSCSI_platform_gpio_RP2040.h"
#endif

// Masks for buttons
#ifdef ZULUSCSI_WIDE
#  define EJECT_BTN_MAX  (1)
#elif defined(ZULUSCSI_BLASTER)
#  define EJECT_BTN_MAX  (3)
#elif defined(ZULUSCSI_RP2040)
#  define EJECT_BTN_MAX  (2)
#else
#  define EJECT_BTN_MAX (0)
#endif
#define EJECT_BTN_MASK ((1 << EJECT_BTN_MAX) - 1)
#define USER_BTN_MASK  (0)

#include "scsiHostPhy.h"


#ifdef __cplusplus
extern "C" {
#endif

/* These are used in debug output and default SCSI strings */
extern const char *g_platform_name;
extern bool g_i2c_claimed;
extern bool g_log_lock;
// NOTE: The driver supports synchronous speeds higher than 10MB/s, but this
// has not been tested due to lack of fast enough SCSI adapter.
// #define PLATFORM_MAX_SCSI_SPEED S2S_CFG_SPEED_SYNC_20

// Debug logging function, can be used to print to e.g. serial port.
// May get called from interrupt handlers.
void platform_log(const char *s);
inline void log_lock() {g_log_lock = true;}
inline void log_unlock() {g_log_lock = false;} 
void platform_flush_usb_log();

// Write text directly to the USB serial console, bypassing the log, after
// sending the log output that is waiting. Text that does not end the line can
// be overwritten in place by starting the next text with a carriage return.
// Before more log output, the platform ends such a line.
void platform_write_console(const char *text);

// Write part of a status line to the USB console without waiting.
// Writes only after all pending log output has been sent, so that log lines are not
// split up. Log output written later starts on a new line.
// Returns the number of bytes written, which can be 0.
uint32_t platform_write_console_nonblocking(const char *text, uint32_t len);
bool platform_emergency_log_save();

// Timing and delay functions.
// Arduino platform already provides these
unsigned long millis(void);
void delay(unsigned long ms);

// Short delays, can be called from interrupt mode
static inline void delay_ns(unsigned long ns)
{
    delayMicroseconds((ns + 999) / 1000);
}

// Approximate fast delay
static inline void delay_100ns()
{
    asm volatile ("nop \n nop \n nop \n nop \n nop \n nop \n nop \n nop \n nop \n nop \n nop");
}

// Initialize SD card and GPIO configuration
void platform_init();

// Initialization for main application, not used for bootloader
void platform_late_init();

// Initialize the SD card and mount its file system, returns the result of SD.begin()
bool platform_sd_card_init();

// Initialization after the SD Card has been found
void platform_post_sd_card_init();

// Set the status LED only if it is not in a blinking routine
void platform_write_led(bool state);
#define LED_ON()  platform_write_led(true)
#define LED_OFF() platform_write_led(false)
// Used by the blinking routine
void platform_set_blink_status(bool status);
// LED override will set the status LED regardless of the blinking routine
void platform_write_led_override(bool state);
#define LED_ON_OVERRIDE()  platform_write_led_override(true)
#define LED_OFF_OVERRIDE()  platform_write_led_override(false)

/**
 *  LED will "breath" when LED is in the off state
 *  \param breath true LED will breath, false will turn off breathing
 *  \param period_ms will cycle in that amount of milliseconds, 0 will breath the standard defined amount
 **/
void platform_led_breath(bool breath, uint32_t period_ms);

// Disable the status LED
void platform_disable_led(void);

// Specific error code tied to the MCU when the SD card is not detected
uint8_t platform_no_sd_card_on_init_error_code();

// Query whether initiator mode is enabled on targets with PLATFORM_HAS_INITIATOR_MODE
bool platform_is_initiator_mode_enabled();

// Setup soft watchdog if supported
void platform_reset_watchdog();

// Reset MCU
void platform_reset_mcu(uint32_t reset_in_ms);

// Returns an 8-byte (64bit) mcu id as an 8-byte array
const uint8_t* platform_get_8byte_mcu_id();

// Poll function that is called every few milliseconds.
// The SD card is free to access during this time, and pauses up to
// few milliseconds shouldn't disturb SCSI communication.
void platform_poll();

// Returns the state of any platform-specific buttons.
// The returned value should be a mask for buttons 1-8 in bits 0-7 respectively,
// where '1' is a button pressed and '0' is a button released.
// Debouncing logic is left up to the specific implementation.
// This function should return without significantly delay.
uint8_t platform_get_buttons();

uint32_t platform_sys_clock_in_hz();

// Return whether device supports reclocking the MCU
inline bool platform_reclock_supported(){return true;}

#ifdef RECLOCKING_SUPPORTED
// reclock the MCU
bool platform_reclock(zuluscsi_speed_grade_t speed_grade);
#endif

#ifdef PLATFORM_HAS_SNIFFER
bool platform_init_sniffer();
void platform_sniffer_poll();
#endif

// Returns true if reboot was for mass storage
mass_storage_mode platform_rebooted_into_mass_storage();

// Set callback that will be called during data transfer to/from SD card.
// This can be used to implement simultaneous transfer to SCSI bus.
typedef void (*sd_callback_t)(uint32_t bytes_complete);
void platform_set_sd_callback(sd_callback_t func, const uint8_t *buffer);

#ifdef SD_USE_RP2350_SDIO
// While enabled, SD card writes can return as soon as the data has been copied to the
// SDIO driver's write buffer, and the write completes in the background.
// Any later SD card access waits for it to complete, and retries it after a CRC error.
#define PLATFORM_HAS_SD_WRITE_BUFFERING 1
void platform_set_sd_write_buffering(bool enable);

// Number of buffered SD card writes since startup that failed even after retry
uint32_t platform_get_sd_write_buffer_failures();
#endif

// Check if there is a serial interface connected
bool platform_serial_connected();

// Write to the serial interface, 0 may returned if the serial interface is not ready
uint32_t platform_write_to_serial(uint8_t* data, uint32_t len);

// Reprogram firmware in main program area.
#ifndef RP2040_DISABLE_BOOTLOADER
#define PLATFORM_BOOTLOADER_SIZE (128 * 1024)
#define PLATFORM_FLASH_TOTAL_SIZE (1024 * 1024)
#define PLATFORM_FLASH_PAGE_SIZE 4096
bool platform_rewrite_flash_page(uint32_t offset, uint8_t buffer[PLATFORM_FLASH_PAGE_SIZE]);
#endif
void platform_boot_to_main_firmware();

// External flash map
//
// Every region below sits at a fixed, hardcoded offset. None of them may move
// without stranding data already written to boards in the field, and the ROM
// drive is the one that matters most: it has started at 1244 kB since before
// the two data regions existed, so the settings area and the profile store
// were carved out of the firmware's old allocation rather than pushing the
// ROM drive up.
//
//     offset      size  region
//     ---------------------------------------------------------------
//          0   1156 kB  bootloader + main firmware
//    1183744     16 kB  settings area (reserved), 4 erase sectors
//    1200128     72 kB  profile store, see src/zpdb_flash.cpp
//    1273856    rest    ROM drive, to the end of the flash chip
//
// The boundary between the two data regions is the only one free to move: the
// pair has to add up to the same 88 kB whatever the split, or the ROM drive
// moves with it. The settings area went from 2 erase sectors to 4 by taking
// 8 kB off the profile store, which had far more than it needed -- the 24
// profiles the shipped as400_disk_definitions.txt carries build a 32 kB store
// (utils/zpdb_build.py --report prints the figure for any set of profiles).
//
// The firmware's extent is enforced by the linker: PLATFORM_FLASH_FIRMWARE_SIZE
// must equal program_flash_allocation in platformio.ini, which becomes the
// length of the FLASH region in the generated linker script. A static_assert
// in ZuluSCSI_platform.cpp fails the build if the two drift apart.
#define PLATFORM_FLASH_FIRMWARE_SIZE    (1156 * 1024)
#define PLATFORM_FLASH_SETTINGS_OFFSET  PLATFORM_FLASH_FIRMWARE_SIZE
#define PLATFORM_FLASH_SETTINGS_SIZE    (16 * 1024)
#define PLATFORM_FLASH_PROFILES_OFFSET  (PLATFORM_FLASH_SETTINGS_OFFSET + PLATFORM_FLASH_SETTINGS_SIZE)
#define PLATFORM_FLASH_PROFILES_SIZE    (72 * 1024)
#define ROMDRIVE_OFFSET                 (PLATFORM_FLASH_PROFILES_OFFSET + PLATFORM_FLASH_PROFILES_SIZE)

// ROM drive in the unused external flash area
#ifndef RP2040_DISABLE_ROMDRIVE
#define PLATFORM_HAS_ROM_DRIVE 1
// Check maximum available space for ROM drive in bytes
uint32_t platform_get_romdrive_maxsize();

// Read ROM drive area
bool platform_read_romdrive(uint8_t *dest, uint32_t start, uint32_t count);

// Reprogram ROM drive area
#define PLATFORM_ROMDRIVE_PAGE_SIZE 4096
bool platform_write_romdrive(const uint8_t *data, uint32_t start, uint32_t count);
#endif

// Direct access to an arbitrary region of the external flash, used by the
// profile store (see src/zpdb_flash.cpp). Offsets are flash-relative, the
// same convention flash_range_erase() uses -- not XIP addresses.
#define PLATFORM_HAS_FLASH_REGION_ACCESS 1
#define PLATFORM_FLASH_SECTOR_SIZE 4096
#define PLATFORM_FLASH_PROGRAM_SIZE 256

// Read straight from the flash device, bypassing the XIP cache and the
// memory-mapped window: the data is streamed through the flash controller's
// FIFO, so nothing is cached and a value read back after a program is never
// stale. Any offset, length and destination alignment is accepted.
bool platform_flash_read(uint32_t flash_offset, void *dest, uint32_t count);

// Erase whole sectors. Both arguments must be PLATFORM_FLASH_SECTOR_SIZE
// multiples.
bool platform_flash_erase(uint32_t flash_offset, uint32_t count);

// Program an already-erased range. Both arguments must be
// PLATFORM_FLASH_PROGRAM_SIZE multiples.
bool platform_flash_program(uint32_t flash_offset, const uint8_t *data, uint32_t count);

#ifndef RP2MCU_USE_CPU_PARITY

// Parity lookup tables for write and read from SCSI bus.
// These are used by macros below and the code in scsi_accel_rp2040.cpp
extern const uint16_t g_scsi_parity_lookup[256];
extern const uint16_t g_scsi_parity_check_lookup[512];

// Generate parity for bytes. This is only used for slow control & command transfers.
// Returns the GPIO value without SCSI_IO_SHIFT.
static inline uint32_t scsi_generate_parity(uint8_t w)
{
    return g_scsi_parity_lookup[w];
}

// Check parity of a byte.
// Argument is the return value from SCSI_IN_DATA().
// Return true if parity is valid.
static inline bool scsi_check_parity(uint32_t w)
{
    return g_scsi_parity_check_lookup[(w ^ 0x1FF) & 0x1FF] & 0x100;
}

#endif

// Returns the default eject button number if the board has a physical eject button 
uint8_t platform_phy_eject_button();

// Track which eject buttons are enabled
void platform_set_eject_button(uint8_t eject_button);

// Track which COW buttons are enabled
// Allow cow button to be 1 outside the allowable button numbers for eject
// This is so it can be used in the USB serial menu system with boards without two physical eject buttons
void platform_set_cow_button(uint8_t cow_button);

// Get the current state of COW buttons override,
// This can be tested to see if a cow button is overridden on, if not the current platform_get_buttons() state should be used
uint8_t platform_get_cow_buttons_override();

#ifdef ZULUSCSI_WIDE
// Returns true if the SCSI connector is SCA
bool platform_is_sca();
#endif

#ifdef __cplusplus
}



// SD card driver for SdFat

#ifdef SD_USE_SDIO
class SdioConfig;
extern SdioConfig g_sd_sdio_config;
#define SD_CONFIG g_sd_sdio_config
#define SD_CONFIG_CRASH g_sd_sdio_config
#else
class SdSpiConfig;
extern SdSpiConfig g_sd_spi_config;
#define SD_CONFIG g_sd_spi_config
#define SD_CONFIG_CRASH g_sd_spi_config
#endif

#endif
