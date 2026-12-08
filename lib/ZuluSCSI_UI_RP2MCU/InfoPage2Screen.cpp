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

#if defined(CONTROL_BOARD)

#include "InfoPage2Screen.h"
#include "DeviceScreen.h"
#include "ZuluSCSI_log.h"

void InfoPage2Screen::init(int index)
{
  InfoPageScreen::init(index);

  // Init the scroller
  initScrollers(2);

  if (isCompact())
  {
    // The product ID has the whole top row, the serial is beside the page number's down arrow
    setupScroller(0, COMPACT_VALUE_X, 0, _display->width() - COMPACT_VALUE_X, 8, 1);
    setupScroller(1, COMPACT_VALUE_X, 24, pageNumberX() - COMPACT_VALUE_X, 8, 1);
  }
  else
  {
    setupScroller(0, 52, 16, _display->width() - 52, 8, 1);
    setupScroller(1, 52, 46, pageNumberX() - 52, 8, 1);
  }

  // Set the scroller text
  DeviceMap &map = g_devices[_scsiId];
  setScrollerText(0, map.ProdId);
  setScrollerText(1, map.Serial);
}

void InfoPage2Screen::draw()
{
  if (isCompact())
  {
    drawCompact();
    return;
  }

  DeviceMap &map = g_devices[_scsiId];
  drawPageHeader();

  // Row 16 value is the product ID scroller
  _display->setCursor(0,16);
  _display->print(F("ProdId:"));

  _display->setCursor(0,26);
  _display->print(F("Vendor:"));
  _display->setCursor(52,26);
  _display->print(map.Vendor);

  _display->setCursor(0,36);             
  _display->print(F("Rev:"));
  _display->setCursor(52,36);       
  _display->print(map.Revision);    

  _display->setCursor(0,46);             
  _display->print(F("Serial:"));

  _display->setCursor(0,56);
  _display->print(F("Quirks:"));
  _display->setCursor(52,56);
  _display->print(map.Quirks);

  drawPageNumber();
}

void InfoPage2Screen::drawCompact()
{
  DeviceMap &map = g_devices[_scsiId];

  // Row 0 value is the product ID scroller
  _display->setCursor(0, 0);
  _display->print(F("ProdId:"));

  _display->setCursor(0, 8);
  _display->print(F("Vendor:"));
  _display->setCursor(COMPACT_VALUE_X, 8);
  _display->print(map.Vendor);

  // Revision is at most 4 characters, so it shares a row with the quirks, which is also the
  // page number's row, so the label is shortened to leave room for three digits before it
  _display->setCursor(0, 16);
  _display->print(F("Rev:"));
  _display->print(map.Revision);
  _display->setCursor(52, 16);
  _display->print(F("Quirk:"));
  _display->print(map.Quirks);

  _display->setCursor(0, 24);
  _display->print(F("Serial:"));

  drawPageNumber();
}

#endif