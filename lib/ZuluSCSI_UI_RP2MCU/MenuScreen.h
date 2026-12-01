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

// A scrollable list menu that is its own screen, same as the ZuluControl-firmware
// control board UI. One shared instance is configured and switched to with showMenu(),
// the way the message box is used, so any screen can raise a menu.
//
// The title and its divider are the first line of the menu and scroll off the top with the
// items, and come back when the first item is selected. When there are more items than fit, the
// box has no line along its bottom, and no line along its top either once the title has gone,
// until the list reaches its last items, which show with the line along the bottom again. An up arrow on the right of the top
// line shows there are lines above, a down arrow on the right of the bottom line items below.
//
// Rotary turns move the selection, the rotary push activates the highlighted item,
// the user button closes the menu, and the eject button either closes it or, for
// confirmation menus, activates a chosen item (so pressing eject twice ejects).
// After the callback runs the menu returns to the configured screen, unless the
// callback already changed screens.

#if defined(CONTROL_BOARD)

#ifndef MENUSCREEN_H
#define MENUSCREEN_H

#include "Screen.h"

#define MENU_MAX_ITEMS 12

// ctx is the pointer given to showMenu(), menuId tells menus apart, selected is the item index
typedef void (*MenuActionFn)(void *ctx, int menuId, int selected);

class MenuScreen : public Screen
{
public:
    MenuScreen(Adafruit_SSD1306 *display) : Screen(display), _generation(0) {}

    SCREEN_TYPE screenType() { return SCREEN_MENU; }

    // items are borrowed, they must outlive the menu
    void configure(int menuId, const char *title, const char *const *items, int count,
                   SCREEN_TYPE returnScreen, int returnIndex, MenuActionFn onSelect, void *ctx,
                   int ejectSelectsIndex, int initialSelection);

    void init(int index);
    void draw();

    void rotaryChange(int direction);
    void shortRotaryPress();
    void shortEjectPress();
    void shortUserPress();

    // The screen the menu returns to, i.e. the one it was opened from
    SCREEN_TYPE returnScreen() { return _returnScreen; }

private:
    int _menuId;
    const char *_title;
    const char *const *_items;
    int _count;
    int _selected;
    // The first line shown: 0 is the title, n is item n - 1
    int _scrollTop;
    SCREEN_TYPE _returnScreen;
    int _returnIndex;
    MenuActionFn _onSelect;
    void *_ctx;
    int _ejectSelectsIndex;

    // Counts configure() calls, so activate() can tell an action opened another menu
    uint32_t _generation;

    int itemSpacing();
    int boxHeight();
    int titleViewRows();
    int scrolledRows();
    int endViewFirstY();
    int endViewRows();
    bool allItemsFit();
    bool atEnd(int top);
    int firstLine(int top);
    int lastLine(int top);
    void clampScroll();
    void activate(int index);
    void closeToReturn();
};

extern MenuScreen *_menuScreen;

// Configure the shared menu and switch to it.
// ejectSelectsIndex >= 0 makes the eject button activate that item instead of closing the menu.
void showMenu(int menuId, const char *title, const char *const *items, int count,
              SCREEN_TYPE returnScreen, int returnIndex, MenuActionFn onSelect, void *ctx,
              int ejectSelectsIndex = -1, int initialSelection = 0);

// "Eject?" confirmation for a removable device: Eject and Cancel, or "Insert?" with Insert and
// Cancel when its media is ejected. Pressing the eject button again picks the first, so eject
// pressed twice ejects, or inserts.
void showEjectMenu(int deviceId, SCREEN_TYPE returnScreen);

#endif

#endif
