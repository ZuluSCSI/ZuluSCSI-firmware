/**
 * Copyright (c) 2025 Guy Taylor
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

#if defined(CONTROL_BOARD)

#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_settings.h"
#include <ZuluSCSI_buffer_control.h>
#include <minIni.h>
#include <scsi2sd.h>
#include <new>

#include "SystemMode.h"
#include "control.h"
#include "cache.h"
#include "control_global.h"
#include "Screen.h"
#include "MessageBox.h"
#include "SplashScreen.h"
#include "CopyScreen.h"
#include "InitiatorMainScreen.h"
#include "ScreenSaver.h"
#include "UISDNavigator.h"
#include "SimpleScreen.h"
#include "UISettings.h"
#include "ControlBoardEEPROM.h"

#define TOTAL_CONTROL_BOARD_BUTTONS 3

#define SCREEN_WIDTH 128 // OLED display width, in pixels
#define SCREEN_HEIGHT 64 // OLED display height used until the configured size is known, in pixels
#define SCREEN_HEIGHT_COMPACT 32 // OLED display height of the 128x32 option, in pixels
#define OLED_RESET     -1 // Reset pin # (or -1 if sharing Arduino reset pin)
#define SCREEN_ADDRESS 0x3C ///< See datasheet for Address; 0x3D for 128x64, 0x3C for 128x32
#define EXPANDER_ADDRESS 0x3F // PCA9554A I/O expander for the rotary encoder and buttons

extern bool g_sdcard_present;
extern bool g_romdrive_active;
extern uint32_t g_i2c_bus_speed;

enum rotary_direction_t {
    ROTARY_DIR_NONE = 0,
    ROTARY_DIR_CW   = 0x10,
    ROTARY_DIR_CCW  = 0x20
  };

 enum rotatry_state_t {
    ROTARY_TICK_000 = 0,
    ROTARY_LAST_CW_001,
    ROTARY_START_CW_010,
    ROTARY_CONT_CW_011,
    ROTARY_START_CCW_100,
    ROTARY_LAST_CCW_101,
    ROTARY_CONT_CCW_110,
  };

typedef enum
{
    ZULUSCSI_UI_START_SPLASH_VERSION,
    ZULUSCSI_UI_START_SPLASH_SYS_MODE,
    ZULUSCSI_UI_START_INSERT_SD_CARD,
    ZULUSCSI_UI_START_INITIATOR_MSC, // Initiator is in USB MSC mode, the splash screen stays up
    ZULUSCSI_UI_START_DONE
} ZULUSCSI_UI_START;

const uint8_t rotary_transition_lut[7][4] = 
{
  // From ROTARY_TICK_000
  {ROTARY_TICK_000,      ROTARY_START_CW_010,   ROTARY_START_CCW_100,  ROTARY_TICK_000},
  // From ROTARY_LAST_CW_001
  {ROTARY_CONT_CW_011,   ROTARY_TICK_000,       ROTARY_LAST_CW_001,    ROTARY_TICK_000 | ROTARY_DIR_CW},
  // From ROTARY_START_CW_001
  {ROTARY_CONT_CW_011,   ROTARY_START_CW_010,   ROTARY_TICK_000,       ROTARY_TICK_000},
  // From ROTARY_CONT_CW_011
  {ROTARY_CONT_CW_011,   ROTARY_START_CW_010,   ROTARY_LAST_CW_001,    ROTARY_TICK_000},
  // From ROTARY_START_CCW_100
  {ROTARY_CONT_CCW_110,  ROTARY_TICK_000,       ROTARY_START_CCW_100,  ROTARY_TICK_000},
  // From ROTARY_LAST_CCW_101
  {ROTARY_CONT_CCW_110,  ROTARY_LAST_CCW_101,   ROTARY_TICK_000,       ROTARY_TICK_000 | ROTARY_DIR_CCW},
  // from ROTARY_CONT_CCW_110
  {ROTARY_CONT_CCW_110,  ROTARY_LAST_CCW_101,   ROTARY_START_CCW_100,  ROTARY_TICK_000},
};



// Device state tracking
bool g_sdAvailable = false;
bool g_reverseRotary;

static uint8_t g_rotary_state;
bool g_going_cw;
int g_tick_count;
uint8_t g_number_of_ticks;

bool g_shortPressed[TOTAL_CONTROL_BOARD_BUTTONS];
bool g_longPressed[TOTAL_CONTROL_BOARD_BUTTONS];

long g_button3StartTime[TOTAL_CONTROL_BOARD_BUTTONS];
bool g_button3Press[TOTAL_CONTROL_BOARD_BUTTONS];
bool g_waitingForButton3Release[TOTAL_CONTROL_BOARD_BUTTONS];

TwoWire g_wire(i2c1, GPIO_I2C_SDA, GPIO_I2C_SCL);
Adafruit_SSD1306 *g_display;
static uint8_t g_displayHeight = SCREEN_HEIGHT;
DeviceMap *g_devices = nullptr;

#if ZULUSCSI_RESERVED_SRAM_LEN == 0
Adafruit_SSD1306 allocated_g_display(SCREEN_WIDTH, SCREEN_HEIGHT, &g_wire, OLED_RESET);
static DeviceMap static_g_devices[S2S_MAX_TARGETS];
#endif

Screen *g_activeScreen;

int g_previousIndex = SCREEN_ID_NO_PREVIOUS;

SYSTEM_MODE g_systemMode = SYSTEM_NORMAL;

static ZULUSCSI_UI_START g_uiStart = ZULUSCSI_UI_START_SPLASH_VERSION;
static uint32_t g_uiSplashStartTime = 0;

static struct
{
    bool active = false;
    uint32_t startTime = 0;
    uint32_t remainOpenTime = 0;
    SCREEN_TYPE changeScreenTo = SCREEN_NONE;
    int changeDeviceIdTo = SCREEN_ID_UNINITIALIZED;
} g_uiAutoCloseMsgBox;


int g_controls_i2c_addr = EXPANDER_ADDRESS;

// Set from the control board EEPROM at boot, when it has one
static uint8_t g_screenAddress = SCREEN_ADDRESS;
static uint8_t g_eepromDisplayHeight = 0; // 0 when the EEPROM doesn't give a size the screens can draw
static bool g_eepromFlipDisplay = false;
static uint8_t g_disabledInputPins = 0; // expander inputs the EEPROM says aren't used, read as not pressed

bool g_controlBoardEnabled = false;
bool g_displayEnabled = false;
// The I/O expander with the rotary and buttons answered. Only the simple display goes without it,
// otherwise g_controlBoardEnabled is false when it doesn't.
static bool g_controlsPresent = false;

bool hasScreenBeenInitialized = false;
bool hasControlBeenInitialized = false;


/// Helpers

const char *systemModeToString(SYSTEM_MODE systemMode)
{
    switch (systemMode)
    {
        case SYSTEM_NORMAL:
            return "Normal Mode";

        case SYSTEM_INITIATOR:
            return "Initiator Mode";

        default:
            return "Unknown";
    }
}

const char* typeToShortString(S2S_CFG_TYPE type) 
{
    switch (type)
    {
        case S2S_CFG_FIXED:
            return "HD";

        case S2S_CFG_OPTICAL:
            return "CD";

        case S2S_CFG_MO:
            return "MO";

        case S2S_CFG_FLOPPY_14MB:
            return "FD";

        case S2S_CFG_ZIP100:
            return "ZP";

        case S2S_CFG_JAZ2GB:
            return "JZ";

        case S2S_CFG_REMOVABLE:
            return "RE";

        case S2S_CFG_SEQUENTIAL:
            return "TP";

        case S2S_CFG_NETWORK:
            return "NE";

        case S2S_CFG_NOT_SET:
            return "NA";

  default:
        return "Unknown";
  }
}


void printDevices()
{
    logmsg("**** PrintDevices()");
    
    int i;
    for (i = 0; i < S2S_MAX_TARGETS; i++)
    {
        logmsg("SCSI : ", i);
        logmsg(" Active:         ", g_devices[i].Active);
        logmsg(" User Folder:    ", g_devices[i].UserFolder);
        logmsg(" Root:           ", g_devices[i].RootFolder);
        logmsg(" Path:           ", g_devices[i].Path);
        logmsg(" LoadedObject:   ", g_devices[i].LoadedObject);
        logmsg(" Filename:       ", g_devices[i].Filename);
        logmsg(" Type:           ", g_devices[i].DeviceType);
        logmsg(" Size:           ", g_devices[i].Size);
        logmsg(" IsRemovable:    ", g_devices[i].IsRemovable);
        logmsg(" IsRaw:          ", g_devices[i].IsRaw);
        logmsg(" NavObjectType:  ", g_devices[i].NavObjectType);
        logmsg(" CueFilename:    ", g_devices[i].CueFilename);
        logmsg(" CueSize:        ", g_devices[i].CueSize);
        logmsg(" TotalBins:      ", g_devices[i].TotalBins);
    }
}

/**
 * \returns false when init is done, true if still in process
 */
