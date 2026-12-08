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
#include "MenuScreen.h"
#include "SplashScreen.h"
#include "ZuluSCSI_log.h"

#include "cache.h"

#define DEVICES_PER_PAGE 8
#define DEVICES_PER_COLUMN 4

// Compact layout: devices in a 4 x 2 grid, and in the column on the right the SD card status,
// an inverted D when debug logging is on, and an arrow to the other page of devices on a wide bus
#define COMPACT_DEVICES_PER_ROW 4
#define COMPACT_CELL_WIDTH 28
#define COMPACT_CELL_HEIGHT 16
#define COMPACT_SD_Y 0
#define COMPACT_DEBUG_Y 13
#define COMPACT_PAGE_ARROW_Y 24

#define NO_DEVICE_SELECTED -1

extern bool g_sdAvailable;

void MainScreen::init(int index)
{
  Screen::init(index);
  initScrollers(0);

  // Keep the device asked for, or the one already selected, as long as it is active
  if (index >= 0 && index < S2S_MAX_TARGETS && g_devices[index].Active)
  {
    _selectedDevice = index;
  }
  else if (_selectedDevice < 0 || _selectedDevice >= S2S_MAX_TARGETS || !g_devices[_selectedDevice].Active)
  {
    _selectedDevice = NO_DEVICE_SELECTED;
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
      if (g_devices[i].Active)
      {
        _selectedDevice = i;
        break;
      }
    }
  }

  _deviceMap = _selectedDevice != NO_DEVICE_SELECTED ? &g_devices[_selectedDevice] : NULL;
}

void MainScreen::findActiveDevices()
{
  _activeCount = 0;
  for (int i = 0; i < S2S_MAX_TARGETS; i++)
  {
    if (g_devices[i].Active)
    {
      _activeDevices[_activeCount++] = i;
    }
  }
}

