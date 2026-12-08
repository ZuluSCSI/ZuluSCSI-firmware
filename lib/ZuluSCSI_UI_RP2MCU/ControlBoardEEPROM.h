/**
 * ZuluSCSI™ - Copyright (c) 2026 Rabbit Hole Computing™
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

// The ZuluControlBoard EEPROM describes the control board: its display and its controls.
// It is an AT24C01D, 128 bytes at I2C address ZULUCONTROLBOARD_EEPROM_ADDRESS, and this
// struct is stored at the start of it. The fields match a ZULUCONTROLBOARDEEPROM*.ini file,
// see ZuluControlBoardEEPROM-128x32.ini. 16 bit values are little endian.

#pragma once

#include <stdint.h>
#include <stddef.h>
#include "ZuluSCSI_config.h"

#define ZULUCONTROLBOARD_EEPROM_DATA_SIZE 64

typedef struct __attribute__((__packed__)) zulucontrolboard_eeprom_t
{
    // [ZuluControlBoard] and [Display], 32 bytes
    uint8_t magicByte;              // ZULUCONTROLBOARD_EEPROM_MAGIC_BYTE
    uint8_t version;
    uint8_t displayCommunication;   // 1 = I2C
    uint8_t displayAddress;
    uint8_t displayType;            // 1 = SSD1306
    union
    {
        uint8_t raw;
        struct
        {
            uint8_t flipDisplay : 1;    // bit 0 = flip display
            uint8_t reserved : 7;
        } bits;
    } displaySettings;
    uint16_t displayWidth;
    uint16_t displayHeight;
    uint8_t displayColors;          // 2 = monochrome
    uint8_t displayBitDepth;
    uint16_t displayBrightness;     // not used
    uint8_t reserved1[18];

    // [Control], 32 bytes
    uint8_t controlCommunication;   // 1 = I2C
    uint8_t controlAddress;
    uint8_t controlMapping;         // 1 = standard
    uint16_t controlEnabled;        // standard mapping (1) bit 0 rotary, 1 rotary button, 2 user button, 3 eject button
    int8_t controlRotaryTicks;
    uint8_t reserved2[26];
} zulucontrolboard_eeprom_t;

static_assert(sizeof(zulucontrolboard_eeprom_t) == ZULUCONTROLBOARD_EEPROM_DATA_SIZE,
              "The ZuluControlBoard EEPROM data is 64 bytes");

// Read the first length bytes of the EEPROM, false if it doesn't answer
bool controlBoardEEPROMRead(uint8_t *data, size_t length);

// Read the EEPROM, false if it doesn't answer or doesn't start with the magic byte
bool controlBoardEEPROMReadConfig(zulucontrolboard_eeprom_t *config);

// controlBoardEEPROMInit() and controlBoardEEPROMPoll(), for programming it, are declared in ui.h

// In control.cpp:

// Use the display and I/O expander an EEPROM describes, zuluscsi.ini settings override it
void controlBoardApplyEEPROM(const zulucontrolboard_eeprom_t *config);

// Programming: start the display of a control board that was just connected and show the
// ZuluSCSI logo on it, false if the display isn't answering
bool controlBoardShowLogo();

// Programming: change the text shown with the logo, line1 and line2 at most 10 characters
void controlBoardShowText(const char *line1, const char *line2);

// Programming: 1 or -1 when the rotary encoder has turned a detent, 0 otherwise
int controlBoardRotaryStep(uint8_t inputs);

// Read all of the I/O expander's inputs, active low, false if it isn't answering
bool controlBoardReadInputs(uint8_t *inputs);
