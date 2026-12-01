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

#include "InfoPageScreen.h"
#include "DeviceScreen.h"

// The first page's bottom row
#define PAGE_ROW_Y 24          // 128x32
#define PAGE_ROW_Y_TALL 56     // 128x64

// The other pages' page number, on the third row with the arrows on the rows above and below,
// the fourth row below the title on 128x64
#define PAGE_NUMBER_Y 16
#define PAGE_NUMBER_Y_TALL 46
#define PAGE_ROW_STEP 8
#define PAGE_ROW_STEP_TALL 10
#define PAGE_ARROW_ABOVE 5     // from the top of the page number to the top of the up arrow
#define PAGE_ARROW_BELOW 9     // and to the top of the down arrow

void InfoPageScreen::init(int index)
{
  Screen::init(index);
  _scsiId = index;
}

int InfoPageScreen::pageNumberX()
{
  // Room for "p/n" and a gap before it
  return _display->width() - 3 * 6 - 4;
}

void InfoPageScreen::drawPageHeader()
{
  int page, count;
  detailsPage(_scsiId, screenType(), &page, &count);
  if (page == 1)
  {
    drawDeviceHeader("Details", _scsiId, false);
    return;
  }
  _display->setCursor(0, 0);
  _display->print(F("Details"));
  _display->drawLine(0, 10, _display->width() - 1, 10, WHITE);
}

void InfoPageScreen::drawPageNumber()
{
  int page, count;
  detailsPage(_scsiId, screenType(), &page, &count);
  bool compact = isCompact();
  char text[16];

  if (page == 1)
  {
    // Left for the last page, right for the next, the right arrow before the ID column
    int y = compact ? PAGE_ROW_Y : PAGE_ROW_Y_TALL;
    int right = compact ? COMPACT_COLUMN_X : _display->width();
    int rightArrowX = right - (compact ? 2 : 0) - TRIANGLE_HEIGHT;
    _display->fillRect(0, y, right, 8, BLACK);
    drawSideTriangle(0, y, false);
    drawSideTriangle(rightArrowX, y, true);

    snprintf(text, sizeof(text), "Page %d/%d", page, count);
    int left = TRIANGLE_HEIGHT + 2;
    _display->setCursor(left + (rightArrowX - left - textWidth(text)) / 2 + 1, y);
    _display->print(text);
    return;
  }

  // Up to the previous page, down to the next. Clears the rows of the page number and the
  // arrows from pageNumberX(), as a scroller on them runs on to the edge.
  int y = compact ? PAGE_NUMBER_Y : PAGE_NUMBER_Y_TALL;
  int rowStep = compact ? PAGE_ROW_STEP : PAGE_ROW_STEP_TALL;
  int x = pageNumberX();
  _display->fillRect(x, y - rowStep, _display->width() - x, 3 * rowStep, BLACK);

  snprintf(text, sizeof(text), "%d/%d", page, count);
  int textX = _display->width() - textWidth(text) + 1; // the last blank column can go off the edge
  _display->setCursor(textX, y);
  _display->print(text);

  int arrowX = textX + (textWidth(text) - 1 - TRIANGLE_WIDTH) / 2;
  drawTriangle(arrowX, y - PAGE_ARROW_ABOVE, false);
  drawTriangle(arrowX, y + PAGE_ARROW_BELOW, true);
}

void InfoPageScreen::shortUserPress()
{
  changeScreen(SCREEN_INFO, _scsiId);
}

void InfoPageScreen::shortRotaryPress()
{
  changeScreen(SCREEN_INFO, _scsiId);
}

void InfoPageScreen::shortEjectPress()
{
  changeScreen(SCREEN_INFO, _scsiId);
}

void InfoPageScreen::rotaryChange(int direction)
{
  changeDetailsPage(_scsiId, screenType(), direction);
}

#endif