void MainScreen::draw()
{
  findActiveDevices();

  int selectedRank = 0;
  for (int rank = 0; rank < _activeCount; rank++)
  {
    if (_activeDevices[rank] == _selectedDevice)
    {
      selectedRank = rank;
      break;
    }
  }
  int totalPages = _activeCount > 0 ? (_activeCount - 1) / DEVICES_PER_PAGE + 1 : 1;
  int page = selectedRank / DEVICES_PER_PAGE;
  int firstRank = page * DEVICES_PER_PAGE;

  if (isCompact())
  {
    drawCompact(firstRank, page, totalPages);
    return;
  }

  _display->setCursor(0,0);
  _display->print(F("SCSI Map ("));
  _display->print(page + 1);
  _display->print("/");
  _display->print(totalPages);
  _display->print(")");

  _display->drawLine(0,10,112,10, 1);
  _display->drawBitmap(115, 0, g_sdAvailable ? icon_sd : icon_nosd, 12,12, WHITE);
  if (g_log_debug)
  {
    drawDebugMark(115 - 2 - DEBUG_MARK_WIDTH, 0);
  }

  // Down the left column, then down the right
  for (int i = 0; i < DEVICES_PER_PAGE && firstRank + i < _activeCount; i++)
  {
    int x = (i / DEVICES_PER_COLUMN) * 64;
    int y = 13 + (i % DEVICES_PER_COLUMN) * 13;
    drawSCSIItem(x, y, _activeDevices[firstRank + i]);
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
  // The user button goes straight to browsing the selected device
  if (_selectedDevice == NO_DEVICE_SELECTED || _deviceMap == NULL)
  {
    return;
  }
  browseDevice(_selectedDevice, SCREEN_MAIN);
}

void MainScreen::shortEjectPress()
{
  // Ask first, pressing eject again confirms
  if (_selectedDevice == NO_DEVICE_SELECTED || _deviceMap == NULL)
  {
    return;
  }

  if (_deviceMap->IsRemovable)
  {
    showEjectMenu(_selectedDevice, SCREEN_MAIN);
  }
  else
  {
    showMessage("-- Warning --", "Eject not", "Supported...", SCREEN_MAIN, _selectedDevice);
  }
}

void MainScreen::longUserPress()
{
#ifdef SCREEN_SHOTS
  Screen::longUserPress(); //TODO just for screensjjot
#endif

  changeScreen(SCREEN_SETTINGS, _selectedDevice);
}

void MainScreen::longEjectPress()
{
  // Eject without asking
  if (_selectedDevice == NO_DEVICE_SELECTED || _deviceMap == NULL || !_deviceMap->IsRemovable)
  {
    return;
  }
  ejectDevice(_selectedDevice, SCREEN_MAIN);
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

  char id[4];
  itoa(index, id, 10);
  _display->setCursor(x+10, y+2);
  _display->print(id);

  if (_selectedDevice == index)
  {
    _display->drawBitmap(x, y+1, icon_select, 8,8, WHITE);
  }

  // The device icon after the ID, then the eject symbol while the media is ejected and the ROM
  // drive or raw icon
  int iconX = x + 10 + strlen(id) * 6 + 6;
  _display->drawBitmap(iconX, y, getIconForType(map->DeviceType, true), 12,12, WHITE);

  int nextX = iconX + 14;
  if (deviceIsEjected(index))
  {
    _display->drawBitmap(nextX, y, icon_eject, 12,12, WHITE);
    nextX += 14;
  }
  if (map->IsRom)
  {
    _display->drawBitmap(nextX, y, icon_rom, 12,12, WHITE);
  }
  else if (map->IsRaw)
  {
    _display->drawBitmap(nextX, y, icon_raw, 12,12, WHITE);
  }
}

// An inverted D, shown while debug logging is on
void MainScreen::drawDebugMark(int x, int y)
{
  _display->fillRect(x, y, DEBUG_MARK_WIDTH, DEBUG_MARK_HEIGHT, WHITE);
  _display->setTextColor(BLACK);
  _display->setCursor(x + 1, y + 1);
  _display->print('D');
  _display->setTextColor(WHITE);
}

void MainScreen::drawCompact(int firstRank, int page, int totalPages)
{
  for (int i = 0; i < DEVICES_PER_PAGE && firstRank + i < _activeCount; i++)
  {
    int x = (i % COMPACT_DEVICES_PER_ROW) * COMPACT_CELL_WIDTH;
    int y = (i / COMPACT_DEVICES_PER_ROW) * COMPACT_CELL_HEIGHT;
    drawCompactSCSIItem(x, y, _activeDevices[firstRank + i]);
  }

  int columnWidth = _display->width() - COMPACT_COLUMN_X;
  _display->drawBitmap(COMPACT_COLUMN_X + 2, COMPACT_SD_Y, g_sdAvailable ? icon_sd : icon_nosd, 12, 12, WHITE);

  if (g_log_debug)
  {
    drawDebugMark(COMPACT_COLUMN_X + (columnWidth - DEBUG_MARK_WIDTH) / 2, COMPACT_DEBUG_Y);
  }

  // No room for the page number. With more than a page of devices, which only a wide bus has,
  // an arrow points right to the devices after the first page, and left back from them.
  if (totalPages > 1)
  {
    drawSideTriangle(COMPACT_COLUMN_X + (columnWidth - TRIANGLE_HEIGHT) / 2, COMPACT_PAGE_ARROW_Y, page == 0);
  }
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

  // The eject symbol in place of the device icon while the media is ejected
  int iconX = x + 3 + strlen(id) * 6;
  const uint8_t *icon = deviceIsEjected(index) ? icon_eject : getIconForType(map->DeviceType, true);
  _display->drawBitmap(iconX, y + 2, icon, 12, 12, color);

  // Small ROM drive or raw marker, when it fits in the cell
  int markerX = iconX + 13;
  if (markerX + 5 < x + COMPACT_CELL_WIDTH)
  {
    const uint8_t *marker = NULL;
    if (map->IsRom)
    {
      marker = icon_rom_small;
    }
    else if (map->IsRaw)
    {
      marker = icon_raw_small;
    }
    if (marker != NULL)
    {
      _display->drawBitmap(markerX, y + 4, marker, 5, 7, color);
    }
  }
}

#endif
