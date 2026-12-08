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
#include "DeviceScreen.h"
#include "ZuluSCSI_log.h"

// The compact layout labels are up to 9 characters long
#define BINCUE_VALUE_X 60
// The cue file name starts a space after "Cue:", to leave it more room
#define CUE_NAME_X 30

void InfoPage4Screen::init(int index)
{
  InfoPageScreen::init(index);

   initScrollers(1);

  if (isCompact())
  {
    setupScroller(0, CUE_NAME_X, 0, _display->width() - CUE_NAME_X, 8, 1);
  }
  else
  {
    setupScroller(0, CUE_NAME_X, 26, _display->width() - CUE_NAME_X, 8, 1);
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

  DeviceMap &map = g_devices[_scsiId];
  drawPageHeader();

  _display->setCursor(0,16);             
  _display->print(F("Bin/Cue Details:"));

  _display->setCursor(0,26);             
  _display->print(F("Cue:"));
 
  // The tracks in the cue sheet, whether they're in one bin file or several
  _display->setCursor(0,36);
  _display->print(F("Tracks:"));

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

  drawPageNumber();
}

void InfoPage4Screen::drawCompact()
{
  DeviceMap &map = g_devices[_scsiId];

  _display->setCursor(0, 0);
  _display->print(F("Cue:"));

  _display->setCursor(0, 8);
  _display->print(F("Tracks:"));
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

  drawPageNumber();
}

#endif