static bool splashScreenPoll()
{
    if (!g_displayEnabled)
        return false;

    if (g_uiStart != ZULUSCSI_UI_START_DONE)
    {
        if (g_uiStart == ZULUSCSI_UI_START_SPLASH_VERSION && (uint32_t)(millis() - g_uiSplashStartTime) > 1500)
        {
            _splashScreen->setBannerText(systemModeToString(g_systemMode));
            changeScreen(SCREEN_SPLASH, SCREEN_ID_NO_PREVIOUS);
            g_uiStart = ZULUSCSI_UI_START_SPLASH_SYS_MODE;
            g_uiSplashStartTime = millis();
        }
        else if (g_uiStart == ZULUSCSI_UI_START_SPLASH_SYS_MODE && (uint32_t)(millis() - g_uiSplashStartTime) > 1000)
        {
            g_uiStart = ZULUSCSI_UI_START_DONE;

            if (!g_controlBoardEnabled)
            {
                changeScreen(SCREEN_NO_CONTROLS_ERROR, SCREEN_ID_NO_PREVIOUS);
                g_activeScreen->tick();
            }
            else if (!g_sdcard_present)
            {
                switch(g_systemMode)
                {
                    case SYSTEM_NORMAL:
                        if (g_romdrive_active)
                        {
                            showDefaultScreen();
                            g_activeScreen->tick();
                        }
                        else
                        {
                            _splashScreen->setBannerText("Insert SD Card");
                            changeScreen(SCREEN_SPLASH, SCREEN_ID_NO_PREVIOUS);
                            g_activeScreen->tick();
                            g_uiStart = ZULUSCSI_UI_START_INSERT_SD_CARD;
                        }
                        break;

                    case SYSTEM_INITIATOR:
                        _splashScreen->setBannerText("Insert SD Card");
                        changeScreen(SCREEN_SPLASH, SCREEN_ID_NO_PREVIOUS);
                        g_activeScreen->tick();
                        break;
                }
            }
            else if(g_systemMode == SYSTEM_NORMAL)
            {
                showDefaultScreen();
                g_activeScreen->tick();
            }

        }
        else if (g_uiStart == ZULUSCSI_UI_START_INSERT_SD_CARD && g_sdcard_present)
        {
            showDefaultScreen();
            g_activeScreen->tick();
            g_uiStart = ZULUSCSI_UI_START_DONE;
        }
        return true;
    }
    return false;
}

void deferredMessageBoxClose(uint32_t open_ms, SCREEN_TYPE screen, int deviceId)
{
    if (open_ms == 0)
        changeScreen(screen, deviceId);
    else
    {
        g_uiAutoCloseMsgBox.active = true;
        g_uiAutoCloseMsgBox.changeScreenTo = screen;
        g_uiAutoCloseMsgBox.changeDeviceIdTo = deviceId;
        g_uiAutoCloseMsgBox.remainOpenTime = open_ms;
        g_uiAutoCloseMsgBox.startTime = millis();
    }
}

/**
 * Check if the message box should be closed
 */
static void pollMessageBoxClose()
{
    if (g_uiAutoCloseMsgBox.active && (uint32_t)(millis() - g_uiAutoCloseMsgBox.startTime) > g_uiAutoCloseMsgBox.remainOpenTime)
    {
        g_uiAutoCloseMsgBox.active = false;
        // A button may have closed the message already, don't pull the user off the screen they went to
        if (g_activeScreen != NULL && g_activeScreen->screenType() == MESSAGE_BOX)
        {
            changeScreen(g_uiAutoCloseMsgBox.changeScreenTo, g_uiAutoCloseMsgBox.changeDeviceIdTo);
        }
    }
}


/**
 * poll various UI timers
 */
static void pollUI()
{
    pollMessageBoxClose();
}

/**
 * Skip changeScreen if splash screen is still visible
 * Otherwise change screen if the same screen isn't already loaded or if force_change is true
 * \param screen screen type to change 
 * \param deviceId the device ID
 * \param force_change don't check if the screen is already loaded
 * \returns true if the splash screen is still on going
 */
static bool deferredChangeScreen(SCREEN_TYPE screen, int deviceId, bool force_change = false)
{
    if (splashScreenPoll())
    {
        return true;
    }
    else if (force_change || g_activeScreen->screenType() != screen || g_activeScreen->getOriginalIndex() != deviceId)
    {
        changeScreen(screen, deviceId);
    }
    return false;
}

/**
 * Stops splash screen and then change screen
 * \param screen screen type to change
 * \param deviceId the device ID
 * \returns true if the screen was changed, false if the screen was already loaded
 */
static void overrideSplashScreenLoad(SCREEN_TYPE screen, int deviceId)
{
    g_uiStart = ZULUSCSI_UI_START_DONE;
    changeScreen(screen, deviceId);
}


bool loadImageDeferred(uint8_t id, const char* next_filename, SCREEN_TYPE returnScreen, int returnIndex)
{
    _messageBox->setReturnScreen(returnScreen);
    _messageBox->setReturnConditionPendingLoadComplete();
        
    if (strlen(next_filename) > (MAX_PATH_LEN - 1))
    {
        _messageBox->setText("-- Warning --", "Filepath", "too long...");
        changeScreen(MESSAGE_BOX, returnIndex);
        return false;
    }
    else
    {
        _messageBox->setText("-- Info --", "Loading", "Image...");
        changeScreen(MESSAGE_BOX, returnIndex);

        setPendingImageLoad(id, next_filename);
        return true;
    }
}


static bool isTypeRemovable(S2S_CFG_TYPE type)
{
  switch (type)
  {
  case S2S_CFG_OPTICAL:
  case S2S_CFG_MO:
  case S2S_CFG_FLOPPY_14MB:
  case S2S_CFG_ZIP100:
  case S2S_CFG_JAZ2GB:
  case S2S_CFG_REMOVABLE:
  case S2S_CFG_SEQUENTIAL:
    return true;
  default:
    return false;
  }
}

bool initControlBoardI2C()
{
  g_wire.beginTransmission(g_controls_i2c_addr);
  uint8_t  res = g_wire.endTransmission();
  return res == 0;
}


uint8_t getValue() 
{
  uint8_t input_byte = 0xFF;

  g_wire.beginTransmission(g_controls_i2c_addr);
  g_wire.write(0);
  g_wire.endTransmission();

  g_wire.requestFrom(g_controls_i2c_addr, 1);
  while(g_wire.available())
  {
    input_byte = g_wire.read();
  }

  // The inputs are active low
  return input_byte | g_disabledInputPins;
}

uint8_t getBrightness()
{
    scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
    return cfg->controlBoardDimDisplay ? 1 : 0x8f;
}

void enableScreen(bool state)
{
    g_display->ssd1306_command(SSD1306_SETCONTRAST);
    uint8_t brightness = getBrightness();
    g_display->ssd1306_command(state ? brightness : 0);
}

// A 7 bit I2C address that isn't reserved
static bool isValidI2CAddress(uint8_t address)
{
    return address >= 0x08 && address <= 0x77;
}

/**
 * Use what a control board EEPROM says: which display the board has, where its display and I/O
 * expander are, and which of the expander's inputs are used, see ControlBoardEEPROM.h. Anything
 * the screens can't use keeps its default. ControlBoardDisplaySize and ControlBoardFlipDisplay
 * in zuluscsi.ini override the EEPROM, see configuredDisplayHeight() and configuredFlipDisplay().
 */
