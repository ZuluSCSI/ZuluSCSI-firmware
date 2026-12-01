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

// Layout and controls shared by the folder and flat browsers, following the
// ZuluControl-firmware control board UI:
//  - rotary turn    moves by the scroll step (1, 10 or 50). A "Back to Device Screen"
//                   entry sits where the list wraps, a big step stops on it rather than skipping it
//  - rotary push    loads the image and returns to Info, enters a folder, or goes back to Info
//  - user button    opens the browse menu (Select / Scroll N / Close / Map / Device / Browse Type)
//  - eject button   resets a scroll step above 1, otherwise returns to Info

#if defined(CONTROL_BOARD)

#ifndef BROWSESCREENBASE_H
#define BROWSESCREENBASE_H

#include "Screen.h"
#include "MenuScreen.h"

class BrowseScreenBase : public Screen
{
public:
    BrowseScreenBase(Adafruit_SSD1306 *display) : Screen(display), _scsiId(0), _deviceMap(NULL), _currentObjectIndex(0) {}

    void draw();

    void shortRotaryPress();
    void shortUserPress();
    void shortEjectPress();
    void rotaryChange(int direction);

protected:
    int _scsiId;
    DeviceMap *_deviceMap;

    // Position in the list, totalItems() is the "Back to Device Screen" entry
    int _currentObjectIndex;

    char _currentObjectDisplayName[MAX_PATH_LEN];
    char _currentObjectName[MAX_PATH_LEN];
    char _currentObjectPath[MAX_PATH_LEN];
    u_int64_t _currentObjectSize;
    NAV_OBJECT_TYPE _currentObjectType;

    // Items the cursor moves over, not counting the "Back to Device Screen" entry
    virtual int totalItems() = 0;
    // Fill in _currentObject* for _currentObjectIndex
    virtual void loadCurrentItem() = 0;
    // Rotary push or "Select" on an item
    virtual void selectCurrentItem() = 0;

    // True when init() is coming back from the menu or a message for the same device,
    // so the position in the list should be kept rather than reset to the loaded image
    bool keepPosition(int index);

    void setupBrowseScrollers();
    // Loads the item at _currentObjectIndex and shows it, after the position changed
    virtual void updateItem();
    bool onBackEntry();

    // The item's size without leading spaces, or "Dir" for a folder
    const char *itemSizeText();

    // Opening on the "Back to Device Screen" entry, e.g. after leaving the browser by it,
    // starts on the first item instead
    void skipBackEntry();

    // The "Back to Device Screen" entry from y, rowStep apart: how many items there are, as
    // noun(s), and a bottom row at bottomY with the last item's number after a left arrow and
    // the first's before a right arrow, all left of right
    void drawBackEntry(int y, int rowStep, int bottomY, int right, const char *noun);
    void printCentered(const char *text, int width, int y);

private:
    const char *_menuItems[MENU_MAX_ITEMS];
    int _menuActions[MENU_MAX_ITEMS];
    int _menuCount;

    void drawCompact();
    void printItemKind(int x, int y);

    static void onMenuAction(void *ctx, int menuId, int selected);
};

// Folders, flat list or category menu for ImgDir devices that have folders or categories
bool hasBrowseTypes(int deviceId);
void showBrowseTypeMenu(int deviceId, SCREEN_TYPE returnScreen);

#endif

#endif
