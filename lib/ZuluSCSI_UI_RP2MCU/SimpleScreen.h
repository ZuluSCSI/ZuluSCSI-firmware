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

// ControlBoardInterface = SimpleDisplay: the display shows an image name and nothing else, without
// its extension or what sorts it at its start. For a removable device that is the digits at its
// start and anything not a letter or digit after them, so "002  1992-hits.iso" shows as
// "1992-hits", otherwise anything not a letter or digit at its start.
//
// With a removable device that has an image folder, such as CD3, the name of the image picked
// in that folder:
//  - rotary turn    the next or previous image in the folder, and all its sub folders
//  - rotary push    loads the image shown, the display is inverted until it has loaded. One
//                   left without loading goes back to the loaded image after a while.
//  - user button    the next device with an image folder, when there is more than one
// An eject button on the ZuluSCSI itself always flashes the display, inverting it for a moment.
// Otherwise the image of a SCSI ID, without the type, ID, LUN and block size at the start of the
// image name, and for a device that isn't removable after the ID and a colon, so
// "HD4_512 my_image.bin" shows as "4:my_image" and "CD30_2048_004_1992_hits.iso" as "1992_hits":
//  - rotary turn    the next or previous SCSI ID
//  - eject button   the next SCSI ID, round from the last to the first
//
// The text is size 4 when the name fits it, otherwise size 2 wrapped onto as many rows as fit,
// at a space, or mid word when that doesn't fit. A name too long for all the rows runs on from
// row to row and moves as ControlBoardTextScrollRate says.

#if defined(CONTROL_BOARD)

#ifndef SIMPLESCREEN_H
#define SIMPLESCREEN_H

#include "Screen.h"

class SimpleScreen : public Screen
{
public:
    SimpleScreen(Adafruit_SSD1306 *display) : Screen(display), _scsiId(-1), _folderMode(false),
        _index(-1), _loadedIndex(-1), _total(0), _picked(false), _loading(false), _offset(0),
        _backwards(false) {}

    SCREEN_TYPE screenType() { return SCREEN_SIMPLE; }

    void init(int index);
    void tick();
    void draw();

    void sdCardStateChange(bool cardIsPresent);

    void shortRotaryPress();
    void shortUserPress();
    void rotaryChange(int direction);

    // An eject button on the ZuluSCSI was pressed: the display is inverted for a moment, and
    // without an image folder the next SCSI ID is shown
    void ejectPressed();

private:
    void flash();
    bool _flashing = false;
    bool _ejectNext = false;
    absolute_time_t _flashUntil;

    int _scsiId;          // the device shown, -1 when there is none
    bool _folderMode;     // stepping through the images in _scsiId's folder, otherwise through the devices
    int _index;           // folder mode: the image shown, -1 when it isn't one in the folder
    int _loadedIndex;     // folder mode: the loaded image, -1 when it isn't one in the folder
    int _total;           // folder mode: images in the folder
    bool _picked;         // folder mode: an image that isn't loaded is shown
    absolute_time_t _revertAt; // when the loaded image is shown again
    bool _loading;        // the display is inverted while the image picked loads
    absolute_time_t _loadingUntil;

    // A name too long for the rows: the character at the start of the first row
    int _offset;
    bool _backwards;      // bouncing back to the start
    absolute_time_t _nextStep;

    bool hasImageFolder(int scsiId);
    int nextDevice(int from, int direction, bool withImageFolder);
    bool getImage(int index, NAV_OBJECT_TYPE &type);
    void showLoadedImage();
    void showDevice();
    void setText(int scsiId, const char *name, bool removable);

    void layout(int &rows, int &size, int &columns);
    int fit(int rows, int columns);
    int rowY(int row, int rows, int size);
    void resetScroll();
    bool scrollTick();
};

extern SimpleScreen *_simpleScreen;

#endif

#endif
