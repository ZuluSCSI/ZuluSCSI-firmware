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

// Settings, laid out like the ZuluControl-firmware control board UI: the rotary moves
// between rows, the rotary push opens a menu with every choice for the row (or the About
// page, or Close, the last row), and Close or the user or eject button returns to the screen it
// was opened from, the Info screen of the device or the SCSI map. The title scrolls off the top
// with the rows, with an up arrow on the right of the top line when there are lines above and
// a down arrow on the right of the bottom line when there are rows below.
// The index the screen is opened with is the device the Info screen or SCSI map returns to.

#if defined(CONTROL_BOARD)

#ifndef SETTINGSSCREEN_H
#define SETTINGSSCREEN_H

#include "Screen.h"
#include "MenuScreen.h"

class SettingsScreen : public Screen
{
public:
    SettingsScreen(Adafruit_SSD1306 *display) : Screen(display), _selected(0), _top(0), _preserveSelection(false), _returnScreen(SCREEN_MAIN) {}

    SCREEN_TYPE screenType() { return SCREEN_SETTINGS; }

    void init(int index);
    void draw();

    void shortUserPress();
    void shortRotaryPress();
    void shortEjectPress();
    void rotaryChange(int direction);

private:
    int _selected;
    // The first line shown: 0 is the title, n is row n - 1
    int _top;

    // Set before leaving for a menu or page that comes back here, so the selected row is kept
    bool _preserveSelection;

    // Where Close, user and eject go back to: the Info screen it was opened from, or the SCSI map
    SCREEN_TYPE _returnScreen;

    const char *_menuItems[MENU_MAX_ITEMS];
    int _menuValues[MENU_MAX_ITEMS];
    int _menuCount;

    int visibleRows();
    void clampScroll();
    void openMenu(int menuId, const char *title, int initialSelection);
    void back();

    static void onMenuAction(void *ctx, int menuId, int selected);
    static void reboot(uint32_t magic, const char *line1, const char *line2);
};

#endif

#endif
