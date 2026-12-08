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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

// Device info, laid out like the ZuluControl-firmware control board UI: the loaded image name,
// in double size text and again in normal size on the next row, its state, and an action bar
// along the bottom. A name too long for its row loops round with the SCSI ID and device icon
// between its end and its start on the double size row.
//  - rotary turn    moves the selection along the action bar (Browse / Ejt or Ins / Info / Map /
//                   a hamburger icon for the menu),
//                   and a name too long for its row a character the same way
//  - rotary push    does the selected action
//  - user button    opens the menu (Browse / Map / Info / Close / Screensaver / Settings)
//  - eject button   asks to eject, pressing eject again confirms
// Info on the bar or in the menu opens the folder and size, inquiry, geometry and bin/cue pages.

#if defined(CONTROL_BOARD)

#ifndef DEVICESCREEN_H
#define DEVICESCREEN_H

#include "Screen.h"
#include "ImageNameRows.h"

class DeviceScreen : public Screen
{
public:
    DeviceScreen(Adafruit_SSD1306 *display) : Screen(display), _name(display) {}

    SCREEN_TYPE screenType() { return SCREEN_INFO; }

    void init(int index);
    void draw();
    void tick();

    void shortUserPress();
    void shortRotaryPress();
    void shortEjectPress();
    void rotaryChange(int direction);

private:
    int _scsiId;

    // Action bar entries offered for this device, Eject or Insert only for removable media
    enum { BAR_BROWSE, BAR_EJECT_INSERT, BAR_MAP, BAR_INFO, BAR_MENU };
    int _barActions[5];
    int _barCount;
    int _barSelected;

    const char *_menuItems[6];
    int _menuActions[6];
    int _menuCount;

    ImageNameRows _name;
    bool _lastEjected;

    const char *imageName();
    void drawImageName(int y, int smallY);
    void drawHeader();
    void buildActionBar();
    void drawActionBar(int y);
    const char *barLabel(int action);
    int barItemWidth(int action);
    void drawState(int y);

    static void onMenuAction(void *ctx, int menuId, int selected);
};

// Details pages (InfoPage1/2/3/4): the rotary turns through them, any button returns to Info
extern void showDeviceDetails(int deviceId);
extern void changeDetailsPage(int deviceId, SCREEN_TYPE current, int direction);
// The page number of current, from 1, and how many pages the device has
extern void detailsPage(int deviceId, SCREEN_TYPE current, int *page, int *count);

#endif

#endif
