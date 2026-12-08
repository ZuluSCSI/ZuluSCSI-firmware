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

#include "InfoPage3Screen.h"
#include "DeviceScreen.h"
#include "ZuluSCSI_log.h"

void InfoPage3Screen::init(int index)
{
  InfoPageScreen::init(index);
}


// How images are chosen for the device, shown on the Info screen before it became a single page
static const char *browseMethodName(BROWSE_METHOD method)
{
  switch (method)
  {
    case BROWSE_METHOD_IMDDIR:
      return "ImgDir";
    case BROWSE_METHOD_IMGX:
      return "ImgX";
    case BROWSE_METHOD_USE_PREFIX:
      return "Prefix";
    case BROWSE_METHOD_NOT_BROWSABLE:
    default:
      return "Fixed";
  }
}

void InfoPage3Screen::draw()
{
  if (isCompact())
  {
    drawCompact();
    return;
  }

  DeviceMap &map = g_devices[_scsiId];
  drawPageHeader();

  _display->setCursor(0,16);
  _display->print(F("LBA:"));
  _display->setCursor(52,16);
  _display->print(map.LBA);

  _display->setCursor(0,26);
  _display->print(F("Bt/Sec:"));
  _display->setCursor(52,26);
  _display->print(map.BytesPerSector);

  _display->setCursor(0,36);
  _display->print(F("Sc/Trk:"));
  _display->setCursor(52,36);
  _display->print(map.SectorsPerTrack);

  _display->setCursor(0,46);
  _display->print(F("Hd/Cyl:"));
  _display->setCursor(52,46);
  _display->print(map.HeadsPerCylinder);

  _display->setCursor(0,56);
  _display->print(F("Style:"));
  _display->setCursor(52,56);
  _display->print(browseMethodName(map.BrowseMethod));

  drawPageNumber();
}

void InfoPage3Screen::drawCompact()
{
  DeviceMap &map = g_devices[_scsiId];

  _display->setCursor(0, 0);
  _display->print(F("LBA:"));
  _display->setCursor(COMPACT_VALUE_X, 0);
  _display->print(map.LBA);

  _display->setCursor(0, 8);
  _display->print(F("Bt/Sec:"));
  _display->setCursor(COMPACT_VALUE_X, 8);
  _display->print(map.BytesPerSector);

  // Sectors per track and heads per cylinder share a row to leave room for the style
  _display->setCursor(0, 16);
  _display->print(F("Sc/Hd:"));
  _display->setCursor(COMPACT_VALUE_X, 16);
  _display->print(map.SectorsPerTrack);
  _display->print("/");
  _display->print(map.HeadsPerCylinder);

  _display->setCursor(0, 24);
  _display->print(F("Style:"));
  _display->setCursor(COMPACT_VALUE_X, 24);
  _display->print(browseMethodName(map.BrowseMethod));

  drawPageNumber();
}

#endif