void controlBoardApplyEEPROM(const zulucontrolboard_eeprom_t *config)
{
    g_screenAddress = SCREEN_ADDRESS;
    g_eepromDisplayHeight = 0;
    g_eepromFlipDisplay = false;
    g_controls_i2c_addr = EXPANDER_ADDRESS;
    g_disabledInputPins = 0;

    // [Display]: I2C (1), SSD1306 (1)
    if (config->displayCommunication != 1 || config->displayType != 1)
    {
        logmsg("Control board EEPROM: display communication ", (int)config->displayCommunication,
               " and type ", (int)config->displayType, " aren't supported, only I2C (1) and SSD1306 (1)");
    }
    else
    {
        if (isValidI2CAddress(config->displayAddress))
        {
            g_screenAddress = config->displayAddress;
        }
        else
        {
            logmsg("Control board EEPROM: display address ", config->displayAddress, " isn't valid, using ",
                   (uint8_t)SCREEN_ADDRESS);
        }

        if (config->displayWidth == SCREEN_WIDTH
            && (config->displayHeight == SCREEN_HEIGHT || config->displayHeight == SCREEN_HEIGHT_COMPACT))
        {
            g_eepromDisplayHeight = config->displayHeight;
        }
        else
        {
            logmsg("Control board EEPROM: display size ", (int)config->displayWidth, "x", (int)config->displayHeight,
                   " isn't supported, only ", (int)SCREEN_WIDTH, "x", (int)SCREEN_HEIGHT, " and ",
                   (int)SCREEN_WIDTH, "x", (int)SCREEN_HEIGHT_COMPACT);
        }

        // Settings bit 0: flip the display
        g_eepromFlipDisplay = config->displaySettings.bits.flipDisplay;
        if (g_eepromDisplayHeight != 0)
        {
            logmsg("Control board EEPROM: SSD1306 display at I2C address ", g_screenAddress, ", ",
                   (int)SCREEN_WIDTH, "x", (int)g_eepromDisplayHeight, g_eepromFlipDisplay ? ", flipped" : "");
        }
        else
        {
            logmsg("Control board EEPROM: SSD1306 display at I2C address ", g_screenAddress,
                   g_eepromFlipDisplay ? ", flipped" : "");
        }
    }

    // [Control]: I2C (1)
    if (config->controlCommunication != 1)
    {
        logmsg("Control board EEPROM: control communication ", (int)config->controlCommunication,
               " isn't supported, only I2C (1)");
        return;
    }
    if (isValidI2CAddress(config->controlAddress))
    {
        g_controls_i2c_addr = config->controlAddress;
    }
    else
    {
        logmsg("Control board EEPROM: I/O expander address ", config->controlAddress, " isn't valid, using ",
               (uint8_t)EXPANDER_ADDRESS);
    }

    // Enabled bits: 0 rotary, 1 rotary button, 2 user button (EXP_USER_PIN),
    // 3 eject button (EXP_EJECT_PIN)
    uint16_t enabled = config->controlEnabled;
    if (!(enabled & (1 << 0))) g_disabledInputPins |= (1 << EXP_ROT_A_PIN) | (1 << EXP_ROT_B_PIN);
    if (!(enabled & (1 << 1))) g_disabledInputPins |= (1 << EXP_ROT_PIN);
    if (!(enabled & (1 << 2))) g_disabledInputPins |= (1 << EXP_USER_PIN);
    if (!(enabled & (1 << 3))) g_disabledInputPins |= (1 << EXP_EJECT_PIN);
    logmsg("Control board EEPROM: I/O expander at I2C address ", (uint8_t)g_controls_i2c_addr, ", rotary ",
           (enabled & (1 << 0)) ? "on" : "off", ", rotary button ", (enabled & (1 << 1)) ? "on" : "off",
           ", user button ", (enabled & (1 << 2)) ? "on" : "off", ", eject button ",
           (enabled & (1 << 3)) ? "on" : "off");
}

/**
 * Called at boot, before the display is looked for: a control board with an EEPROM says what
 * it has. Without an EEPROM the defaults stay.
 */
static void readControlBoardEEPROM()
{
    zulucontrolboard_eeprom_t config;
    bool found = controlBoardEEPROMReadConfig(&config);
    if (!found && g_i2c_bus_speed != STANDARD_I2C_CLK_SPEED)
    {
        g_wire.setClock(STANDARD_I2C_CLK_SPEED);
        found = controlBoardEEPROMReadConfig(&config);
        g_wire.setClock(g_i2c_bus_speed);
    }
    if (!found)
    {
        dbgmsg("No control board EEPROM with the magic byte ", (uint8_t)ZULUCONTROLBOARD_EEPROM_MAGIC_BYTE,
               " at I2C address ", (uint8_t)ZULUCONTROLBOARD_EEPROM_ADDRESS);
        return;
    }
    logmsg("Control board EEPROM version ", (int)config.version, " found");
    controlBoardApplyEEPROM(&config);
}

