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

#include "InfoPage4Screen.h"
#include "ZuluSCSI_log.h"

// The compact layout labels are up to 9 characters long
#define BINCUE_VALUE_X 60

void InfoPage4Screen::init(int index)
{
  Screen::init(index);

  _scsiId = index;

   initScrollers(1);

  if (isCompact())
  {
    setupScroller(0, BINCUE_VALUE_X, 0, COMPACT_COLUMN_X - BINCUE_VALUE_X, 8, 1);
  }
  else
  {
    setupScroller(0, 52, 26, 76, 8, 1);
  }
  
  DeviceMap &map = g_devices[_scsiId];      
 setScrollerText(0, map.CueFilename);
}

void InfoPage4Screen::draw()
{
  if (isCompact())
  {
    drawCompact();
    return;
  }

  _display->setCursor(0,0);
  DeviceMap &map = g_devices[_scsiId];       
  _display->print(F("Info (2/3)"));
  
  _iconX = _display->width();

  _display->setTextSize(2);
  printNumberFromTheRight(_scsiId, 6, 0);
  _display->setTextSize(1);

  const uint8_t *deviceIcon = getIconForType(map.DeviceType, true);
  drawIconFromRight(deviceIcon, 6, 0);

  if (map.IsRaw)
  {
    drawIconFromRight(icon_raw, 0, 0);
  }
  if (map.IsRom)
  {
    drawIconFromRight(icon_rom, 0, 0);
  }

  _display->drawLine(0,10,_iconX+11,10, 1);

  _display->setCursor(0,16);             
  _display->print(F("Bin/Cue Details:"));

  _display->setCursor(0,26);             
  _display->print(F("Cue :"));
 
  _display->setCursor(0,36);            
  switch(map.NavObjectType)
  {
    case NAV_OBJECT_CUE:
      _display->print(F("Bins:"));
      break;

    case NAV_OBJECT_CUE_SIMPLE:
      _display->print(F("Tracks:"));
      break;
  }
  
  _display->setCursor(52,36);       
  _display->print(map.TotalBins);    

  _display->setCursor(0,46);             
  _display->print(F("Cue Size:"));
  _display->setCursor(52,46);       
  makeImageSizeStr(map.CueSize, _sizeBuffer);
  _display->print(_sizeBuffer);    
  _display->print("B");  
  
    _display->setCursor(0,56);
  _display->print(F("Bin Size:"));
  _display->setCursor(52,56);
  makeImageSizeStr(map.Size, _sizeBuffer);
  _display->print(_sizeBuffer);



}

void InfoPage4Screen::drawCompact()
{
  DeviceMap &map = g_devices[_scsiId];

  _display->setCursor(0, 0);
  _display->print(F("Cue:"));

  _display->setCursor(0, 8);
  switch(map.NavObjectType)
  {
    case NAV_OBJECT_CUE:
      _display->print(F("Bins:"));
      break;

    case NAV_OBJECT_CUE_SIMPLE:
      _display->print(F("Tracks:"));
      break;

    default:
      break;
  }
  _display->setCursor(BINCUE_VALUE_X, 8);
  _display->print(map.TotalBins);

  _display->setCursor(0, 16);
  _display->print(F("Cue Size:"));
  _display->setCursor(BINCUE_VALUE_X, 16);
  makeImageSizeStr(map.CueSize, _sizeBuffer);
  _display->print(_sizeBuffer);
  _display->print("B");

  _display->setCursor(0, 24);
  _display->print(F("Bin Size:"));
  _display->setCursor(BINCUE_VALUE_X, 24);
  makeImageSizeStr(map.Size, _sizeBuffer);
  _display->print(_sizeBuffer);

  drawCompactIdColumn(_scsiId, getIconForType(map.DeviceType, true));
}

void InfoPage4Screen::shortUserPress()
{
  changeScreen(SCREEN_MAIN, SCREEN_ID_NO_PREVIOUS);
}

void InfoPage4Screen::rotaryChange(int direction)
{
  if (direction == -1)
  {
    changeScreen(SCREEN_INFO, _scsiId);
  }
  else if (direction == 1)
  {
    changeScreen(SCREEN_INFO_PAGE2, _scsiId);
  }
}

#endif