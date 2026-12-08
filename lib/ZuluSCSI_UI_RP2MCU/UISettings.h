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

// Runtime UI settings edited from the Settings screen, matching the
// ZuluControl-firmware control board UI. They live in RAM only and reset on boot.

#if defined(CONTROL_BOARD)

#ifndef UISETTINGS_H
#define UISETTINGS_H

#include <stdint.h>

// How many entries one rotary detent moves in the browse screens: 1, 10 or 50
int getScrollStep();
void setScrollStep(int step);

#define TOTAL_SCROLL_STEPS 3
int scrollStepByIndex(int index);

// How many characters at a time the scrolling image names move, ControlBoardTextScrollRate
// in the ini sets it at boot. 0 doesn't scroll them, a positive rate loops a name round with
// its start following its end, a negative rate bounces it back and forth.
#define MAX_TEXT_SCROLL_RATE 10
#define MAX_TEXT_SCROLL_RATE_CHOICE 5   // the Settings screen offers off, 1 to this and bounce 1 to this
int getTextScrollRate();
void setTextScrollRate(int rate);

// ControlBoardInterface = SimpleDisplay: SimpleScreen replaces the other screens
bool isSimpleDisplay();

// Short screen saver style names, indexed by SCREEN_SAVER_TYPE
const char *screenSaverName(int style);

// The style at position 0 to SCREENSAVER_STYLE_COUNT - 1 in the order the Settings screen lists
// them, which isn't the order of their numbers in the ini file
int screenSaverStyleAt(int position);

#endif

#endif