bool initScreenHardware()
{
    // Setting the drive strength seems to help the I2C bus with the Pico W controller and the controller OLED display
    // to communicate and handshake properly
    gpio_set_drive_strength(GPIO_I2C_SCL, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_drive_strength(GPIO_I2C_SDA, GPIO_DRIVE_STRENGTH_12MA);

    g_wire.begin();

    if (g_i2c_bus_speed != STANDARD_I2C_CLK_SPEED)
    {
        g_i2c_bus_speed = FAST_I2C_CLK_SPEED;
    }
    g_wire.setClock(g_i2c_bus_speed);

    readControlBoardEEPROM();

    dbgmsg("Checking for I2C Display");

    uint32_t test_i2c_bus_speed = g_i2c_bus_speed;
    while (true)
    {
        g_wire.beginTransmission(g_screenAddress);
        if (g_wire.endTransmission() != 0)
        {
            if (test_i2c_bus_speed == STANDARD_I2C_CLK_SPEED)
            {
                dbgmsg("Could not find Display on I2C bus");
                g_wire.end();
                return false;
            }
            else
            {
                // attempt standard speed
                test_i2c_bus_speed = STANDARD_I2C_CLK_SPEED;
            }
        }
        else
            break;
    }
    // The size from the control board EEPROM, or 128x64 until the settings are read
    g_displayHeight = g_eepromDisplayHeight != 0 ? g_eepromDisplayHeight : SCREEN_HEIGHT;
#if ZULUSCSI_RESERVED_SRAM_LEN > 0
    uint8_t *object_addr = reserve_buffer_align(sizeof(Adafruit_SSD1306), 4);
    g_display = new (object_addr) Adafruit_SSD1306(SCREEN_WIDTH, g_displayHeight, &g_wire, OLED_RESET);
#else
    g_display = &allocated_g_display;
    if (g_displayHeight != SCREEN_HEIGHT)
    {
        g_display->~Adafruit_SSD1306();
        new (g_display) Adafruit_SSD1306(SCREEN_WIDTH, g_displayHeight, &g_wire, OLED_RESET);
    }
#endif


    // SSD1306_SWITCHCAPVCC = generate display voltage from 3.3V internally
    if(!g_display->begin(SSD1306_SWITCHCAPVCC, g_screenAddress))
    {
        logmsg("Failed to initialize Display. Disabling Control Board functionality");

        // Disable Control board as it couldn't be initalized
        g_controlBoardEnabled = false;

        return false;
    }

    if (g_i2c_bus_speed != test_i2c_bus_speed && test_i2c_bus_speed == STANDARD_I2C_CLK_SPEED)
        logmsg("I2C successfully fell back to normal bus speed (100kHz)");
    g_i2c_bus_speed = test_i2c_bus_speed;

    g_displayEnabled = true;
    g_i2c_claimed = true;
        // Clear the buffer
    g_display->clearDisplay();
    g_display->display();

    return true;
}

// Display height in pixels the screens are drawn at: from the ControlBoardDisplaySize setting
// when it is in the .ini file, otherwise from the control board EEPROM, otherwise 128x64
static uint8_t configuredDisplayHeight()
{
    scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
    if (!cfg->controlBoardDisplaySizeSet && g_eepromDisplayHeight != 0)
    {
        return g_eepromDisplayHeight;
    }
    return cfg->controlBoardDisplaySize == CONTROL_BOARD_DISPLAY_128X64 ? SCREEN_HEIGHT : SCREEN_HEIGHT_COMPACT;
}

// Whether the display is turned around: from the ControlBoardFlipDisplay setting when it is in
// the .ini file, otherwise from the control board EEPROM's display settings bit 0
static bool configuredFlipDisplay()
{
    scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
    bool flip = cfg->controlBoardFlipDisplaySet ? cfg->controlBoardFlipDisplay : g_eepromFlipDisplay;
#if defined(ZULUSCSI_BLASTER)
    flip = flip || !gpio_get(GPIO_INT);
#endif
    return flip;
}

// ControlBoardDisplaySize = 128x32on64: the 128x32 screens in the middle of a 128x64 panel
static bool compactOnTallPanel()
{
    return g_scsi_settings.getSystem()->controlBoardDisplaySize == CONTROL_BOARD_DISPLAY_128X32_ON_64;
}

/**
 * For 128x32on64 the display object is 128x32, and begin() sets the SSD1306 up for a 32 row panel.
 * Set it back to 64 rows, and start the picture on the panel 16 rows of memory before the 32 the
 * screens draw, which puts them in the middle. The start line works on the panel's memory, so
 * it puts them in the middle whichever way the module is wired. The other 32 rows of memory,
 * which display() never writes, are cleared.
 */
static void centerCompactOnTallPanel()
{
    if (!compactOnTallPanel())
    {
        return;
    }

    const uint8_t margin = (SCREEN_HEIGHT - SCREEN_HEIGHT_COMPACT) / 2;
    g_display->ssd1306_command(SSD1306_SETMULTIPLEX);
    g_display->ssd1306_command(SCREEN_HEIGHT - 1);
    g_display->ssd1306_command(SSD1306_SETCOMPINS);
    g_display->ssd1306_command(0x12); // as begin() sets for a 128x64 panel
    g_display->ssd1306_command(SSD1306_SETSTARTLINE | (SCREEN_HEIGHT - margin));

    // Pages 4 to 7, after the 32 rows display() writes
    g_display->ssd1306_command(SSD1306_PAGEADDR);
    g_display->ssd1306_command(SCREEN_HEIGHT_COMPACT / 8);
    g_display->ssd1306_command(SCREEN_HEIGHT / 8 - 1);
    g_display->ssd1306_command(SSD1306_COLUMNADDR);
    g_display->ssd1306_command(0);
    g_display->ssd1306_command(SCREEN_WIDTH - 1);
    int remaining = SCREEN_WIDTH * (SCREEN_HEIGHT - SCREEN_HEIGHT_COMPACT) / 8;
    while (remaining > 0)
    {
        int count = remaining < 16 ? remaining : 16;
        g_wire.beginTransmission(g_screenAddress);
        g_wire.write((uint8_t)0x40); // data follows
        for (int i = 0; i < count; i++)
        {
            g_wire.write((uint8_t)0);
        }
        g_wire.endTransmission();
        remaining -= count;
    }
}

/**
 * The display is started as 128x64 before the settings are read from the SD card.
 * When a different size is configured, rebuild the display object in place, so the screens
 * keep a valid pointer to it, and send the new panel geometry to the SSD1306.
 * \returns false if the display could not be restarted
 */
static bool applyDisplaySize()
{
    uint8_t height = configuredDisplayHeight();
    if (height == g_displayHeight)
    {
        // A 128x32 display from the EEPROM with ControlBoardDisplaySize = 128x32on64
        centerCompactOnTallPanel();
        return true;
    }

    g_display->~Adafruit_SSD1306();
    new (g_display) Adafruit_SSD1306(SCREEN_WIDTH, height, &g_wire, OLED_RESET);

    // The I2C bus is already running, don't let the library begin it again
    if (!g_display->begin(SSD1306_SWITCHCAPVCC, g_screenAddress, true, false))
    {
        logmsg("Failed to initialize ", (int)SCREEN_WIDTH, "x", (int)height, " Display. Disabling Control Board functionality");
        g_displayEnabled = false;
        g_controlBoardEnabled = false;
        return false;
    }
    g_displayHeight = height;
    centerCompactOnTallPanel();

    g_display->clearDisplay();
    g_display->display();

    if (compactOnTallPanel())
    {
        logmsg("Control Board display size set to ", (int)SCREEN_WIDTH, "x", (int)height, " in the middle of a ",
               (int)SCREEN_WIDTH, "x", (int)SCREEN_HEIGHT, " display");
    }
    else
    {
        logmsg("Control Board display size set to ", (int)SCREEN_WIDTH, "x", (int)height);
    }
    return true;
}

/**
 * Long press of the rotary button: send the init sequence to the SSD1306 again and redraw
 * the active screen, recovering a display left garbled by a glitch on the I2C bus
 */
static void resetDisplay()
{
    g_display->begin(SSD1306_SWITCHCAPVCC, g_screenAddress, false, false);
    centerCompactOnTallPanel();
    enableScreen(true);
    if (g_activeScreen != NULL)
    {
        g_activeScreen->forceDraw();
    }
}

static bool g_logoShown = false; // ControlBoardEEPROMProgramming: the display shows the logo

// Size 1 text, centred between x = left and the right edge
static void drawCenteredText(const char *text, int left, int y)
{
    int x = left + (SCREEN_WIDTH - left - (int)strlen(text) * 6) / 2;
    g_display->setCursor(x < left ? left : x, y);
    g_display->print(text);
}

/**
 * ControlBoardEEPROMProgramming: the ZuluSCSI logo and up to two lines of text, which go next
 * to it on a 128x32 display, as on the compact splash screen, and under it on a 128x64 display
 */
static void drawLogoScreen(const char *line1, const char *line2)
{
    g_display->clearDisplay();
    g_display->setTextSize(1);
    g_display->setTextColor(SSD1306_WHITE);
    g_display->setTextWrap(false);
    if (g_displayHeight <= SCREEN_HEIGHT_COMPACT)
    {
        // The logo's right most pixel is at x = 62
        g_display->drawBitmap(0, 1, icon_zuluscsi_mini, 64, 31, WHITE);
        if (line2[0] == '\0')
        {
            drawCenteredText(line1, 63, 12);
        }
        else
        {
            drawCenteredText(line1, 63, 7);
            drawCenteredText(line2, 63, 17);
        }
    }
    else
    {
        g_display->drawBitmap(6, 0, icon_zuluscsi, 115, 56, WHITE);
        char text[40];
        snprintf(text, sizeof(text), "%s%s%s", line1, line2[0] != '\0' ? " " : "", line2);
        drawCenteredText(text, 0, 56);
    }
    g_display->display();
}

/**
 * ControlBoardEEPROMProgramming: start the display of a control board that was just connected,
 * as controlBoardApplyEEPROM() set it up, and show the ZuluSCSI logo on it.
 * \returns false if the display isn't answering
 */
bool controlBoardShowLogo()
{
    g_logoShown = false;
    g_rotary_state = ROTARY_TICK_000; // a new board, see controlBoardRotaryStep()

    g_wire.beginTransmission(g_screenAddress);
    if (g_wire.endTransmission() != 0)
    {
        logmsg("Control board display at I2C address ", g_screenAddress, " isn't answering");
        return false;
    }

    uint8_t height = configuredDisplayHeight();
#if ZULUSCSI_RESERVED_SRAM_LEN > 0
    if (g_display == nullptr)
    {
        // There was no display at boot
        uint8_t *object_addr = reserve_buffer_align(sizeof(Adafruit_SSD1306), 4);
        g_display = new (object_addr) Adafruit_SSD1306(SCREEN_WIDTH, height, &g_wire, OLED_RESET);
    }
#else
    g_display = &allocated_g_display;
#endif
    // Built again for every board, the display it was built for may have been a different size
    g_display->~Adafruit_SSD1306();
    new (g_display) Adafruit_SSD1306(SCREEN_WIDTH, height, &g_wire, OLED_RESET);

    // The I2C bus is already running, don't let the library begin it again
    if (!g_display->begin(SSD1306_SWITCHCAPVCC, g_screenAddress, true, false))
    {
        logmsg("Failed to initialize the ", (int)SCREEN_WIDTH, "x", (int)height, " control board display");
        return false;
    }
    g_displayHeight = height;
    centerCompactOnTallPanel();
    bool flip = configuredFlipDisplay();
    g_display->setRotation(flip ? 2 : 0);
    enableScreen(true);

    drawLogoScreen("EEPROM OK", "");
    g_logoShown = true;

    logmsg("Control board display at I2C address ", g_screenAddress, " shows the ZuluSCSI logo, ",
           (int)SCREEN_WIDTH, "x", (int)height, compactOnTallPanel() ? " in the middle of 128x64" : "",
           flip ? ", flipped" : "");
    return true;
}

/**
 * ControlBoardEEPROMProgramming: change the text next to or under the logo, after
 * controlBoardShowLogo() has shown it
 */
void controlBoardShowText(const char *line1, const char *line2)
{
    if (g_logoShown)
    {
        drawLogoScreen(line1, line2);
    }
}

/**
 * ControlBoardEEPROMProgramming: follow the rotary encoder through its inputs, as the screens do
 * \returns 1 or -1 when it has turned a detent, 0 otherwise
 */
int controlBoardRotaryStep(uint8_t inputs)
{
    uint8_t chan_a = 1 & (inputs >> EXP_ROT_A_PIN);
    uint8_t chan_b = 1 & (inputs >> EXP_ROT_B_PIN);
    g_rotary_state = rotary_transition_lut[g_rotary_state & 0x0F][chan_b << 1 | chan_a];
    switch (g_rotary_state & 0x30)
    {
        case ROTARY_DIR_CW:  return 1;
        case ROTARY_DIR_CCW: return -1;
        default:             return 0;
    }
}

/**
 * Read the I/O expander's inputs as they are, including the ones the EEPROM says aren't used.
 * They are active low.
 * \returns false if the expander isn't answering
 */
bool controlBoardReadInputs(uint8_t *inputs)
{
    g_wire.beginTransmission(g_controls_i2c_addr);
    g_wire.write((uint8_t)0); // input port register
    if (g_wire.endTransmission() != 0 || g_wire.requestFrom(g_controls_i2c_addr, 1) != 1)
    {
        return false;
    }
    *inputs = g_wire.read();
    return true;
}

bool initControlBoardHardware()
{
    // System clock may have changed
    g_wire.end();

    if (STANDARD_I2C_CLK_SPEED != g_i2c_bus_speed)
    {
        g_i2c_bus_speed = FAST_I2C_CLK_SPEED;
        g_wire.setClock(g_i2c_bus_speed);
    }
    uint32_t test_i2c_bus_speed = g_i2c_bus_speed;
    g_wire.setClock(test_i2c_bus_speed);
    g_wire.begin();

    // Must happen before setting the rotation and text wrap, rebuilding the display resets them
    if (!applyDisplaySize())
    {
        return false;
    }

    initScreens();

    scsi_system_settings_t *cfg = g_scsi_settings.getSystem();

    g_display->setTextWrap(false);
    if (configuredFlipDisplay())
    {
        g_display->setRotation(2);
    }

    // Not reversed by default, which sets the direction the lists, menus, settings, device map,
    // Info action bar and details pages move. ControlBoardReverseRotary turns them all around.
    g_reverseRotary = cfg->controlBoardReverseRotary;

    enableScreen(true);
    g_controlBoardEnabled = initControlBoardI2C();
    if (!g_controlBoardEnabled && test_i2c_bus_speed != STANDARD_I2C_CLK_SPEED)
    {
        test_i2c_bus_speed = STANDARD_I2C_CLK_SPEED;
        g_wire.setClock(test_i2c_bus_speed);
        g_controlBoardEnabled = initControlBoardI2C();
    }

    if (g_controlBoardEnabled)
    {
        if (test_i2c_bus_speed == STANDARD_I2C_CLK_SPEED && g_i2c_bus_speed != test_i2c_bus_speed)
            logmsg("I2C successfully fell back to normal bus speed (100kHz)");
        g_i2c_bus_speed = test_i2c_bus_speed;
    }
    g_controlsPresent = g_controlBoardEnabled;

    // The simple display can show the loaded image without the rotary and buttons
    if (!g_controlBoardEnabled && isSimpleDisplay())
    {
        g_wire.setClock(g_i2c_bus_speed);
        g_controlBoardEnabled = true;
        logmsg("Control board I/O expander not found, the simple display is shown without the rotary and buttons");
    }
    return true;
}



void checkButton(uint8_t input_byte, int index)
{
    long mcs = millis();
    
    uint8_t mask = 0;
    switch(index)
    {
        case 0:
            mask = EXP_USER_PIN;
            break;

        case 1:
            mask = EXP_EJECT_PIN;
            break;

        case 2:
            mask = EXP_ROT_PIN;
            break;

    }

    bool value = !((1 << mask) & input_byte) != 0;

    // check button
    if (!g_button3Press[index])
    {
        if (value == true)
        { 
            g_button3Press[index] = true;
            g_waitingForButton3Release[index] = true;
            g_button3StartTime[index] = mcs;
        }
    }
    else
    {
        if (mcs - g_button3StartTime[index] > 100)
        {
            if (g_waitingForButton3Release[index])
            {
                if (value == false)
                {      
                    g_waitingForButton3Release[index] = false; 
                    g_button3Press[index] = false;
                                 
                    if (mcs - g_button3StartTime[index] > 1000)
                    {
                        g_longPressed[index] = true;
                    }
                    else
                    {
                        g_shortPressed[index] = true;
                    }
                }
            }
        }
    }
}

void processButtons(uint8_t input_byte)
{
    int i;
    for (i=0;i<TOTAL_CONTROL_BOARD_BUTTONS;i++)
    {
        g_shortPressed[i] = false;
        g_longPressed[i] = false;

        checkButton(input_byte, i);
    }
}

bool initiatorInitialized = false;

void startInitiator(uint8_t initiatorId)
{
    if (!initiatorInitialized)
    {
        initiatorInitialized = true;

        int i;
        for (i=0;i<S2S_MAX_TARGETS;i++)
        {
            DeviceMap *deviceMap = &g_devices[i];
            deviceMap->InitiatorDriveStatus = i == initiatorId ? INITIATOR_DRIVE_HOST : INITIATOR_DRIVE_UNKNOWN;
        }
    }
    deferredChangeScreen(SCREEN_INITIATOR_MAIN, SCREEN_ID_NO_PREVIOUS);
}

void initUIDisplay()
{
    static bool initDisplayRun = false;
    if (initDisplayRun)
        return;
    else
        initDisplayRun = true;

    if (g_scsi_initiator)
    {
      g_systemMode = SYSTEM_INITIATOR;  
    }
    
    hasScreenBeenInitialized = initScreenHardware();
}

// This clear the list of devices, used at startup and on card removal
void initDevices()
{
#if ZULUSCSI_RESERVED_SRAM_LEN > 0
    if (g_devices == nullptr)
    {
        g_devices = (DeviceMap*) reserve_buffer_align(sizeof(DeviceMap) * S2S_MAX_TARGETS, 4);
    }
#else
    g_devices = static_g_devices;
#endif

    int i;
    for (i = 0; i < S2S_MAX_TARGETS; i++)
    {
        g_devices[i].Active = false;
        g_devices[i].UserFolder = false;
        g_devices[i].CueSize = 0;
        g_devices[i].TotalBins = 0;
        g_devices[i].NavObjectType = NAV_OBJECT_NONE;
        strcpy(g_devices[i].RootFolder, "");
        strcpy(g_devices[i].LoadedObject, "");
        strcpy(g_devices[i].CueFilename, "");
        strcpy(g_devices[i].Path, g_devices[i].RootFolder);

        g_devices[i].DeviceType = S2S_CFG_NOT_SET;
        strcpy(g_devices[i].Filename, "");
        g_devices[i].Size = 0;
        g_devices[i].IsRemovable = false;
        g_devices[i].IsRaw = false;

        // UI Runtime
        g_devices[i].BrowseScreenType = SCREEN_BROWSETYPE_FOLDERS;
    }
}

void initUIPostSDInit(bool sd_card_present)
{
#if  defined(ZULUSCSI_MCU_RP20XX) && defined(ENABLE_AUDIO_OUTPUT_SPDIF)
    // CD Audio uses the I2C pins in this case, do not attempt to init the UI
    if(g_scsi_settings.getSystem()->enableCDAudio)
    {
        return;
    }
#endif
    if (!hasScreenBeenInitialized || hasControlBeenInitialized)
    {
        return;
    }
    hasControlBeenInitialized = true;
    if (initControlBoardHardware())
    {
        g_tick_count = 0;
        g_going_cw = true;
        g_number_of_ticks = 1;
        g_rotary_state = ROTARY_TICK_000; 

        int i;
        for (i=0;i<TOTAL_CONTROL_BOARD_BUTTONS;i++)
        {
            g_button3StartTime[i] = -1;
            g_button3Press[i] = false;
            g_waitingForButton3Release[i] = false;

            g_shortPressed[i] = false;
            g_longPressed[i] = false;
        }

        _splashScreen->setBannerText(g_log_short_firmwareversion);
        changeScreen(SCREEN_SPLASH, SCREEN_ID_NO_PREVIOUS);
        g_activeScreen->tick();
        g_uiStart = ZULUSCSI_UI_START_SPLASH_VERSION;
        g_uiSplashStartTime = millis();
    }

    logmsg("Control Board is ", g_controlBoardEnabled ? "Enabled" : "Disabled");
}

void updateRotary(int dir)
{
    if (g_reverseRotary)
    {
        dir = -dir; // inverter with my encoder
    }

    if (g_activeScreen != NULL)
    {
        if (dir != 0)
        {
            g_userInputDetected = true;
        }
        if (!g_screenSaverActive)
        {
            g_activeScreen->rotaryChange(dir);
        }
    }
}


int g_fileCount;

void scanFileCallback(int count, const char *file, const char *path, u_int64_t size, NAV_OBJECT_TYPE type, const char *cueFile)
{
    g_fileCount = count;
}

void scanForNestedFolders()
{
    _messageBox->setText("-- Busy --", "Scanning", "Files...");
    changeScreen(MESSAGE_BOX, -1);
    _messageBox->tick(); // During boot, there is no loop, so manually trigger the tick, to draw the screen

    int i;
    for (i = 0; i < S2S_MAX_TARGETS; i++)
    {
        DeviceMap *deviceMap = &g_devices[i];

        deviceMap->BrowseScreenType = SCREEN_BROWSETYPE_FOLDERS;
        deviceMap->TotalFlatFiles = 0;

        switch(deviceMap->BrowseMethod)
        {
            case BROWSE_METHOD_NOT_BROWSABLE:
                break;

            case BROWSE_METHOD_IMDDIR:
            {
                bool hasDirs = false;
                SDNavScanFilesRecursive.ScanFilesRecursive(deviceMap->RootFolder, hasDirs, scanFileCallback); 
                deviceMap->HasDirs = hasDirs;
                deviceMap->TotalFlatFiles = g_fileCount+1;

                if (!deviceMap->HasDirs)
                {
                    // default to flat browser if no sub folders
                    deviceMap->BrowseScreenType = SCREEN_BROWSETYPE_FLAT;
                }

                break;
            }
            case BROWSE_METHOD_IMGX:
                // No caching needed
                break;

            case BROWSE_METHOD_USE_PREFIX:
                // Assumption: file will be in the root folder (Dir and Dir(0..9) appear broken)
                // TODO - not implemented yet but is it needed? would seem like a low number of images for this style?
                break;
        }
    }
}

/////// THIS IS WHERE WE CAN INIT, THE DEVICE LIST IS VALID HERE
// Called on sd remove and Device Changes
void stateChange()
{
    if (!g_displayEnabled)
    {
        return;
    }
    g_userInputDetected = true;  // Something changed, so assume the user did interact

    sendSDCardStateChangedToScreens(g_sdAvailable);

    if (g_sdAvailable)
    {
        scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
        g_cacheActive = cfg->controlBoardCache;

        if (g_cacheActive)
        {
            buildCache();
        }
        else
        {
            clearCacheData();

            scanForNestedFolders();
        }

        enableScreen(true); // In case there was a brightness level change
    }

    static bool lastSdAvailable = g_sdAvailable;
    bool sdChanged = lastSdAvailable != g_sdAvailable;
    lastSdAvailable = g_sdAvailable;

    if (g_uiStart != ZULUSCSI_UI_START_DONE)
        return;

    switch(g_systemMode)
    {
        case SYSTEM_NORMAL:
            if (!g_controlBoardEnabled)
            {
                changeScreen(SCREEN_NO_CONTROLS_ERROR, SCREEN_ID_NO_PREVIOUS);
            }
            else if (sdChanged)
            {
                // The device list was rebuilt, so say why before going back to the default screen
                SCREEN_TYPE screen;
                int id;
                defaultScreen(&screen, &id);
                showMessage("-- Info --", "SD Card", g_sdAvailable ? "Inserted" : "Removed", screen, id, 1000);
            }
            else
            {
                showDefaultScreen();
            }
            g_activeScreen->tick();
            break;
            
        case SYSTEM_INITIATOR:
            // Without a card the initiator either waits for the next one (chunked imaging) or
            // enters USB MSC mode, which replaces this banner. With a card, scanning sets the screen.
            if (!g_sdAvailable)
            {
                _splashScreen->setBannerText("Insert SD Card");
                changeScreen(SCREEN_SPLASH, SCREEN_ID_NO_PREVIOUS);
                g_activeScreen->tick();
            }
            break;
    }
}

void processRotaryEncoder(uint8_t input_byte)
{
    // Rotary
    uint8_t chan_a = 1 & (input_byte >> EXP_ROT_A_PIN);
    uint8_t chan_b = 1 & (input_byte >> EXP_ROT_B_PIN);
    uint8_t rotaryInputState =  chan_b << 1 | chan_a;
    g_rotary_state = rotary_transition_lut[g_rotary_state & 0x0F][rotaryInputState];
    rotary_direction_t rotaryDirection = (rotary_direction_t) (g_rotary_state & 0x30);

    if (g_going_cw) 
    {
        if (rotaryDirection == ROTARY_DIR_CW) 
        {
            if (g_tick_count < g_number_of_ticks - 1) 
            {
                g_tick_count++;
            }    
            else 
            {
                updateRotary(-1);
                g_tick_count = 0;
            }
        } 
        else if (rotaryDirection == ROTARY_DIR_CCW) 
        {
            g_tick_count = 1;
            if (g_tick_count > g_number_of_ticks - 1) 
            {
                updateRotary(1);
            }
            g_going_cw = false;
        }
    } 
    else
    {
        if (rotaryDirection == ROTARY_DIR_CCW) 
        {
            if (g_tick_count < g_number_of_ticks - 1) 
            {
                g_tick_count++;
            }
            else 
            {
                updateRotary(1);
                g_tick_count = 0;
            }
        } 
        else if (rotaryDirection == ROTARY_DIR_CW) 
        {
            g_tick_count = 1;
            if (g_tick_count > g_number_of_ticks - 1) 
            {
                updateRotary(-1);
            }
            g_going_cw = true;
        }
    }
}

// When this is called, the device list is complete, either on startup or on a card swap
void devicesUpdated()
{
    if (!g_displayEnabled)
    {
        return;
    }

    stateChange();
}



void safeCopyString(const char *src, char *dst, uint8_t size)
{
    int i, co = 0;;
    bool zeros = true;
    for (i=0;i<size;i++)
    {

        bool skip = false;
        if (zeros)
        {
            if (src[i] == 32)
            {
                skip = true;
            }
            else
            {
                zeros = false;
            }
        }
        if (!skip)
        {
            dst[co++] = src[i];
        }
    }
    dst[co] =0;

    for (i=co;i>=0;i--)
    {
        if (dst[i] == 0 || dst[i] == 32)
        {
            dst[i] = 0;
        }
        else
        {
            break;
        }
    }
}


// This is the 2nd pass of setting device info (Active/UserFolder/RootFolder will already be set from 1st pass)
void patchDevice(uint8_t target_idx)
{
    image_config_t &img = g_DiskImages[target_idx];

    DeviceMap &map = g_devices[target_idx];

    strcpy(map.CueFilename, "");
    map.CueSize = 0;
    map.TotalBins = 0;

    strcpy(map.Filename, img.current_image);
    map.Size = img.file.size();
    map.IsRaw = img.file.isRaw();
    map.IsRom = img.file.isRom();
    map.IsWritable =  img.file.isWritable();
    
    map.Active = img.file.isOpen();
    map.BrowseMethod = BROWSE_METHOD_NOT_BROWSABLE;

    const S2S_TargetCfg* cfg = s2s_getConfigByIndex(target_idx);
    if (map.Active)
    {
        // 1. A bincue will have set this via binCueInUse(), for all others set it to the filename
        if (strcmp(map.LoadedObject, "") == 0)
        {
            strcpy(map.LoadedObject, map.Filename);
        }
                    
        // 2.  bincue will have set this via binCueInUse(), for all others default to a normal file
        switch(map.NavObjectType)
        {
            case NAV_OBJECT_NONE:
            case NAV_OBJECT_FILE:
            case NAV_OBJECT_CUE_SIMPLE:
            {
                map.NavObjectType = NAV_OBJECT_FILE;

                // check if it's simple bincue
                char tmp[MAX_FILE_PATH];
                strcpy(tmp, map.Path);
                strcat(tmp, "/");
                if ( (strlen(tmp) + strlen(map.LoadedObject)+  2) < MAX_FILE_PATH)
                {
                    strcat(tmp, map.LoadedObject);
                }
                else
                {
                    logmsg("Error. Path too long. Trying to join '", tmp, "' with '", map.LoadedObject, '"');
                }
                bool isSimpleCue = isFileABinFileWithACueFile(tmp,map.CueFilename, map.CueSize, map.TotalBins);
                if (isSimpleCue)
                {
                    map.NavObjectType = NAV_OBJECT_CUE_SIMPLE;
                }
                break;

            }
            case NAV_OBJECT_CUE:
            {
                char tmp[MAX_FILE_PATH];
                strcpy(tmp, map.Path);
                strcat(tmp, "/");
                if ( (strlen(tmp) + strlen(map.LoadedObject)+  2) < MAX_FILE_PATH)
                {
                    strcat(tmp, map.LoadedObject);
                }
                else
                {
                    logmsg("Error. Path too long. Trying to join '", tmp, "' with '", map.LoadedObject, '"');
                }

                isFolderACueBinSet(tmp, map.CueFilename, map.CueSize, map.Size, map.TotalBins);
            }
        }
        
        map.DeviceType = (S2S_CFG_TYPE)cfg->deviceType;
        map.IsRemovable = isTypeRemovable((S2S_CFG_TYPE)cfg->deviceType);

        map.LBA = img.get_capacity_lba();
        map.BytesPerSector = cfg->bytesPerSector;
        map.SectorsPerTrack = cfg->sectorsPerTrack;
        map.HeadsPerCylinder = cfg->headsPerCylinder;

        map.Quirks = cfg->quirks;
        safeCopyString(cfg->vendor, map.Vendor, 8);
        safeCopyString(cfg->prodId, map.ProdId, 16);
        safeCopyString(cfg->revision, map.Revision, 4);
        safeCopyString(cfg->serial, map.Serial, 20);

        if (!map.IsRom && !map.IsRaw)
        {
            if (img.has_image_directory)
            {
                if (map.IsRemovable)
                {
                    map.BrowseMethod = BROWSE_METHOD_IMDDIR;
                }
            }
            else if (img.use_prefix)
            {
                if (map.IsRemovable)
                {
                    map.BrowseMethod = BROWSE_METHOD_USE_PREFIX;
                }
            }
            else
            {
                map.BrowseMethod = BROWSE_METHOD_IMGX;
            
                // MaxImgX
                char filename[MAX_PATH_LEN];
                char section[SCSI_INI_SECTION_SIZE];
                scsiGetIniSection(target_idx, section, sizeof(section));
                int j;
                for (j=0;j<=IMAGE_INDEX_MAX;j++)
                {
                    scsiDiskReadImgX(section, j, filename, MAX_PATH_LEN);
                    if (filename[0] == '\0')
                    {
                        break;
                    }
                }
                map.MaxImgX = j;
            }
        }
    }
    else
    {
        map.DeviceType = S2S_CFG_NOT_SET;
        map.IsRemovable = false;
    }

    /*
    // ASSUMPTION: isOpen() is a good indictor of if a SCSI ID is active

    logmsg("*** g_DiskImages: ", target_idx);

    logmsg("   ejectButton: ", img.ejectButton);
    logmsg("   ejected: ", img.ejected);
    logmsg("   cdrom_events: ", img.cdrom_events);
    logmsg("   reinsert_on_inquiry: ", img.reinsert_on_inquiry);
    logmsg("   reinsert_after_eject: ", img.reinsert_after_eject);
    logmsg("   use_prefix: ", img.use_prefix);
    logmsg("   current_image: ", img.current_image);
    logmsg("   name_from_image: ", img.name_from_image);
    logmsg("   get_capacity_lba(): ", img.get_capacity_lba());
    
    logmsg("   file info: ");
    logmsg("      isOpen() ", img.file.isOpen());
    logmsg("      isWritable() ", img.file.isWritable());
    logmsg("      isRaw() ", img.file.isRaw());
    logmsg("      size() ", img.file.size());

    
    if (cfg->scsiId & S2S_CFG_TARGET_ENABLED)
    {
        logmsg("  ***** IS ENABLED!");
    }
    if (cfg && (cfg->scsiId & S2S_CFG_TARGET_ENABLED))
    {
        int capacity_kB = ((uint64_t)cfg->scsiSectors * cfg->bytesPerSector) / 1024;

        if (cfg->deviceType == S2S_CFG_NETWORK)
        {
            logmsg("SCSI ID: ", (int)(cfg->scsiId & 7),
                ", Type: ", typeToShortString((S2S_CFG_TYPE)cfg->deviceType),
                ", Quirks: ", (int)cfg->quirks);
        }
        else
        {
            logmsg("SCSI ID: ", (int)(cfg->scsiId & S2S_CFG_TARGET_ID_BITS),
                ", BlockSize: ", (int)cfg->bytesPerSector,
                ", Type: ", typeToShortString((S2S_CFG_TYPE)cfg->deviceType),
                ", Quirks: ", (int)cfg->quirks,
                ", Size: ", capacity_kB, "kB",
                isTypeRemovable((S2S_CFG_TYPE)cfg->deviceType) ? ", Removable" : ""
                );
        }
    }
    */
}

void patchDevices()
{
    for (uint8_t i = 0; i < S2S_MAX_TARGETS; i++)
    {
        patchDevice(i);
    }
}

// This is called when a new image is loaded and sets all needed fields in the DeveMap
// Note: technically 'fullPath' is redundant, but it's always availale, so save recomputing it here
void UpdateDeviceInfo(int target_idx, const char *fullPath, const char *path, const char *file, NAV_OBJECT_TYPE navObjectType)
{
    if (!g_controlBoardEnabled)
    {
        return;
    }

    DeviceMap &map = g_devices[target_idx];

    map.NavObjectType  = navObjectType;

    strcpy(map.LoadedObject, file);
    strcpy(map.Filename, file);
    strcpy(map.Path, path);
}

//////////////////////////////////////
// Externs called by original ZULU code
//////////////////////////////////////

// When Zulu is determing if drives are folder based, once it works it out, it calls this
// This is used as the 1st pass on setting device info
extern "C" void setRootFolder(int target_idx, bool userSet, const char *path)
{
    if (!g_controlBoardEnabled)
    {
        return;
    }

    DeviceMap &map = g_devices[target_idx];
    map.Active = true;
    map.UserFolder = userSet;
    strcpy(map.RootFolder, path);
    strcpy(map.Path, path); // Default Cwd to the root
}

extern "C" void setFolder(int target_idx, const char *path)
{
    if (!g_controlBoardEnabled)
    {
        return;
    }

    DeviceMap &map = g_devices[target_idx];
    strcpy(map.Path, path); // Default Cwd to the root
}

void splitPath(const char *full, char *path, char *file)
{
    const char *lastSlash = strrchr(full, '/');
    if (!lastSlash)
    {
        strcpy(path, full);
        strcpy(file, "");
    }
    else
    {
        int len = lastSlash - full;
        strncpy(path, full, len);
        path[len] = 0;

        strcpy(file, lastSlash+1);
    }
}

extern "C" void binCueInUse(int target_idx, const char *foldername) 
{
    DeviceMap &map = g_devices[target_idx];
    map.NavObjectType = NAV_OBJECT_CUE;

    char path[MAX_FILE_PATH];
    char file[MAX_FILE_PATH];

    splitPath(foldername, path, file);

    strcpy(map.Path, path); 
    strcpy(map.LoadedObject, file);
}

// When a card is removed or inserted. If it's removed then clear the device list
extern "C" void sdCardStateChanged(bool sdAvailable, bool romdrivePresent)
{

    g_sdAvailable = sdAvailable;

    initDevices();


    if (!sdAvailable || romdrivePresent) // blank the device map
    {
        patchDevices();
        stateChange();
    }
}


// On startup on when a card has finished been reinserted, this is call. Used to call 2nd pass of device setup
extern "C" void scsiReinitComplete()
{
    if (!g_displayEnabled)
    {
        return;
    }

    patchDevices();
    devicesUpdated();
}


extern "C" void controlBoardEjectButtonPressed()
{
    if (g_displayEnabled && !g_screenSaverActive && g_activeScreen != NULL
        && g_activeScreen->screenType() == SCREEN_SIMPLE)
    {
        _simpleScreen->ejectPressed();
    }
}

bool mscModeMessageDisplayed =false;
extern "C" bool mscMode() 
{
    if (mscModeMessageDisplayed)
    {
        if (!g_controlsPresent)
        {
            return false; // no buttons to exit with
        }
        // Exit when a button is pressed. The rotary encoder's channels and the unused inputs can
        // be low with nothing pressed, and a button has to be seen released first, so one that is
        // held or stuck low when MSC mode starts doesn't exit it. It has to be pressed on two polls
        // in a row, to reject a glitch without waiting here.
        const uint8_t button_mask = (1 << EXP_USER_PIN) | (1 << EXP_EJECT_PIN) | (1 << EXP_ROT_PIN);
        static uint8_t released_buttons = 0;
        static uint8_t last_pressed = 0;
        uint8_t input_byte = getValue();
        uint8_t pressed = ~input_byte & released_buttons;
        released_buttons |= input_byte & button_mask;
        bool button_pressed = (pressed & last_pressed) != 0;
        last_pressed = pressed;
        if (button_pressed)
        {
            logmsg("Control board button pressed, exiting USB Mass storage mode, inputs ", input_byte);
            volatile uint32_t* scratch0 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH0_OFFSET);
            *scratch0 = 0;

            _messageBox->setText("-- Info --", "Exiting...", "");
            changeScreen(MESSAGE_BOX, SCREEN_ID_NO_PREVIOUS);
            _messageBox->tick();
    
            return true;
        }
        return false;
    }

    mscModeMessageDisplayed = true;
    _messageBox->setText("-- Info --", "MSC Mode", "Click to exit");
    changeScreen(MESSAGE_BOX, SCREEN_ID_NO_PREVIOUS);
    _messageBox->tick();

    return false;
}

