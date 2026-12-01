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

// Folder browser: walks the device's image folder and its sub folders,
// ".." goes up a level. Controls and layout are in BrowseScreenBase.

#if defined(CONTROL_BOARD)

#ifndef BROWSESCREEN_H
#define BROWSESCREEN_H

#include "BrowseScreenBase.h"

class BrowseScreen : public BrowseScreenBase
{
public:
    BrowseScreen(Adafruit_SSD1306 *display) : BrowseScreenBase(display), _totalObjects(0), _stackDepth(0) {}

    SCREEN_TYPE screenType() { return SCREEN_BROWSE; }

    void init(int index);
    void sdCardStateChange(bool cardIsPresent);

protected:
    int totalItems();
    void loadCurrentItem();
    void selectCurrentItem();

private:
    const char *_back = "..";

    int _totalObjects;  // Real file total - doesn't include ".." if not root

    int _stackDepth;
    int _returnStack[16];

    void setFolder(char *folder, int initialFile);
    void rebuildReturnStack();
    bool isCurrentFolderRoot();
    void loadSelectedImage();

    // Debug
    void printStack();
};

#endif

#endif
