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

#include "InitiatorMainScreen.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_disk.h"

void InitiatorMainScreen::init(int index)
{
  Screen::init(index);

  _scsiId = index;

  // Init the scroller

  // Set the scroller text
}

#define IDS_SHOWN 8
#define DBG_BOX_WIDTH (3 * 6 - 1 + 2)   // inverted "DBG" with a column of padding each side
#define DBG_BOX_HEIGHT 9

// IDs on 128x32 are one character, in hex: 0 to 9 then A to F on a wide bus
static void idText(int index, char *text)
{
  text[0] = scsiEncodeID(index);
  text[1] = '\0';
}

// While debug logging is on, the ID being scanned shows an inverted DBG in place of the scanning
// icon, with the B where the icon would be, or as near as it fits after the ID
void InitiatorMainScreen::drawDebugScanning(int iconX, int textY, int minX)
{
  // The middle of the B is 9 columns into the box, the middle of the 12 px icon 6
  int boxX = iconX + 6 - 9;
  if (boxX < minX)
  {
    boxX = minX;
  }
  _display->fillRect(boxX, textY - 1, DBG_BOX_WIDTH, DBG_BOX_HEIGHT, WHITE);
  _display->setTextColor(BLACK);
  _display->setCursor(boxX + 1, textY);
  _display->print(F("DBG"));
  _display->setTextColor(WHITE);
}

int InitiatorMainScreen::firstShownId()
{
  // Follows the ID being scanned, and stays put while none is
  for (int i = 0; i < S2S_MAX_TARGETS; i++)
  {
    if (g_devices[i].InitiatorDriveStatus == INITIATOR_DRIVE_PROBING)
    {
      _firstId = (i / IDS_SHOWN) * IDS_SHOWN;
      break;
    }
  }
  if (_firstId + IDS_SHOWN > S2S_MAX_TARGETS)
  {
    _firstId = 0;
  }
  return _firstId;
}

void InitiatorMainScreen::draw()
{
  int firstId = firstShownId();

  if (isCompact())
  {
    // No room for the title, the devices fill the display as a 4 x 2 grid
    int i;
    for (i = 0; i < IDS_SHOWN; i++)
    {
      drawCompactSCSIItem((i % 4) * 32, (i / 4) * 16, firstId + i);
    }
    return;
  }

  _display->setCursor(0,0);
  _display->print(F("Initiator Scanning..."));
  _display->drawLine(0,10,127,10, 1);

  int yOffset = 13;
  int xOffset = 0;

  int i;
  for (i=0;i<IDS_SHOWN;i++)
  {
    if (i == 4)
    {
      xOffset = 64;
      yOffset = 12;
    }

    drawSCSIItem(xOffset, yOffset, firstId + i);

    yOffset+=13;
  }

  return;

  _display->setCursor(0,0);             
  _display->print(F("Scanning..."));
  _display->drawLine(0,10,127,10, 1);
}


void InitiatorMainScreen::tick()
{
  if (g_initiatorMessageToProcess)
  {
    g_initiatorMessageToProcess = false;
    forceDraw();
  }
  
  Screen::tick();

#ifdef SCREEN_SHOTS
    saveScreenShot();
#endif 

}

void InitiatorMainScreen::drawSCSIItem(int x, int y, int index)
{
  DeviceMap *map = &g_devices[index];

  // In decimal here, there's room for two digits
  char id[4];
  itoa(index, id, 10);
  _display->setCursor(x+10, y+1);
  _display->print(id);

  bool showType = false;

  switch(map->InitiatorDriveStatus)
  {
    case INITIATOR_DRIVE_UNKNOWN:
      _display->drawBitmap(x+25, y, icon_question, 12,12, WHITE);
      break;

    case INITIATOR_DRIVE_PROBING:
      if (g_log_debug)
      {
        drawDebugScanning(x+25, y+1, x+10+(int)strlen(id)*6+1);
      }
      else
      {
        _display->drawBitmap(x+25, y, icon_scanning, 12,12, WHITE);
      }
      break;

    case INITIATOR_DRIVE_SCANNED:
      _display->drawBitmap(x+25, y, icon_ledoff, 12,12, WHITE);
      break;


    case INITIATOR_DRIVE_CLONABLE:
      _display->drawBitmap(x+25, y, icon_ledsemi, 12,12, WHITE);
      showType = true;
      break;
    
    case INITIATOR_DRIVE_CLONED:
      _display->drawBitmap(x+25, y, icon_ledon, 12,12, WHITE);
      showType = true;
      break;

    case INITIATOR_DRIVE_HOST:
      _display->drawBitmap(x+25, y, icon_host, 12,12, WHITE);
      break;
  }

  if (showType)
  {
    const uint8_t *deviceIcon = getIconForType(map->DeviceType, true);
    _display->drawBitmap(x+43, y, deviceIcon, 12,12, WHITE);
  }
}

const uint8_t *InitiatorMainScreen::getStatusIcon(DeviceMap *map)
{
  switch(map->InitiatorDriveStatus)
  {
    case INITIATOR_DRIVE_PROBING:
      return icon_scanning;

    case INITIATOR_DRIVE_SCANNED:
      return icon_ledoff;

    case INITIATOR_DRIVE_CLONABLE:
      return icon_ledsemi;

    case INITIATOR_DRIVE_CLONED:
      return icon_ledon;

    case INITIATOR_DRIVE_HOST:
      return icon_host;

    case INITIATOR_DRIVE_UNKNOWN:
    default:
      return icon_question;
  }
}

void InitiatorMainScreen::drawCompactSCSIItem(int x, int y, int index)
{
  DeviceMap *map = &g_devices[index];

  char id[2];
  idText(index, id);
  _display->setCursor(x + 1, y + 4);
  _display->print(id);

  if (map->InitiatorDriveStatus == INITIATOR_DRIVE_PROBING && g_log_debug)
  {
    // After the ID with a black column between them
    drawDebugScanning(x + 6, y + 4, x + 1 + 6 + 1);
    return;
  }

  // Unlike the other status icons, the host icon has no blank columns on its left
  const uint8_t *statusIcon = getStatusIcon(map);
  _display->drawBitmap(x + (statusIcon == icon_host ? 8 : 6), y + 2, statusIcon, 12, 12, WHITE);

  if (map->InitiatorDriveStatus == INITIATOR_DRIVE_CLONABLE || map->InitiatorDriveStatus == INITIATOR_DRIVE_CLONED)
  {
    _display->drawBitmap(x + 18, y + 2, getIconForType(map->DeviceType, true), 12, 12, WHITE);
  }
}

#endif