extern "C" void controlLoop()
{
    if (!g_displayEnabled || splashScreenPoll())
    {
        return;
    }
    pollUI();

    if (g_controlBoardEnabled && g_controlsPresent)
    {
        // Get the input from the control board
        uint8_t input_byte = getValue();

        processRotaryEncoder(input_byte);
        processButtons(input_byte);

        if (g_activeScreen != NULL)
        {
            if (g_shortPressed[2])
            {
                if (!g_screenSaverActive)
                {
                    g_activeScreen->shortRotaryPress();
                }
                g_userInputDetected = true;
            }
            if (g_longPressed[2])
            {
                // Same on every screen, re-initializes the display in case it got garbled
                if (!g_screenSaverActive)
                {
                    resetDisplay();
                }
                g_userInputDetected = true;
            }
            if (g_shortPressed[0])
            {
                if (!g_screenSaverActive)
                {
                    g_activeScreen->shortUserPress();
                }
                g_userInputDetected = true;
            }
            if (g_longPressed[0])
            {
                if (!g_screenSaverActive)
                {   
                    g_activeScreen->longUserPress();
                }
                g_userInputDetected = true;
            }
            if (g_shortPressed[1])
            {
                if (!g_screenSaverActive)
                {
                    g_activeScreen->shortEjectPress();
                }
                g_userInputDetected = true;
            }
            if (g_longPressed[1])
            {
                if (!g_screenSaverActive)
                {
                    g_activeScreen->longEjectPress();
                }
                g_userInputDetected = true;
            }
        }
    }
    screenSaverLoop();

    if (!g_screenSaverActive)
    {
        if (g_activeScreen != NULL)
        {
            g_activeScreen->tick();
        }
    }
    else
    {
        drawScreenSaver();
    }
    g_userInputDetected = false;
}

