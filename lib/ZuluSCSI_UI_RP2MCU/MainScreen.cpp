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

#include "ui.h"
#include "MainScreen.h"
#include "MessageBox.h"
#include "SplashScreen.h"
#include "ZuluSCSI_log.h"

#include "cache.h"

#define DEVICES_PER_PAGE 8
#define DEVICES_PER_COLUMN 4

// Compact layout: devices in a 4 x 2 grid, SD card status in the column on the right
#define COMPACT_DEVICES_PER_ROW 4
#define COMPACT_CELL_WIDTH 28
#define COMPACT_CELL_HEIGHT 16

#define NO_DEVICE_SELECTED -1

extern bool g_sdAvailable;

void MainScreen::init(int index)
{
  Screen::init(index);

  // Find first active scsi ID
  if (index == SCREEN_ID_NO_PREVIOUS || index == SCREEN_ID_UNINITIALIZED || _selectedDevice == NO_DEVICE_SELECTED) // TODO just a test: _selectedDevice == -1? does it do anything when StateChange() called?
  {
    _selectedDevice = NO_DEVICE_SELECTED;
    int i;
    for (i = 0; i < S2S_MAX_TARGETS; i++)
    {
      if (g_devices[i].Active)
      {
        _selectedDevice = i;
        break;
      }
    }
  }
  else
  {
    _selectedDevice = index;
  }

  if (_selectedDevice != NO_DEVICE_SELECTED)
  {
    _deviceMap = &g_devices[_selectedDevice];
  }
  else
  {
    _deviceMap = NULL;
  }
}

void MainScreen::draw()
{
  int page = 0;
  int deviceOffset = 0;
  if (_selectedDevice > NO_DEVICE_SELECTED)
  {
    page = (_selectedDevice/DEVICES_PER_PAGE);
    deviceOffset = page * DEVICES_PER_PAGE;
  }

  if (isCompact())
  {
    drawCompact(deviceOffset);
    return;
  }

  _display->setCursor(0,0);
  _display->print(F("SCSI Map"));

  int totalPages = S2S_MAX_TARGETS / DEVICES_PER_PAGE;
  if (totalPages > 1)
  {
    _display->print(" (");
    _display->print((page + 1));
    _display->print("/");
    _display->print(totalPages);
    _display->print(")");
  }

  _display->drawLine(0,10,112,10, 1);

  if (g_sdAvailable)
  {
    _display->drawBitmap(115, 0, icon_sd, 12,12, WHITE);
  }
  else
  {
    _display->drawBitmap(115, 0, icon_nosd, 12,12, WHITE);
  }

  int xOffset = 0;
  int yOffset = 13;
  int i;
  for (i = 0; i < DEVICES_PER_PAGE; i++)
  {
    if (i == DEVICES_PER_COLUMN)
    {
      xOffset = 64;
      yOffset = 13;
    }

    drawSCSIItem(xOffset, yOffset, i + deviceOffset);

    yOffset+=13;
  }
}

void MainScreen::tick()
{
  Screen::tick();
}

void MainScreen::sdCardStateChange(bool cardIsPresent)
{
  _selectedDevice = NO_DEVICE_SELECTED; // reset it, so it's recalced
  _deviceMap = NULL;
}

void MainScreen::shortRotaryPress()
{
  if (_selectedDevice == NO_DEVICE_SELECTED)
  {
    return;
  }

  changeScreen(SCREEN_INFO, _selectedDevice);
}


void MainScreen::shortUserPress()
{
   // printDevices();;
}

void MainScreen::shortEjectPress()
{
  if (_selectedDevice == NO_DEVICE_SELECTED || _deviceMap == NULL)
  {
    return;
  }

  switch(_deviceMap->BrowseMethod)
  {
    case BROWSE_METHOD_IMDDIR:
      if (_deviceMap->HasDirs && ((g_cacheActive && _deviceMap->BrowseScreenType == 0) || (!g_cacheActive)))
      {
          changeScreen(SCREEN_BROWSE, _selectedDevice);
      }
      else
      {
          changeScreen(SCREEN_BROWSE_FLAT, _selectedDevice);
      }
      break;
    case BROWSE_METHOD_IMGX:
    case BROWSE_METHOD_USE_PREFIX:
      changeScreen(SCREEN_BROWSE_FLAT, _selectedDevice);
      break;

    
    case BROWSE_METHOD_NOT_BROWSABLE:
      _messageBox->setReturnScreen(SCREEN_MAIN);
      _messageBox->setText("-- Warning --", "Browsing not", "Supported...");
      changeScreen(MESSAGE_BOX, _selectedDevice);
      break;
  }
}

void MainScreen::longUserPress()
{
#ifdef SCREEN_SHOTS
  Screen::longUserPress(); //TODO just for screensjjot
#endif

  // Always start on the first item
  changeScreen(SCREEN_SETTINGS, 0);
}

