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

#ifndef INITIATORMAINSCREEN_H
#define INITIATORMAINSCREEN_H

#include "Screen.h"
#include "scrolling_text.h"

class InitiatorMainScreen : public Screen
{
public:
    InitiatorMainScreen(Adafruit_SSD1306 *display) : Screen(display), _firstId(0) {}

    SCREEN_TYPE screenType() { return SCREEN_INITIATOR_MAIN; }

    void tick();
    void init(int index);
    void draw();

private:
    int _scsiId;

    // The first of the 8 IDs shown: 0, or 8 on a wide bus while IDs 8 to 15 are scanned
    int _firstId;
    int firstShownId();

    void drawSCSIItem(int x, int y, int index);
    void drawCompactSCSIItem(int x, int y, int index);
    void drawDebugScanning(int iconX, int textY, int minX);
    const uint8_t *getStatusIcon(DeviceMap *map);
};

extern InitiatorMainScreen *_initiatorMainScreen;
#endif

#endif