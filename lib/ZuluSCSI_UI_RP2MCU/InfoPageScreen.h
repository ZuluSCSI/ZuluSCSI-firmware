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

// The details pages opened from the Info screen (InfoPage1/2/3/4): the rotary turns through
// them and any button returns to Info.
// The first page keeps the SCSI ID and device icon, and has "Page 1/n" on its bottom row
// between a left arrow and a right arrow. The other pages have "p/n" on the right of their
// third row with an up arrow above it and a down arrow below it.

#if defined(CONTROL_BOARD)

#ifndef INFOPAGESCREEN_H
#define INFOPAGESCREEN_H

#include "Screen.h"

class InfoPageScreen : public Screen
{
public:
    InfoPageScreen(Adafruit_SSD1306 *display) : Screen(display), _scsiId(0) {}

    void init(int index);

    void shortUserPress();
    void shortRotaryPress();
    void shortEjectPress();
    void rotaryChange(int direction);

protected:
    int _scsiId;

    // The 128x64 title row, with the SCSI ID and device icon on the first page
    void drawPageHeader();

    // The page number and its arrows, drawn last as it clears the space it needs
    void drawPageNumber();

    // Values on the rows beside the page number and its arrows, on the pages after the first,
    // end before this
    int pageNumberX();
};

#endif

#endif
