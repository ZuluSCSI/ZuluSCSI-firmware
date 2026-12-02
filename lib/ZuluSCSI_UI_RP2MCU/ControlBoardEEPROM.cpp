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

// Reading the ZuluControlBoard EEPROM, and programming it from a ZULUCONTROLBOARDEEPROM*.ini
// file when ControlBoardEEPROMProgramming = 1.
//
// For programming, the .ini file is turned into the 64 bytes of zulucontrolboard_eeprom_t once,
// when the settings are read, and the ZuluSCSI runs the programming loop instead of SCSI. The
// EEPROM is read every EEPROM_POLL_INTERVAL_MS. When it reads differently from the .ini file
// twice running, the .ini file's bytes are written to it and read back to check them. Control
// boards can be plugged in one after the other: each is programmed once when it is found, and
// a failed one isn't tried again until it has been disconnected. Once a board's EEPROM matches,
// its display shows the ZuluSCSI logo and the changes on its inputs are logged, for testing it.

#if defined(CONTROL_BOARD)

#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <SdFat.h>
#include <Wire.h>
#include <minIni.h>
#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_settings.h"
#include "ui.h"
#include "control.h"
#include "ControlBoardEEPROM.h"

#define EEPROM_PAGE_SIZE 8          // AT24C01D page write size, in bytes
#define EEPROM_WRITE_TIMEOUT_MS 20  // AT24C01D write cycle takes 5 ms at most
#define EEPROM_POLL_INTERVAL_MS 500 // how often the EEPROM is read when programming
#define INPUT_POLL_INTERVAL_MS 2    // how often a programmed board's inputs are read
#define DISPLAY_INTERVAL_MS 50      // drawing takes a while, input changes are shown at most this often

static_assert(ZULUCONTROLBOARD_EEPROM_DATA_SIZE % EEPROM_PAGE_SIZE == 0,
              "The EEPROM data is written a page at a time");

extern TwoWire g_wire;
extern SdFs SD;
extern bool g_sdcard_present;
extern uint32_t g_i2c_bus_speed;
extern int g_controls_i2c_addr;

typedef enum
{
    EEPROM_NOT_CONNECTED,
    EEPROM_MATCHES,
    EEPROM_FAILED, // not written again until it has been disconnected
} eeprom_programmer_state_t;

typedef enum
{
    INPUTS_UNKNOWN,     // not read since the board was connected
    INPUTS_READ,        // lastInputs is what they were
    INPUTS_NOT_ANSWERING,
} inputs_state_t;

static struct
{
    bool enabled;
    eeprom_programmer_state_t state;
    uint32_t lastPoll;
    inputs_state_t inputsState;
    uint8_t lastInputs;
    uint32_t lastInputPoll;
    int rotaryCount; // detents turned since the board was connected
    char displayLine1[16]; // the last input change, to show with the logo
    char displayLine2[16];
    bool displayPending;
    uint32_t lastDisplayDraw;
    char iniName[64]; // for the log, may be cut short
    uint8_t data[ZULUCONTROLBOARD_EEPROM_DATA_SIZE];
} g_programmer;

// A key in the .ini file and the bytes of zulucontrolboard_eeprom_t it goes in
typedef struct
{
    const char *section;
    const char *key;
    uint8_t offset;
    uint8_t size; // 1 or 2 bytes
    bool isSigned;
    long defaultValue; // when the key isn't in the .ini file
} eeprom_ini_field_t;

#define EEPROM_FIELD(section, key, member, isSigned, defaultValue) \
    { section, key, offsetof(zulucontrolboard_eeprom_t, member), \
      sizeof(((zulucontrolboard_eeprom_t *)0)->member), isSigned, defaultValue }

static const eeprom_ini_field_t g_eepromIniFields[] =
{
    EEPROM_FIELD("ZuluControlBoard", "MagicByte",     magicByte,            false, ZULUCONTROLBOARD_EEPROM_MAGIC_BYTE),
    EEPROM_FIELD("ZuluControlBoard", "Version",       version,              false, 0),
    EEPROM_FIELD("Display",          "Communication", displayCommunication, false, 0),
    EEPROM_FIELD("Display",          "Address",       displayAddress,       false, 0),
    EEPROM_FIELD("Display",          "Type",          displayType,          false, 0),
    EEPROM_FIELD("Display",          "Settings",      displaySettings,      false, 0),
    EEPROM_FIELD("Display",          "Width",         displayWidth,         false, 0),
    EEPROM_FIELD("Display",          "Height",        displayHeight,        false, 0),
    EEPROM_FIELD("Display",          "Colors",        displayColors,        false, 0),
    EEPROM_FIELD("Display",          "Bit_Depth",     displayBitDepth,      false, 0),
    EEPROM_FIELD("Display",          "Brightness",    displayBrightness,    false, 0),
    EEPROM_FIELD("Control",          "Communication", controlCommunication, false, 0),
    EEPROM_FIELD("Control",          "Address",       controlAddress,       false, 0),
    EEPROM_FIELD("Control",          "Mapping",       controlMapping,       false, 0),
    EEPROM_FIELD("Control",          "Enabled",       controlEnabled,       false, 0),
    EEPROM_FIELD("Control",          "Rotary_Ticks",  controlRotaryTicks,   true,  0),
};

