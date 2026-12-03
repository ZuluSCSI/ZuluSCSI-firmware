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

#include "ZuluSCSI_log.h"

#include "SystemMode.h"

#include "MainScreen.h"
#include "SettingsScreen.h"
#include "SplashScreen.h"
#include "BrowseScreen.h"
#include "BrowseScreenFlat.h"
#include "DeviceScreen.h"
#include "InfoPage1Screen.h"
#include "InfoPage2Screen.h"
#include "InfoPage3Screen.h"
#include "InfoPage4Screen.h"
#include "MessageBox.h"
#include "CopyScreen.h"
#include "InitiatorMainScreen.h"
#include "NoControlsErrorScreen.h"
#include "MenuScreen.h"
#include "AboutScreen.h"
#include "SimpleScreen.h"
#include "control.h"
#include <ZuluSCSI_buffer_control.h>


extern Screen *g_activeScreen;
extern int g_previousIndex;

SplashScreen *_splashScreen;
MainScreen *_mainScreen;
SettingsScreen *_settingsScreen;
DeviceScreen *_deviceScreen;
InfoPage1Screen *_infoPage1Screen;
InfoPage2Screen *_infoPage2Screen;
InfoPage3Screen *_infoPage3Screen;
InfoPage4Screen *_infoPage4Screen;
BrowseScreen *_browseScreen;
BrowseScreenFlat *_browseScreenFlat;
MessageBox *_messageBox;
CopyScreen *_copyScreen;
InitiatorMainScreen *_initiatorMainScreen;
NoControlsErrorScreen *_noControlsErrorScreen;
MenuScreen *_menuScreen;
AboutScreen *_aboutScreen;
SimpleScreen *_simpleScreen;

SCREEN_TYPE g_previousScreenType = SCREEN_NONE;

#if ZULUSCSI_RESERVED_SRAM_LEN == 0
extern Adafruit_SSD1306 allocated_g_display;

static SplashScreen static_splashScreen(&allocated_g_display);
static MainScreen static_mainScreen(&allocated_g_display);
static SettingsScreen static_settingsScreen(&allocated_g_display);
static DeviceScreen static_deviceScreen(&allocated_g_display);
static InfoPage1Screen static_infoPage1Screen(&allocated_g_display);
static InfoPage2Screen static_infoPage2Screen(&allocated_g_display);
static InfoPage3Screen static_infoPage3Screen(&allocated_g_display);
static InfoPage4Screen static_infoPage4Screen(&allocated_g_display);
static BrowseScreen static_browseScreen(&allocated_g_display);
static BrowseScreenFlat static_browseScreenFlat(&allocated_g_display);
static MessageBox static_messageBox(&allocated_g_display);
static CopyScreen static_copyScreen(&allocated_g_display);
static InitiatorMainScreen static_initiatorMainScreen(&allocated_g_display);
static NoControlsErrorScreen static_noControlsErrorScreen(&allocated_g_display);
static MenuScreen static_menuScreen(&allocated_g_display);
static AboutScreen static_aboutScreen(&allocated_g_display);
static SimpleScreen static_simpleScreen(&allocated_g_display);

void initScreens()
{
    _splashScreen = &static_splashScreen;
    _mainScreen = &static_mainScreen;
    _settingsScreen = &static_settingsScreen;
    _deviceScreen = &static_deviceScreen;
    _infoPage1Screen = &static_infoPage1Screen;
    _infoPage2Screen = &static_infoPage2Screen;
    _infoPage3Screen = &static_infoPage3Screen;
    _infoPage4Screen = &static_infoPage4Screen;
    _browseScreen = &static_browseScreen;
    _browseScreenFlat = &static_browseScreenFlat;
    _messageBox = &static_messageBox;
    _copyScreen = &static_copyScreen;
    _initiatorMainScreen = &static_initiatorMainScreen;
    _noControlsErrorScreen = &static_noControlsErrorScreen;
    _menuScreen = &static_menuScreen;
    _aboutScreen = &static_aboutScreen;
    _simpleScreen = &static_simpleScreen;
}

#else
extern Adafruit_SSD1306 *g_display;

