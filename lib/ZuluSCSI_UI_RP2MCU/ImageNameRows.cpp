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

#if defined(CONTROL_BOARD)

#include "ImageNameRows.h"
#include "UISettings.h"
#include <string.h>

#define NAME_SIZE 2
// Between the end of the name and its start coming round: space, SCSI ID in decimal, device icon,
// space on the double size row, blank on the normal size row
#define NAME_MAX_ID 15
#define NAME_STEP_MS 400
#define NAME_PAUSE_MS 1000   // held at the start of the name each time round
#define NAME_ROTARY_HOLD_MS 1000  // the rotary moves it too, then it stays put this long

// A negative getTextScrollRate() bounces the name back and forth instead, and 0 leaves it
// where it is, but the rotary still moves it
bool ImageNameRows::loops(const char *name)
{
  return scrolls(name) && getTextScrollRate() > 0;
}

// How far along the name can go without looping, its end on the double size row
int ImageNameRows::maxOffset(const char *name)
{
  int max = (int)strlen(name) - charsInRow(NAME_SIZE);
  return max > 0 ? max : 0;
}

bool ImageNameRows::showsId()
{
  return _scsiId >= 0 && _scsiId <= NAME_MAX_ID;
}

// Characters of the SCSI ID in the gap, a blank one when there's no ID to show
int ImageNameRows::idLength()
{
  return showsId() && _scsiId >= 10 ? 2 : 1;
}

// The gap between the end of the name and its start: space, the ID, the icon and a space
int ImageNameRows::loopGap()
{
  return idLength() + 3;
}

void ImageNameRows::reset()
{
  _offset = 0;
  _backwards = false;
  _nextStep = make_timeout_time_ms(NAME_PAUSE_MS);
}

int ImageNameRows::charsInRow(int textSize, int x)
{
  // The last character's blank column can fall off the edge
  return (_display->width() - x + textSize) / (6 * textSize);
}

bool ImageNameRows::scrolls(const char *name)
{
  return (int)strlen(name) > charsInRow(NAME_SIZE);
}

bool ImageNameRows::tick(const char *name)
{
  int rate = getTextScrollRate();
  if (rate == 0 || !scrolls(name) || absolute_time_diff_us(get_absolute_time(), _nextStep) > 0)
  {
    return false;
  }

  if (rate > 0)
  {
    // Moves rate characters at a time, and always stops at the start of the name as it comes
    // round, where it waits a while
    int period = (int)strlen(name) + loopGap();
    _offset += rate;
    if (_offset >= period)
    {
      _offset = 0;
    }
    _nextStep = make_timeout_time_ms(_offset == 0 ? NAME_PAUSE_MS : NAME_STEP_MS);
    return true;
  }

  // Bounces: moves -rate characters at a time until its end is on the double size row, waits
  // a while, and goes back to its start, where it waits again
  int max = maxOffset(name);
  bool turned = false;
  if (_backwards)
  {
    _offset += rate;
    if (_offset <= 0)
    {
      _offset = 0;
      turned = true;
    }
  }
  else
  {
    _offset -= rate;
    if (_offset >= max)
    {
      _offset = max;
      turned = true;
    }
  }
  if (turned)
  {
    _backwards = !_backwards;
  }
  _nextStep = make_timeout_time_ms(turned ? NAME_PAUSE_MS : NAME_STEP_MS);
  return true;
}

void ImageNameRows::step(const char *name, int direction)
{
  if (direction == 0 || !scrolls(name))
  {
    return;
  }
  if (loops(name))
  {
    int period = (int)strlen(name) + loopGap();
    _offset = (_offset + (direction > 0 ? 1 : period - 1)) % period;
  }
  else
  {
    // Between the start of the name and its end on the double size row
    int max = maxOffset(name);
    _offset += direction > 0 ? 1 : -1;
    _offset = _offset < 0 ? 0 : (_offset > max ? max : _offset);
  }
  _nextStep = make_timeout_time_ms(NAME_ROTARY_HOLD_MS);
}

// Draws a row of the name from the current offset, which runs on round the loop when the name
// scrolls, with the SCSI ID and device icon in the gap between its end and its start on the
// double size row
void ImageNameRows::drawRow(const char *name, const uint8_t *icon, int x, int y, int textSize)
{
  int len = strlen(name);
  bool loop = loops(name);
  bool marked = textSize == NAME_SIZE;
  int period = len + loopGap();
  int idPos = len + 1;
  int iconPos = idPos + idLength();

  char id[4];
  if (showsId())
  {
    itoa(_scsiId, id, 10);
  }

  char text[32];
  int count = charsInRow(textSize, x);
  if (count > (int)sizeof(text) - 1)
  {
    count = sizeof(text) - 1;
  }

  int i;
  for (i = 0; i < count; i++)
  {
    int pos = loop ? (_offset + i) % period : _offset + i;
    if (!loop && pos >= len)
    {
      break;
    }
    if (pos < len)
    {
      text[i] = name[pos];
    }
    else
    {
      bool inId = pos >= idPos && pos < idPos + idLength();
      text[i] = marked && inId && showsId() ? id[pos - idPos] : ' ';
    }
  }
  text[i] = '\0';

  _display->setTextSize(textSize);
  _display->setCursor(x, y);
  _display->print(text);
  _display->setTextSize(1);

  if (!loop || !marked || icon == NULL)
  {
    return;
  }

  // The 12x12 icon, in the middle of the double size character's height
  for (int c = 0; c < i; c++)
  {
    if ((_offset + c) % period == iconPos)
    {
      _display->drawBitmap(x + c * 6 * textSize, y + 1, icon, 12, 12, WHITE);
    }
  }
}

void ImageNameRows::draw(const char *name, const uint8_t *icon, int y, int smallY, int smallX)
{
  drawRow(name, icon, 0, y, NAME_SIZE);

  // From the same character, with room for more of the name
  drawRow(name, icon, smallX, smallY, 1);
}

#endif