// Create 
void UICreateInit(uint64_t blockCount, uint32_t blockSize, const char *filename) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    _copyScreen->TotalRetries = 0;
    _copyScreen->TotalErrors  = 0;

    _copyScreen->DeviceType = 255;
    _copyScreen->BlockCount = blockCount;
    _copyScreen->BlockSize = blockSize;

    _copyScreen->setBannerText("Create Image");
    _copyScreen->setShowInfoText(true);
    _copyScreen->setInfoText(filename);
    _copyScreen->setShowRetriesAndErrors(false);
    overrideSplashScreenLoad(SCREEN_COPY, SCREEN_ID_OTHER);
}

void UICreateProgress(uint32_t blockTime, uint32_t blockCopied) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    _copyScreen->BlockTime = blockTime;
    _copyScreen->BlocksCopied = blockCopied;
    _copyScreen->BlocksInBatch = 1;
    _copyScreen->NeedsProcessing = true;
    _copyScreen->tick();
}

/// Kiosk
void UIKioskCopyInit(uint8_t deviceIndex, uint8_t totalDevices, uint64_t blockCount, uint32_t blockSize, const char *filename)
{
    if (!g_displayEnabled)
    {
        return;
    }

    _copyScreen->TotalRetries = 0;
    _copyScreen->TotalErrors  = 0;

    _copyScreen->DeviceType = 255;
    _copyScreen->BlockCount = blockCount;
    _copyScreen->BlockSize = blockSize;


    char t[10];
    char banner[MAX_PATH_LEN];
    
    strcpy(banner, "Kiosk Restore (");
    itoa(deviceIndex, t, 10);
    strcat(banner, t);
    strcat(banner, "/");
    itoa(totalDevices, t, 10);
    strcat(banner, t);
    strcat(banner, ")");

    _copyScreen->setBannerText(banner);
    
    _copyScreen->setShowInfoText(true);
    _copyScreen->setInfoText(filename);
    _copyScreen->setShowRetriesAndErrors(false);

    overrideSplashScreenLoad(SCREEN_COPY, SCREEN_ID_OTHER);
}