void initScreens()
{
    _splashScreen = new (reserve_buffer_align(sizeof(SplashScreen), 4)) SplashScreen(g_display);
    _mainScreen = new (reserve_buffer_align(sizeof(MainScreen), 4)) MainScreen(g_display);
    _settingsScreen = new (reserve_buffer_align(sizeof(SettingsScreen), 4)) SettingsScreen(g_display);
    _deviceScreen = new (reserve_buffer_align(sizeof(DeviceScreen), 4)) DeviceScreen(g_display);
    _infoPage1Screen = new (reserve_buffer_align(sizeof(InfoPage1Screen), 4)) InfoPage1Screen(g_display);
    _infoPage2Screen = new (reserve_buffer_align(sizeof(InfoPage2Screen), 4)) InfoPage2Screen(g_display);
    _infoPage3Screen = new (reserve_buffer_align(sizeof(InfoPage3Screen), 4)) InfoPage3Screen(g_display);
    _infoPage4Screen = new (reserve_buffer_align(sizeof(InfoPage4Screen), 4)) InfoPage4Screen(g_display);
    _browseScreen = new (reserve_buffer_align(sizeof(BrowseScreen), 4)) BrowseScreen(g_display);
    _browseScreenFlat = new (reserve_buffer_align(sizeof(BrowseScreenFlat), 4)) BrowseScreenFlat(g_display);
    _messageBox = new (reserve_buffer_align(sizeof(MessageBox), 4)) MessageBox(g_display);
    _copyScreen = new (reserve_buffer_align(sizeof(CopyScreen), 4)) CopyScreen(g_display);
    _initiatorMainScreen = new (reserve_buffer_align(sizeof(InitiatorMainScreen), 4)) InitiatorMainScreen(g_display);
    _noControlsErrorScreen = new (reserve_buffer_align(sizeof(NoControlsErrorScreen), 4)) NoControlsErrorScreen(g_display);
    _menuScreen = new (reserve_buffer_align(sizeof(MenuScreen), 4)) MenuScreen(g_display);
    _aboutScreen = new (reserve_buffer_align(sizeof(AboutScreen), 4)) AboutScreen(g_display);
    _simpleScreen = new (reserve_buffer_align(sizeof(SimpleScreen), 4)) SimpleScreen(g_display);
}
#endif
// Call new card method on all screens
void sendSDCardStateChangedToScreens(bool cardIsPresent)
{
    _splashScreen->sdCardStateChange(cardIsPresent);
    _mainScreen->sdCardStateChange(cardIsPresent);
    _settingsScreen->sdCardStateChange(cardIsPresent);
    _deviceScreen->sdCardStateChange(cardIsPresent);
    _infoPage1Screen->sdCardStateChange(cardIsPresent);
    _infoPage2Screen->sdCardStateChange(cardIsPresent);
    _infoPage3Screen->sdCardStateChange(cardIsPresent);
    _infoPage4Screen->sdCardStateChange(cardIsPresent);
    _browseScreen->sdCardStateChange(cardIsPresent);
    _browseScreenFlat->sdCardStateChange(cardIsPresent);
    _messageBox->sdCardStateChange(cardIsPresent);
    _copyScreen->sdCardStateChange(cardIsPresent);
    _initiatorMainScreen->sdCardStateChange(cardIsPresent);
    _noControlsErrorScreen->sdCardStateChange(cardIsPresent);
    _menuScreen->sdCardStateChange(cardIsPresent);
    _aboutScreen->sdCardStateChange(cardIsPresent);
    _simpleScreen->sdCardStateChange(cardIsPresent);
}

// Return a pointer to a screen
Screen *GetScreen(SCREEN_TYPE type)
{
    switch(type)
    {
        case SCREEN_NONE:
           return NULL;

        case SCREEN_SPLASH:
           return _splashScreen;
            
        case SCREEN_MAIN:
            return _mainScreen;

        case SCREEN_SETTINGS:
            return _settingsScreen;
            
        case SCREEN_INFO:
            return _deviceScreen;

        case SCREEN_INFO_PAGE1:
            return _infoPage1Screen;

        case SCREEN_INFO_PAGE2:
            return _infoPage2Screen;

        case SCREEN_INFO_PAGE3:
            return _infoPage3Screen;

        case SCREEN_INFO_PAGE4:
            return _infoPage4Screen;
            
        case SCREEN_BROWSE:
            return _browseScreen;
            
        case SCREEN_BROWSE_FLAT:
            return _browseScreenFlat;
            
        case MESSAGE_BOX:
            return _messageBox;

        case SCREEN_COPY:
            return _copyScreen;

        case SCREEN_INITIATOR_MAIN:
            return _initiatorMainScreen;

        case SCREEN_NO_CONTROLS_ERROR:
            return _noControlsErrorScreen;

        case SCREEN_MENU:
            return _menuScreen;

        case SCREEN_ABOUT:
            return _aboutScreen;

        case SCREEN_SIMPLE:
            return _simpleScreen;

        default:
            break;
    }
    return NULL;
}

const char *GetScreenName(SCREEN_TYPE type)
{
    switch(type)
    {
        case SCREEN_NONE:
           return "None";

        case SCREEN_SPLASH:
           return "Splash";
            
        case SCREEN_MAIN:
            return "Main";

        case SCREEN_SETTINGS:
            return "Settings";
        
        case SCREEN_INFO:
            return "Info";

        case SCREEN_INFO_PAGE1:
            return "Details Folder";

        case SCREEN_INFO_PAGE2:
            return "Details Inquiry";

        case SCREEN_INFO_PAGE3:
            return "Details Geometry";

        case SCREEN_INFO_PAGE4:
            return "Details BinCue";

        case SCREEN_BROWSE:
            return "Browse";
            
        case SCREEN_BROWSE_FLAT:
            return "Browse Flat";
            
        case MESSAGE_BOX:
            return "Message Box";

        case SCREEN_COPY:
            return "Copy";

        case SCREEN_INITIATOR_MAIN:
            return "Initiator Main";

        case SCREEN_NO_CONTROLS_ERROR:
            return "No Controls Error";

        case SCREEN_MENU:
            return "Menu";

        case SCREEN_ABOUT:
            return "About";

        case SCREEN_SIMPLE:
            return "Simple";

        default:
            break;
    }
    return "Unknown";
}

void changeScreen(SCREEN_TYPE type, int index)
{
    g_previousScreenType = g_activeScreen != NULL ? g_activeScreen->screenType() : SCREEN_NONE;

    if (type == SCREEN_NONE)
    {
        g_activeScreen = NULL;
        return;
    }

    // Make the new screen active
    g_activeScreen = GetScreen(type);

    // If no index, set it to the previous one. This is used to restore state to the previous screen.
    // e.g. going back to main with restore the selected SCSI id item in the main view
    if (index == -1)
    {
        index = g_previousIndex;
    }

    // Init the Screen
    g_activeScreen->init(index);

    // Store the index, incase the next screen change index is a -1
    g_previousIndex = index;
}

#endif