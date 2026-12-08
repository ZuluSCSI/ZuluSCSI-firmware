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

// Flat browser: every image of the device in one list, either across all of its
// folders, one cache category, the IMGx entries or the prefix matched files.
// The image name is on the top two rows like the Info screen, in double size text and again
// in normal size below it, but with a blank gap where it loops round rather than the SCSI ID
// and device icon. The image's size and its position in the list are on the bottom row.
// Controls are in BrowseScreenBase.

#if defined(CONTROL_BOARD)

#ifndef BROWSESCREENFLAT_H
#define BROWSESCREENFLAT_H

#include "BrowseScreenBase.h"
#include "ImageNameRows.h"
#include "control_global.h"

class BrowseScreenFlat : public BrowseScreenBase
{
public:
    BrowseScreenFlat(Adafruit_SSD1306 *display) : BrowseScreenBase(display), _totalObjects(0), _catChar('_'), _currntBrowseScreenType(-1), _name(display) {}

    SCREEN_TYPE screenType() { return SCREEN_BROWSE_FLAT; }

    void init(int index);
    void draw();
    void tick();

    void virtual sdCardStateChange(bool cardIsPresent);

protected:
    int totalItems();
    void loadCurrentItem();
    void selectCurrentItem();
    void updateItem();

private:
    int _totalObjects;
    char _catChar;
    int _currntBrowseScreenType;
    ImageNameRows _name;

    void drawTitle();
    void drawStatus(int y, bool showStep);

    void initImgDir(int index);
    void initImgX(int index);
    void initPrefix(int index);

    void loadSelectedImage();
};

#endif

#endif
