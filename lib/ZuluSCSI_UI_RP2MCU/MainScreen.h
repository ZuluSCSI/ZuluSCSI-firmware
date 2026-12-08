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

#ifndef MAINSCREEN_H
#define MAINSCREEN_H

#include "Screen.h"

#define DEBUG_MARK_WIDTH 7    // the inverted D shown while debug logging is on
#define DEBUG_MARK_HEIGHT 9

class MainScreen : public Screen
{
public:
    MainScreen(Adafruit_SSD1306 *display) : Screen(display) 
    {
        _selectedDevice= -1; // TODO move to sdCardStateChange?
    }

    SCREEN_TYPE screenType() { return SCREEN_MAIN; }

    void init(int index);
    void draw();
    void tick();
    
    void sdCardStateChange(bool cardIsPresent);

    void shortUserPress();

    void shortRotaryPress();
    void shortEjectPress();
    void longUserPress();
    void longEjectPress();
    void rotaryChange(int direction);

private:
    int _selectedDevice;
    DeviceMap *_deviceMap;

    // Active devices fill the grid in order with no gaps for unused IDs,
    // so the page is worked out from the selected device's position in this list
    int _activeDevices[S2S_MAX_TARGETS];
    int _activeCount;
    void findActiveDevices();

    void drawSCSIItem(int x, int y, int index);
    void drawDebugMark(int x, int y);

    void drawCompact(int firstRank, int page, int totalPages);
    void drawCompactSCSIItem(int x, int y, int index);
};

#endif

#endif