void UIKioskCopyProgress(uint32_t blockTime, uint32_t blockCopied)
{
    if (!g_displayEnabled)
    {
        return;
    }

    _copyScreen->BlockTime = blockTime;
    _copyScreen->BlocksCopied = blockCopied;
    _copyScreen->BlocksInBatch = 1;
    _copyScreen->NeedsProcessing = true;

    _copyScreen->tick();
}

/// Rom copy
void UIRomCopyInit(uint8_t deviceId, S2S_CFG_TYPE deviceType, uint64_t blockCount, uint32_t blockSize, const char *filename)
{
    if (!g_displayEnabled)
    {
        return;
    }

    _copyScreen->TotalRetries = 0;
    _copyScreen->TotalErrors  = 0;

    _copyScreen->DeviceType = deviceType;
    _copyScreen->BlockCount = blockCount;
    _copyScreen->BlockSize = blockSize;

    _copyScreen->setBannerText("Flashing ROM");
     _copyScreen->setShowInfoText(true);
    _copyScreen->setInfoText(&filename[1]);
    _copyScreen->setShowRetriesAndErrors(false);
    overrideSplashScreenLoad(SCREEN_COPY, deviceId);
}

void UIRomCopyProgress(uint8_t deviceId, uint32_t blockTime, uint32_t blocksCopied) 
{
        if (!g_displayEnabled)
    {
        return;
    }

    _copyScreen->BlockTime = blockTime;
    _copyScreen->BlocksCopied = blocksCopied;
    _copyScreen->BlocksInBatch = 1;
    _copyScreen->NeedsProcessing = true;

    _copyScreen->tick();
}