/***************************************************************************************
 * EEPROM access, on the control board's I2C bus
 ***************************************************************************************/

bool controlBoardEEPROMRead(uint8_t *data, size_t length)
{
    g_wire.beginTransmission(ZULUCONTROLBOARD_EEPROM_ADDRESS);
    g_wire.write((uint8_t)0); // word address
    if (g_wire.endTransmission(false) != 0)
    {
        return false;
    }
    if (g_wire.requestFrom((uint8_t)ZULUCONTROLBOARD_EEPROM_ADDRESS, length) != length)
    {
        return false;
    }
    for (size_t i = 0; i < length; i++)
    {
        data[i] = g_wire.read();
    }
    return true;
}

bool controlBoardEEPROMReadConfig(zulucontrolboard_eeprom_t *config)
{
    return controlBoardEEPROMRead((uint8_t *)config, sizeof(*config))
        && config->magicByte == ZULUCONTROLBOARD_EEPROM_MAGIC_BYTE;
}

// The EEPROM doesn't answer its address until a write cycle has finished. Sending it only the
// word address, with no data, writes nothing.
static bool eepromWaitForWrite()
{
    uint32_t start = millis();
    do
    {
        g_wire.beginTransmission(ZULUCONTROLBOARD_EEPROM_ADDRESS);
        g_wire.write((uint8_t)0);
        if (g_wire.endTransmission() == 0)
        {
            return true;
        }
    } while ((uint32_t)(millis() - start) < EEPROM_WRITE_TIMEOUT_MS);
    return false;
}

static bool eepromWrite(const uint8_t *data, size_t length)
{
    for (size_t offset = 0; offset < length; offset += EEPROM_PAGE_SIZE)
    {
        g_wire.beginTransmission(ZULUCONTROLBOARD_EEPROM_ADDRESS);
        g_wire.write((uint8_t)offset);
        g_wire.write(data + offset, EEPROM_PAGE_SIZE);
        if (g_wire.endTransmission() != 0 || !eepromWaitForWrite())
        {
            return false;
        }
    }
    return true;
}

static void logEEPROMData(const char *label, const uint8_t *data)
{
    const size_t half = ZULUCONTROLBOARD_EEPROM_DATA_SIZE / 2;
    logmsg(label, bytearray(data, half));
    logmsg(label, bytearray(data + half, half));
}

/***************************************************************************************
 * The .ini file
 ***************************************************************************************/

// A whole number, in decimal, or in hex with a 0x prefix, with nothing after it
static bool parseIniNumber(const char *text, long *value)
{
    const char *p = text;
    bool negative = false;
    if (*p == '-' || *p == '+')
    {
        negative = (*p == '-');
        p++;
    }

    int base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
    {
        base = 16;
        p += 2;
    }
    if (base == 16 ? !isxdigit((unsigned char)*p) : !isdigit((unsigned char)*p))
    {
        return false;
    }

    char *end;
    unsigned long magnitude = strtoul(p, &end, base);
    if (*end != '\0')
    {
        return false;
    }
    if (magnitude > 0x7FFFFFFFUL)
    {
        magnitude = 0x7FFFFFFFUL; // out of range for every field
    }
    *value = negative ? -(long)magnitude : (long)magnitude;
    return true;
}

