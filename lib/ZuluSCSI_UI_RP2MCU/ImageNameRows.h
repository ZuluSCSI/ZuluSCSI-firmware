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

// An image name in double size text, two rows high, with the same part of it again on the next
// row in normal size text, which has room for more of it. Both rows start at the same character.
// When the name is too long for the double size row both rows move along together, as
// ControlBoardTextScrollRate says, and the name comes round in a loop with its start following
// its end. Between them the double size row can have the SCSI ID, in decimal, and the device
// icon, the normal size row is blank. A negative rate bounces the name back and forth instead,
// without the loop and so without the ID and icon, and 0 leaves it still.
// Used by the Info screen, with the SCSI ID and icon, and the flat browser, without.

#if defined(CONTROL_BOARD)

#ifndef IMAGENAMEROWS_H
#define IMAGENAMEROWS_H

#include <Arduino.h>
#include <Adafruit_SSD1306.h>

class ImageNameRows
{
public:
    ImageNameRows(Adafruit_SSD1306 *display) : _display(display), _offset(0), _backwards(false), _scsiId(-1) {}

    // The SCSI ID shown where the name loops round, 0 to 15, or -1 for none
    void setId(int scsiId) { _scsiId = scsiId; }

    // Back to the start of the name, which stays there a moment before moving.
    // Call it from the screen's init(), before tick().
    void reset();

    // Moves the name along getTextScrollRate() characters when it's time, returns true when it
    // moved and needs drawing
    bool tick(const char *name);

    // Moves the name a character in the direction the rotary turned, then holds it a while
    void step(const char *name, int direction);

    // Draws the double size row at y and the normal size row at smallY, starting at smallX to
    // leave room for a label before it. No ID and a NULL icon leave the gap blank on the double
    // size row too.
    void draw(const char *name, const uint8_t *icon, int y, int smallY, int smallX = 0);

private:
    Adafruit_SSD1306 *_display;
    int _offset;
    bool _backwards; // bouncing back to the start of the name
    absolute_time_t _nextStep;
    int _scsiId;

    int charsInRow(int textSize, int x = 0);
    bool scrolls(const char *name);
    bool loops(const char *name);
    int maxOffset(const char *name);
    bool showsId();
    int idLength();
    int loopGap();
    void drawRow(const char *name, const uint8_t *icon, int x, int y, int textSize);
};

#endif

#endif