void MainScreen::longEjectPress()
{
  if (_selectedDevice == NO_DEVICE_SELECTED || _deviceMap == NULL)
  {
    return;
  }

  switch(_deviceMap->BrowseMethod)
  {
    case BROWSE_METHOD_IMDDIR:
      if ((doesDeviceHaveAnyCategoryFiles(_selectedDevice) == 0 && !_deviceMap->HasDirs))
      {
        _messageBox->setReturnScreen(SCREEN_MAIN);
        _messageBox->setText("-- Warning --", "No folders or", "categories...");
        changeScreen(MESSAGE_BOX, _selectedDevice);
      }
      else
      {
        changeScreen(SCREEN_BROWSE_TYPE, _selectedDevice); 
      }
      break;

    case BROWSE_METHOD_IMGX:
      _messageBox->setReturnScreen(SCREEN_MAIN);
      _messageBox->setText("-- Warning --", "No options", "for IMGx style");
      changeScreen(MESSAGE_BOX, _selectedDevice);
      break;

    case BROWSE_METHOD_USE_PREFIX:
      _messageBox->setReturnScreen(SCREEN_MAIN);
      _messageBox->setText("-- Warning --", "No options", "for prefix style");
      changeScreen(MESSAGE_BOX, _selectedDevice);
      break;

    case BROWSE_METHOD_NOT_BROWSABLE:
      _messageBox->setReturnScreen(SCREEN_MAIN);
      _messageBox->setText("-- Warning --", "Browsing not", "Supported...");
      changeScreen(MESSAGE_BOX, _selectedDevice);
      break;
  }
}

void MainScreen::rotaryChange(int direction)
{
  if (_selectedDevice == NO_DEVICE_SELECTED) // there aren't any, so just return (it would have been set to something other than -1 if there were)
  {
    return;
  }
  
  int i;
  bool found = false;

  if (direction == 1)
  {
    // Find next valid scsi id
    for (i = _selectedDevice + 1; i < S2S_MAX_TARGETS; i++)
    {
      if (g_devices[i].Active)
      {
        _selectedDevice = i;
        found = true;
        break;
      }
    }
    if (!found)
    {
      for (i = 0; i < _selectedDevice; i++)
      {
        if (g_devices[i].Active)
        {
          _selectedDevice = i;
          found = true;
          break;
        }
      }
    }
  }
  else // dir -1
  {
    // Find next valid scsi id
    for (i=_selectedDevice - 1; i >=0; i--)
    {
      if (g_devices[i].Active)
      {
        _selectedDevice = i;
        found = true;
        break;
      }
    }
    if (!found)
    {
      for (i = S2S_MAX_TARGETS - 1; i >= _selectedDevice; i--)
      {
        if (g_devices[i].Active)
        {
          _selectedDevice = i;
          found = true;
          break;
        }
      }
    }
  }

  if (found)
  {
    _deviceMap = &g_devices[_selectedDevice];
    forceDraw();
  }
}

void MainScreen::drawSCSIItem(int x, int y, int index)
{
  DeviceMap *map = &g_devices[index];

  _display->setCursor(x+10, y+2);             
  _display->print((int)index); 

  if (_selectedDevice == index)
  {
    _display->drawBitmap(x, y+1, icon_select, 8,8, WHITE);
  }

  if (map->Active)
  {
    const uint8_t *deviceIcon = getIconForType(map->DeviceType, true);
    _display->drawBitmap(x+36, y, deviceIcon, 12,12, WHITE);

    if (map->IsRom)
    {
      _display->drawBitmap(x+51, y, icon_rom, 12,12, WHITE);  
    }
    else if (map->IsRaw)
    {
      _display->drawBitmap(x+51, y, icon_raw, 12,12, WHITE);  
    }

    _display->drawBitmap(x+22, y, icon_ledon, 12,12, WHITE);
    
  }
  else
  {
    _display->drawBitmap(x+22, y, icon_ledoff, 12,12, WHITE);
  }
}

void MainScreen::drawCompact(int deviceOffset)
{
  int i;
  for (i = 0; i < DEVICES_PER_PAGE && i + deviceOffset < S2S_MAX_TARGETS; i++)
  {
    int x = (i % COMPACT_DEVICES_PER_ROW) * COMPACT_CELL_WIDTH;
    int y = (i / COMPACT_DEVICES_PER_ROW) * COMPACT_CELL_HEIGHT;
    drawCompactSCSIItem(x, y, i + deviceOffset);
  }

  // No page number on 16 ID boards, the IDs in the grid show which page it is
  _display->drawBitmap(COMPACT_COLUMN_X + 2, 2, g_sdAvailable ? icon_sd : icon_nosd, 12, 12, WHITE);
}

void MainScreen::drawCompactSCSIItem(int x, int y, int index)
{
  DeviceMap *map = &g_devices[index];

  // The selected device is drawn inverted
  uint16_t color = WHITE;
  if (_selectedDevice == index)
  {
    _display->fillRoundRect(x, y, COMPACT_CELL_WIDTH - 1, COMPACT_CELL_HEIGHT, 3, WHITE);
    color = BLACK;
  }

  char id[8];
  itoa(index, id, 10);
  _display->setTextColor(color);
  _display->setCursor(x + 2, y + 4);
  _display->print(id);
  _display->setTextColor(WHITE);

  int iconX = x + 3 + strlen(id) * 6;
  if (map->Active)
  {
    _display->drawBitmap(iconX, y + 2, getIconForType(map->DeviceType, true), 12, 12, color);

    // Small ROM drive or raw marker, when it fits in the cell
    int markerX = iconX + 13;
    if (markerX + 5 < x + COMPACT_CELL_WIDTH)
    {
      if (map->IsRom)
      {
        _display->drawBitmap(markerX, y + 4, icon_rom_small, 5, 7, color);
      }
      else if (map->IsRaw)
      {
        _display->drawBitmap(markerX, y + 4, icon_raw_small, 5, 7, color);
      }
    }
  }
  else
  {
    _display->drawBitmap(iconX, y + 2, icon_ledoff, 12, 12, color);
  }
}

#endif