// Fill data from the .ini file, false if a value is missing a number or out of range
static bool loadEEPROMIni(const char *filename, uint8_t *data)
{
    memset(data, 0, ZULUCONTROLBOARD_EEPROM_DATA_SIZE);
    bool ok = true;

    for (const eeprom_ini_field_t &field : g_eepromIniFields)
    {
        char text[32];
        long value = field.defaultValue;
        if (ini_gets(field.section, field.key, "", text, sizeof(text), filename) == 0)
        {
            logmsg("Control board EEPROM: [", field.section, "] ", field.key, " isn't in ", filename,
                   ", using ", (int)value);
        }
        else if (!parseIniNumber(text, &value))
        {
            logmsg("Control board EEPROM: [", field.section, "] ", field.key, " = ", text, " in ", filename,
                   " isn't a number");
            ok = false;
            continue;
        }

        int bits = field.size * 8;
        long min = field.isSigned ? -(1L << (bits - 1)) : 0;
        long max = field.isSigned ? (1L << (bits - 1)) - 1 : (1L << bits) - 1;
        if (value < min || value > max)
        {
            logmsg("Control board EEPROM: [", field.section, "] ", field.key, " = ", text, " in ", filename,
                   " is out of range, it must be from ", (int)min, " to ", (int)max);
            ok = false;
            continue;
        }

        // Little endian
        data[field.offset] = (uint8_t)(value & 0xFF);
        if (field.size == 2)
        {
            data[field.offset + 1] = (uint8_t)((value >> 8) & 0xFF);
        }
    }
    return ok;
}

// The first ZULUCONTROLBOARDEEPROM*.ini file in the root folder of the SD card
static bool findEEPROMIni(char *filename, size_t size)
{
    const size_t prefixLength = strlen(ZULUCONTROLBOARD_EEPROM_INI_PREFIX);
    FsFile root = SD.open("/", O_RDONLY);
    FsFile file;
    bool found = false;
    while (!found && file.openNext(&root, O_RDONLY))
    {
        if (!file.isDir())
        {
            file.getName(filename, size);
            const char *extension = strrchr(filename, '.');
            found = extension != nullptr && strcasecmp(extension, ".ini") == 0
                 && strncasecmp(filename, ZULUCONTROLBOARD_EEPROM_INI_PREFIX, prefixLength) == 0;
        }
        file.close();
    }
    root.close();
    return found;
}

