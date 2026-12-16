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

#include "InfoPage1Screen.h"
#include "DeviceScreen.h"
#include "ZuluSCSI_log.h"

// Device types as they're named in the ini file
static const char *deviceTypeName(S2S_CFG_TYPE type)
{
  switch (type)
  {
    case S2S_CFG_FIXED:
      return "Fixed";
    case S2S_CFG_REMOVABLE:
      return "Removable";
    case S2S_CFG_OPTICAL:
      return "Optical";
    case S2S_CFG_FLOPPY_14MB:
      return "Floppy";
    case S2S_CFG_MO:
      return "Mag-optical";
    case S2S_CFG_SEQUENTIAL:
      return "Tape";
    case S2S_CFG_NETWORK:
      return "Network";
    case S2S_CFG_ZIP100:
      return "Zip100";
    case S2S_CFG_JAZ1GB:
      return "Jaz1GB";
    default:
      return "Unknown";
  }
}

void InfoPage1Screen::init(int index)
{
  InfoPageScreen::init(index);

  initScrollers(1);
  if (isCompact())
  {
    setupScroller(0, COMPACT_VALUE_X, 0, COMPACT_COLUMN_X - COMPACT_VALUE_X, 8, 1);
  }
  else
  {
    setupScroller(0, 52, 16, 76, 8, 1);
  }

  DeviceMap &map = g_devices[_scsiId];
  setScrollerText(0, map.Path[0] != '\0' ? map.Path : "/");
}

void InfoPage1Screen::printSize()
{
  DeviceMap &map = g_devices[_scsiId];

  makeImageSizeStr(map.Size, _sizeBuffer);
  const char *size = _sizeBuffer;
  while (*size == ' ')
  {
    size++;
  }
  _display->print(size);

  if (map.IsRom)
  {
    _display->print(F(" ROM"));
  }
  else if (map.IsRaw)
  {
    _display->print(F(" RAW"));
  }
}

void InfoPage1Screen::draw()
{
  if (isCompact())
  {
    drawCompact();
    return;
  }

  drawPageHeader();

  // Row 16 value is the folder scroller
  _display->setCursor(0,16);
  _display->print(F("Folder:"));

  _display->setCursor(0,26);
  _display->print(F("Size:"));
  _display->setCursor(52,26);
  printSize();

  _display->setCursor(0,36);
  _display->print(F("Type:"));
  _display->setCursor(52,36);
  _display->print(deviceTypeName(g_devices[_scsiId].DeviceType));

  drawPageNumber();
}

void InfoPage1Screen::drawCompact()
{
  // Row 0 value is the folder scroller
  _display->setCursor(0, 0);
  _display->print(F("Folder:"));

  _display->setCursor(0, 8);
  _display->print(F("Size:"));
  _display->setCursor(COMPACT_VALUE_X, 8);
  printSize();

  _display->setCursor(0, 16);
  _display->print(F("Type:"));
  _display->setCursor(COMPACT_VALUE_X, 16);
  _display->print(deviceTypeName(g_devices[_scsiId].DeviceType));

  drawCompactIdColumn(_scsiId, getIconForType(g_devices[_scsiId].DeviceType, true));
  drawPageNumber();
}

#endif