/// Initiator
INITIATOR_MODE g_initiatorMode = INITIATOR_SCANNING;
bool g_initiatorMessageToProcess;

// Show the splash screen for as long as the initiator is in USB MSC mode, which lasts until reset
void UIInitiatorMSCMode()
{
    if (!g_displayEnabled)
    {
        return;
    }

    _splashScreen->setBannerText("Initiator in MSC mode");
    changeScreen(SCREEN_SPLASH, SCREEN_ID_NO_PREVIOUS);
    g_activeScreen->tick();
    g_uiStart = ZULUSCSI_UI_START_INITIATOR_MSC;
}

void UIInitiatorScanning(uint8_t deviceId, uint8_t initiatorId)
{
    if (!g_displayEnabled)
    {
        return;
    }

    startInitiator(initiatorId);

    g_initiatorMessageToProcess = true;

    DeviceMap *deviceMap = &g_devices[deviceId];

    if (deviceMap->InitiatorDriveStatus == INITIATOR_DRIVE_UNKNOWN || deviceMap->InitiatorDriveStatus == INITIATOR_DRIVE_SCANNED)
    {
        deviceMap->InitiatorDriveStatus = INITIATOR_DRIVE_PROBING;
        deviceMap->TotalRetries = 0;
        deviceMap->TotalErrors  = 0;

        _copyScreen->TotalRetries = 0;
        _copyScreen->TotalErrors  = 0;
    }

    for (uint8_t i = 0 ; i < S2S_MAX_TARGETS; i++)
    {
        if (i != deviceId && g_devices[i].InitiatorDriveStatus == INITIATOR_DRIVE_PROBING)
        {
            g_devices[i].InitiatorDriveStatus = INITIATOR_DRIVE_SCANNED;
        }
    }
    if (!deferredChangeScreen(SCREEN_INITIATOR_MAIN, SCREEN_ID_NO_PREVIOUS))
        _initiatorMainScreen->tick();
}

void UIInitiatorReadCapOk(uint8_t deviceId, S2S_CFG_TYPE deviceType, uint64_t sectorCount, uint32_t sectorSize) 
{
        if (!g_displayEnabled)
    {
        return;
    }

    g_initiatorMessageToProcess = true;

    DeviceMap *deviceMap = &g_devices[deviceId];

    deviceMap->DeviceType = deviceType;
    deviceMap->SectorCount = sectorCount;
    deviceMap->SectorSize = sectorSize;

    _copyScreen->DeviceType = 255;
    _copyScreen->BlockCount = sectorCount;
    _copyScreen->BlockSize = sectorSize;

    if (deviceMap->InitiatorDriveStatus == INITIATOR_DRIVE_SCANNED)
    {
        deviceMap->InitiatorDriveStatus = INITIATOR_DRIVE_CLONABLE;
    }

    _copyScreen->setBannerText("Cloning");
    _copyScreen->setShowRetriesAndErrors(true);
    _copyScreen->setShowInfoText(false);

    deferredChangeScreen(SCREEN_COPY, deviceId, true);
}

void UIInitiatorProgress(uint8_t deviceId, uint32_t blockTime, uint32_t sectorsCopied, uint32_t sectorInBatch) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    _copyScreen->BlockTime = blockTime;
    _copyScreen->BlocksCopied = sectorsCopied;
    _copyScreen->BlocksInBatch = sectorInBatch;
    _copyScreen->NeedsProcessing = true;

    deferredChangeScreen(SCREEN_COPY, deviceId);
}

void UIInitiatorRetry(uint8_t deviceId) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    g_initiatorMessageToProcess = true;

    DeviceMap *deviceMap = &g_devices[deviceId];
    deviceMap->TotalRetries++;
    _copyScreen->TotalRetries++;
    deferredChangeScreen(SCREEN_COPY, deviceId);
}

void UIInitiatorSkippedSector(uint8_t deviceId) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    g_initiatorMessageToProcess = true;

    DeviceMap *deviceMap = &g_devices[deviceId];
    deviceMap->TotalErrors++;
    _copyScreen->TotalErrors++;
    deferredChangeScreen(SCREEN_COPY, deviceId);
}

void UIInitiatorTargetFilename(uint8_t deviceId, char *filename) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    g_initiatorMessageToProcess = true;

    DeviceMap *deviceMap = &g_devices[deviceId];
    strcpy(deviceMap->Filename, filename);
}

void UIInitiatorFailedToTransfer(uint8_t deviceId) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    g_initiatorMessageToProcess = true;
}

void UIInitiatorImagingComplete(uint8_t deviceId) 
{
    if (!g_displayEnabled)
    {
        return;
    }

    g_initiatorMessageToProcess = true;

    DeviceMap *deviceMap = &g_devices[deviceId];

    deviceMap->InitiatorDriveStatus = INITIATOR_DRIVE_CLONED;
    deferredChangeScreen(SCREEN_INITIATOR_MAIN, SCREEN_ID_NO_PREVIOUS, true);
}


#endif