// (Re)start the I2C bus, whether or not a display was found at boot, and stop
// platform_get_buttons() reading its pins as buttons
static void claimI2CBus()
{
    gpio_set_drive_strength(GPIO_I2C_SCL, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_drive_strength(GPIO_I2C_SDA, GPIO_DRIVE_STRENGTH_12MA);
    if (g_i2c_bus_speed != STANDARD_I2C_CLK_SPEED)
    {
        g_i2c_bus_speed = FAST_I2C_CLK_SPEED;
    }

    // The pins may have been taken as buttons, begin() gives them back to I2C
    g_wire.end();
    g_wire.setClock(g_i2c_bus_speed);
    g_wire.begin();
    g_i2c_claimed = true;
}

/***************************************************************************************
 * Testing a programmed board
 ***************************************************************************************/

typedef struct
{
    const char *name;      // for the log
    const char *shortName; // for the display, at most 10 characters
    bool button;           // pressed when low
} input_info_t;

// The expander's inputs, nullptr for the unused ones. Named for what the buttons do in
// controlLoop(): EXP_USER_PIN is the user button and EXP_EJECT_PIN is the eject button.
static const input_info_t *inputInfo(int pin)
{
    static const input_info_t rotaryA = {"rotary A", "Rotary A", false};
    static const input_info_t rotaryB = {"rotary B", "Rotary B", false};
    static const input_info_t user = {"user button", "User", true};
    static const input_info_t eject = {"eject button", "Eject", true};
    static const input_info_t rotaryButton = {"rotary button", "Rotary btn", true};
    switch (pin)
    {
        case EXP_ROT_A_PIN: return &rotaryA;
        case EXP_ROT_B_PIN: return &rotaryB;
        case EXP_USER_PIN:  return &user;
        case EXP_EJECT_PIN: return &eject;
        case EXP_ROT_PIN:   return &rotaryButton;
        default:            return nullptr;
    }
}

// "pressed" and "released" for the buttons, "low" and "high" for the others
static const char *inputLevel(const input_info_t *info, bool low)
{
    if (info != nullptr && info->button)
    {
        return low ? "pressed" : "released";
    }
    return low ? "low" : "high";
}

// Log the inputs, naming the ones in which. The inputs are active low.
static void logInputs(uint8_t inputs, uint8_t which)
{
    char text[200];
    size_t length = 0;
    text[0] = '\0';
    for (int pin = 0; pin < 8 && length < sizeof(text); pin++)
    {
        if (!(which & (1 << pin)))
        {
            continue;
        }
        const input_info_t *info = inputInfo(pin);
        const char *level = inputLevel(info, !(inputs & (1 << pin)));
        const char *separator = length > 0 ? ", " : "";
        if (info != nullptr)
        {
            length += snprintf(text + length, sizeof(text) - length, "%s%s %s", separator, info->name, level);
        }
        else
        {
            length += snprintf(text + length, sizeof(text) - length, "%sinput %d %s", separator, pin, level);
        }
    }
    logmsg("Control board inputs ", inputs, text[0] != '\0' ? ": " : "", text);
}

// Show it with the logo, the next time the display can be drawn
static void showOnDisplay(const char *line1, const char *line2)
{
    strncpy(g_programmer.displayLine1, line1, sizeof(g_programmer.displayLine1) - 1);
    g_programmer.displayLine1[sizeof(g_programmer.displayLine1) - 1] = '\0';
    strncpy(g_programmer.displayLine2, line2, sizeof(g_programmer.displayLine2) - 1);
    g_programmer.displayLine2[sizeof(g_programmer.displayLine2) - 1] = '\0';
    g_programmer.displayPending = true;
}

// Show the button that changed, the rotary encoder's turns are shown by detent instead
static void showInputChange(uint8_t inputs, uint8_t changed)
{
    changed &= ~((1 << EXP_ROT_A_PIN) | (1 << EXP_ROT_B_PIN));
    for (int pin = 0; pin < 8; pin++)
    {
        if (changed & (1 << pin))
        {
            const input_info_t *info = inputInfo(pin);
            char name[16];
            if (info != nullptr)
            {
                snprintf(name, sizeof(name), "%s", info->shortName);
            }
            else
            {
                snprintf(name, sizeof(name), "Input %d", pin);
            }
            showOnDisplay(name, inputLevel(info, !(inputs & (1 << pin))));
            return;
        }
    }
}

// A board was connected and its EEPROM matches the .ini file
static void boardProgrammed()
{
    controlBoardShowLogo();
    g_programmer.inputsState = INPUTS_UNKNOWN;
    g_programmer.lastInputPoll = millis() - INPUT_POLL_INTERVAL_MS; // read them on the next poll
    g_programmer.rotaryCount = 0;
    g_programmer.displayPending = false;
    g_programmer.lastDisplayDraw = millis();
}

static void boardDisconnected()
{
    if (g_programmer.state != EEPROM_NOT_CONNECTED)
    {
        logmsg("Control board EEPROM disconnected");
        g_programmer.state = EEPROM_NOT_CONNECTED;
    }
}

// Log the changes on a programmed board's inputs
static void pollInputs()
{
    uint8_t inputs;
    if (!controlBoardReadInputs(&inputs))
    {
        // Unplugging the board stops the expander answering, check for that first
        g_wire.beginTransmission(ZULUCONTROLBOARD_EEPROM_ADDRESS);
        if (g_wire.endTransmission() != 0)
        {
            boardDisconnected();
        }
        else if (g_programmer.inputsState != INPUTS_NOT_ANSWERING)
        {
            logmsg("Control board I/O expander at I2C address ", (uint8_t)g_controls_i2c_addr, " isn't answering");
            g_programmer.inputsState = INPUTS_NOT_ANSWERING;
        }
        return;
    }

    if (g_programmer.inputsState != INPUTS_READ)
    {
        // Name the ones that are low to start with
        logmsg("Control board I/O expander at I2C address ", (uint8_t)g_controls_i2c_addr, " answers");
        logInputs(inputs, (uint8_t)~inputs);
        g_programmer.inputsState = INPUTS_READ;
    }
    else if (inputs != g_programmer.lastInputs)
    {
        uint8_t changed = inputs ^ g_programmer.lastInputs;
        logInputs(inputs, changed);
        showInputChange(inputs, changed);
    }
    g_programmer.lastInputs = inputs;

    int step = controlBoardRotaryStep(inputs);
    if (step != 0)
    {
        g_programmer.rotaryCount += step;
        char count[16];
        snprintf(count, sizeof(count), "%+d", g_programmer.rotaryCount);
        showOnDisplay("Rotary", count);
    }
}

/***************************************************************************************
 * Programming
 ***************************************************************************************/

extern "C" bool controlBoardEEPROMInit()
{
    g_programmer.enabled = false;
    g_programmer.state = EEPROM_NOT_CONNECTED;

    scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
    if (!cfg->controlBoardEEPROMProgramming || !g_sdcard_present)
    {
        return false;
    }

#if defined(ZULUSCSI_MCU_RP20XX) && defined(ENABLE_AUDIO_OUTPUT_SPDIF)
    if (cfg->enableCDAudio)
    {
        logmsg("ControlBoardEEPROMProgramming is ignored, CD audio uses the control board's I2C pins");
        return false;
    }
#endif

    char filename[MAX_FILE_PATH + 1];
    if (!findEEPROMIni(filename, sizeof(filename)))
    {
        logmsg("ControlBoardEEPROMProgramming is on, but there is no ", ZULUCONTROLBOARD_EEPROM_INI_PREFIX,
               "*.ini file in the root folder of the SD card");
        return false;
    }
    if (!loadEEPROMIni(filename, g_programmer.data))
    {
        logmsg("Control board EEPROM programming is off until the errors in ", filename, " are fixed");
        return false;
    }

    claimI2CBus();
    strncpy(g_programmer.iniName, filename, sizeof(g_programmer.iniName) - 1);
    g_programmer.iniName[sizeof(g_programmer.iniName) - 1] = '\0';
    g_programmer.lastPoll = millis() - EEPROM_POLL_INTERVAL_MS; // read it on the first poll
    g_programmer.enabled = true;

    logmsg("Control board EEPROM programming from ", filename, ", the EEPROM is at I2C address ",
           (uint8_t)ZULUCONTROLBOARD_EEPROM_ADDRESS);
    logEEPROMData("Control board EEPROM data: ", g_programmer.data);

    // Programmed boards are tested with the display and I/O expander the .ini file describes
    controlBoardApplyEEPROM((const zulucontrolboard_eeprom_t *)g_programmer.data);
    return true;
}

extern "C" void controlBoardEEPROMPoll()
{
    if (!g_programmer.enabled)
    {
        return;
    }
    uint32_t now = millis();
    if (g_programmer.state == EEPROM_MATCHES
        && (uint32_t)(now - g_programmer.lastInputPoll) >= INPUT_POLL_INTERVAL_MS)
    {
        g_programmer.lastInputPoll = now;
        pollInputs();
    }
    if (g_programmer.state == EEPROM_MATCHES && g_programmer.displayPending
        && (uint32_t)(now - g_programmer.lastDisplayDraw) >= DISPLAY_INTERVAL_MS)
    {
        g_programmer.displayPending = false;
        g_programmer.lastDisplayDraw = now;
        controlBoardShowText(g_programmer.displayLine1, g_programmer.displayLine2);
    }
    if ((uint32_t)(now - g_programmer.lastPoll) < EEPROM_POLL_INTERVAL_MS)
    {
        return;
    }
    g_programmer.lastPoll = now;

    uint8_t current[ZULUCONTROLBOARD_EEPROM_DATA_SIZE];
    if (!controlBoardEEPROMRead(current, sizeof(current)))
    {
        boardDisconnected();
        return;
    }

    bool connected = g_programmer.state == EEPROM_NOT_CONNECTED;
    if (memcmp(current, g_programmer.data, sizeof(current)) == 0)
    {
        if (g_programmer.state != EEPROM_MATCHES)
        {
            if (connected)
            {
                logmsg("Control board EEPROM connected, it already matches ", g_programmer.iniName);
            }
            g_programmer.state = EEPROM_MATCHES;
            boardProgrammed();
        }
        return;
    }

    if (g_programmer.state == EEPROM_FAILED)
    {
        return;
    }

    // Read it again, so a glitch on the bus doesn't cause a write
    uint8_t again[ZULUCONTROLBOARD_EEPROM_DATA_SIZE];
    if (!controlBoardEEPROMRead(again, sizeof(again)) || memcmp(current, again, sizeof(current)) != 0)
    {
        return;
    }

    logmsg("Control board EEPROM ", connected ? "connected" : "changed", ", it doesn't match ",
           g_programmer.iniName, ", programming it");
    logEEPROMData("Control board EEPROM was:  ", current);

    const char *failure = nullptr;
    if (!eepromWrite(g_programmer.data, sizeof(g_programmer.data)))
    {
        failure = "it stopped answering while being written.";
    }
    else if (!controlBoardEEPROMRead(again, sizeof(again)))
    {
        failure = "it couldn't be read back.";
    }
    else if (memcmp(again, g_programmer.data, sizeof(again)) != 0)
    {
        failure = "it reads back differently, is it write protected?";
        logEEPROMData("Control board EEPROM read: ", again);
    }

    if (failure != nullptr)
    {
        logmsg("Control board EEPROM programming failed, ", failure,
               " It won't be written again until it has been disconnected");
        g_programmer.state = EEPROM_FAILED;
        return;
    }

    logmsg("Control board EEPROM programmed from ", g_programmer.iniName, " and verified");
    g_programmer.state = EEPROM_MATCHES;
    boardProgrammed();
}

#endif // CONTROL_BOARD
