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

#include "DeviceScreen.h"
#include "MenuScreen.h"
#include "ScreenSaver.h"
#include "ZuluSCSI_log.h"

// The image name is in ImageNameRows: double size, and normal size on the row below it
#define INFO_DBG_PAD 1   // around the inverted DBG label at the start of the normal size row
#define INFO_DBG_GAP 3   // between the label and the name

// 128x64 layout
#define INFO_NAME_Y 14
#define INFO_NAME_SMALL_Y 30
#define INFO_STATE_Y 42
#define INFO_BAR_Y 54

// 128x32 layout. No room for the state, the action bar shows Insert when the media is ejected.
#define INFO_COMPACT_NAME_Y 0
#define INFO_COMPACT_NAME_SMALL_Y 16
#define INFO_COMPACT_BAR_Y 24

// Action bar: the actions, centred, with the selected one inverted, and a hamburger icon last
// that opens the menu. An inverted action has a column of padding each side and needs a black
// column past that, so actions are between INFO_BAR_MIN_GAP and INFO_BAR_MAX_GAP blank columns
// apart, as fits.
#define INFO_BAR_PAD 1
#define INFO_BAR_MIN_GAP 3
#define INFO_BAR_MAX_GAP 7
#define INFO_MENU_ICON_WIDTH 7   // three lines, as tall as a character

enum
{
  INFO_MENU_BROWSE,
  INFO_MENU_MAP,
  INFO_MENU_DETAILS,
  INFO_MENU_CLOSE,
  INFO_MENU_SCREENSAVER,
  INFO_MENU_SETTINGS
};

void DeviceScreen::init(int index)
{
  Screen::init(index);

  // Returning here after an image was loaded from a browser, or it was changed some other way
  applyPendingImageLoad();
  syncDeviceImage(index);

  _scsiId = index;

  // The image name is moved along by tick(), not by a scroller
  initScrollers(0);
  // The 128x64 title has the SCSI ID and device type, so there the name loops round without them
  _name.setId(isCompact() ? index : -1);
  _name.reset();
  _lastEjected = deviceIsEjected(index);

  buildActionBar();
  _barSelected = 0;
}

const char *DeviceScreen::imageName()
{
  DeviceMap &map = g_devices[_scsiId];
  return map.LoadedObject[0] != '\0' ? map.LoadedObject : "(no image)";
}

void DeviceScreen::drawImageName(int y, int smallY)
{
  // With debug logging on, an inverted DBG label stays at the start of the normal size row,
  // and the name follows it
  int smallX = 0;
  if (g_log_debug)
  {
    const char *label = "DBG";
    int labelW = strlen(label) * 6 - 1 + 2 * INFO_DBG_PAD;
    _display->fillRect(0, smallY, labelW, 8, WHITE);
    _display->setTextColor(BLACK);
    _display->setCursor(INFO_DBG_PAD, smallY);
    _display->print(label);
    _display->setTextColor(WHITE);
    smallX = labelW + INFO_DBG_GAP;
  }

  const uint8_t *icon = isCompact() ? getIconForType(g_devices[_scsiId].DeviceType, true) : NULL;
  _name.draw(imageName(), icon, y, smallY, smallX);
}

void DeviceScreen::tick()
{
  // The image can change while this is showing, e.g. from the eject button or the web UI
  if (syncDeviceImage(_scsiId))
  {
    _name.reset();
    buildActionBar();
    if (_barSelected >= _barCount)
    {
      _barSelected = 0;
    }
    forceDraw();
  }

  // The state and the action bar change when the media is ejected or inserted
  bool ejected = deviceIsEjected(_scsiId);
  if (ejected != _lastEjected)
  {
    _lastEjected = ejected;
    forceDraw();
  }

  // Move the name along a character
  if (_name.tick(imageName()))
  {
    forceDraw();
  }

  Screen::tick();
}

void DeviceScreen::buildActionBar()
{
  _barCount = 0;
  if (isDeviceBrowsable(_scsiId))
  {
    _barActions[_barCount++] = BAR_BROWSE;
  }
  if (g_devices[_scsiId].IsRemovable)
  {
    _barActions[_barCount++] = BAR_EJECT_INSERT;
  }
  _barActions[_barCount++] = BAR_INFO;
  _barActions[_barCount++] = BAR_MAP;
  _barActions[_barCount++] = BAR_MENU;
}

const char *DeviceScreen::barLabel(int action)
{
  switch (action)
  {
    case BAR_BROWSE:
      return "Browse";
    case BAR_EJECT_INSERT:
      return deviceIsEjected(_scsiId) ? "Ins" : "Ejt";
    case BAR_MAP:
      return "Map";
    case BAR_MENU:
      return NULL;     // the hamburger icon
    default:
      return "Info";   // the info pages
  }
}

void DeviceScreen::draw()
{
  if (isCompact())
  {
    drawImageName(INFO_COMPACT_NAME_Y, INFO_COMPACT_NAME_SMALL_Y);
    drawActionBar(INFO_COMPACT_BAR_Y);
    return;
  }

  drawHeader();
  drawImageName(INFO_NAME_Y, INFO_NAME_SMALL_Y);
  drawState(INFO_STATE_Y);
  drawActionBar(INFO_BAR_Y);
}

// Short device type names for the 128x64 title
static const char *shortTypeName(S2S_CFG_TYPE type)
{
  switch (type)
  {
    case S2S_CFG_FIXED:
      return "HDD";
    case S2S_CFG_OPTICAL:
      return "CD";
    case S2S_CFG_FLOPPY_14MB:
      return "FDD";
    case S2S_CFG_MO:
      return "MO";
    case S2S_CFG_ZIP100:
      return "ZIP";
    case S2S_CFG_JAZ1GB:
      return "JAZ";
    case S2S_CFG_REMOVABLE:
      return "REM";
    case S2S_CFG_SEQUENTIAL:
      return "TAPE";
    case S2S_CFG_NETWORK:
      return "WiFi";
    case S2S_CFG_AMIGAWIFI:
      return "AmigaWiFi";
    case S2S_CFG_AUDIO:
      return "AUDIO";
    default:
      return "?";
  }
}

void DeviceScreen::drawHeader()
{
  DeviceMap &map = g_devices[_scsiId];

  // The ROM drive and raw icons are on the right, the SCSI ID and device icon go round with the
  // image name
  int right = _display->width() - (map.IsRaw ? 14 : 0) - (map.IsRom ? 14 : 0);

  // e.g. "Device 3 - CD", without the spaces round the dash if that's too long
  char title[32];
  const char *type = shortTypeName(map.DeviceType);
  snprintf(title, sizeof(title), "Device %d - %s", _scsiId, type);
  if (textWidth(title) - 1 > right)
  {
    snprintf(title, sizeof(title), "Device %d-%s", _scsiId, type);
  }
  _display->setCursor(0, 0);
  _display->print(title);

  int x = _display->width() - 12;
  if (map.IsRaw)
  {
    _display->drawBitmap(x, 0, icon_raw, 12, 12, WHITE);
    x -= 14;
  }
  if (map.IsRom)
  {
    _display->drawBitmap(x, 0, icon_rom, 12, 12, WHITE);
    x -= 14;
  }
  _display->drawLine(0, 10, x + 11, 10, WHITE);
}

void DeviceScreen::drawState(int y)
{
  DeviceMap &map = g_devices[_scsiId];

  _display->setCursor(0, y);
  if (deviceIsEjected(_scsiId))
  {
    _display->print(F("[Ejected]"));
  }
  else if (map.NavObjectType == NAV_OBJECT_CUE || map.NavObjectType == NAV_OBJECT_CUE_SIMPLE)
  {
    _display->print(F("BinCue"));
  }
}

// Width of normal size text, without the blank column after its last character
static int glyphsWidth(const char *text)
{
  return strlen(text) * 6 - 1;
}

void DeviceScreen::drawActionBar(int y)
{
  if (_barCount <= 0)
  {
    return;
  }

  int room = _display->width() - 2 * INFO_BAR_PAD;
  int gaps = _barCount - 1;
  int labelsWidth = 0;
  for (int i = 0; i < _barCount; i++)
  {
    labelsWidth += barItemWidth(_barActions[i]);
  }

  // Spread the actions out when there is room, and centre them
  int gap = gaps > 0 ? (room - labelsWidth) / gaps : 0;
  if (gap < INFO_BAR_MIN_GAP)
  {
    gap = INFO_BAR_MIN_GAP;
  }
  else if (gap > INFO_BAR_MAX_GAP)
  {
    gap = INFO_BAR_MAX_GAP;
  }
  int barWidth = labelsWidth + gap * gaps;
  int x = barWidth < room ? INFO_BAR_PAD + (room - barWidth) / 2 : INFO_BAR_PAD;

  for (int i = 0; i < _barCount; i++)
  {
    const char *label = barLabel(_barActions[i]);
    int w = barItemWidth(_barActions[i]);
    uint16_t color = WHITE;
    if (i == _barSelected)
    {
      _display->fillRect(x - INFO_BAR_PAD, y, w + 2 * INFO_BAR_PAD, 8, WHITE);
      color = BLACK;
    }
    if (label != NULL)
    {
      _display->setTextColor(color);
      _display->setCursor(x, y);
      _display->print(label);
      _display->setTextColor(WHITE);
    }
    else
    {
      // The hamburger icon: three lines on the rows of a character's top, middle and bottom
      for (int line = 0; line < 3; line++)
      {
        _display->drawFastHLine(x, y + line * 3, INFO_MENU_ICON_WIDTH, color);
      }
    }
    x += w + gap;
  }
}

int DeviceScreen::barItemWidth(int action)
{
  const char *label = barLabel(action);
  return label != NULL ? glyphsWidth(label) : INFO_MENU_ICON_WIDTH;
}

void DeviceScreen::rotaryChange(int direction)
{
  if (_barCount <= 0)
  {
    return;
  }
  if (direction > 0)
  {
    _barSelected = (_barSelected + 1) % _barCount;
  }
  else if (direction < 0)
  {
    _barSelected = (_barSelected - 1 + _barCount) % _barCount;
  }

  // A long name also moves a character the same way, and waits a while before moving on its own again
  _name.step(imageName(), direction);
  forceDraw();
}

void DeviceScreen::shortRotaryPress()
{
  switch (_barActions[_barSelected])
  {
    case BAR_BROWSE:
      browseDevice(_scsiId, SCREEN_INFO);
      break;

    case BAR_EJECT_INSERT:
      if (deviceIsEjected(_scsiId))
      {
        insertDevice(_scsiId, SCREEN_INFO);
      }
      else
      {
        ejectDevice(_scsiId, SCREEN_INFO);
      }
      break;

    case BAR_MAP:
      changeScreen(SCREEN_MAIN, _scsiId);
      break;

    case BAR_INFO:
      showDeviceDetails(_scsiId);
      break;

    case BAR_MENU:
      shortUserPress();
      break;
  }
}

void DeviceScreen::shortEjectPress()
{
  if (g_devices[_scsiId].IsRemovable)
  {
    showEjectMenu(_scsiId, SCREEN_INFO);
  }
  else
  {
    showMessage("-- Warning --", "Eject not", "Supported...", SCREEN_INFO, _scsiId);
  }
}

void DeviceScreen::shortUserPress()
{
  _menuCount = 0;
  if (isDeviceBrowsable(_scsiId))
  {
    _menuItems[_menuCount] = "Browse";
    _menuActions[_menuCount++] = INFO_MENU_BROWSE;
  }
  _menuItems[_menuCount] = "Map";
  _menuActions[_menuCount++] = INFO_MENU_MAP;
  _menuItems[_menuCount] = "Info";
  _menuActions[_menuCount++] = INFO_MENU_DETAILS;
  _menuItems[_menuCount] = "Close";
  _menuActions[_menuCount++] = INFO_MENU_CLOSE;
  _menuItems[_menuCount] = "Screensaver";
  _menuActions[_menuCount++] = INFO_MENU_SCREENSAVER;
  _menuItems[_menuCount] = "Settings";
  _menuActions[_menuCount++] = INFO_MENU_SETTINGS;

  showMenu(0, "Menu", _menuItems, _menuCount, SCREEN_INFO, _scsiId, &DeviceScreen::onMenuAction, this);
}

void DeviceScreen::onMenuAction(void *ctx, int menuId, int selected)
{
  DeviceScreen *self = (DeviceScreen *)ctx;
  if (selected < 0 || selected >= self->_menuCount)
  {
    return;
  }

  int id = self->_scsiId;
  switch (self->_menuActions[selected])
  {
    case INFO_MENU_BROWSE:
      browseDevice(id, SCREEN_INFO);
      break;

    case INFO_MENU_MAP:
      changeScreen(SCREEN_MAIN, id);
      break;

    case INFO_MENU_DETAILS:
      showDeviceDetails(id);
      break;

    case INFO_MENU_SCREENSAVER:
      requestScreenSaverNow();
      break;

    case INFO_MENU_SETTINGS:
      changeScreen(SCREEN_SETTINGS, id);
      break;

    case INFO_MENU_CLOSE:
    default:
      break;
  }
}

// Details pages: folder and size, inquiry data, geometry, then the bin/cue page for bin/cue images

static bool isCue(int deviceId)
{
  NAV_OBJECT_TYPE type = g_devices[deviceId].NavObjectType;
  return type == NAV_OBJECT_CUE || type == NAV_OBJECT_CUE_SIMPLE;
}

#define MAX_DETAILS_PAGES 4

static int detailsPages(int deviceId, SCREEN_TYPE *pages)
{
  int count = 0;
  pages[count++] = SCREEN_INFO_PAGE1;
  pages[count++] = SCREEN_INFO_PAGE2;
  pages[count++] = SCREEN_INFO_PAGE3;
  if (isCue(deviceId))
  {
    pages[count++] = SCREEN_INFO_PAGE4;
  }
  return count;
}

void showDeviceDetails(int deviceId)
{
  changeScreen(SCREEN_INFO_PAGE1, deviceId);
}

void changeDetailsPage(int deviceId, SCREEN_TYPE current, int direction)
{
  SCREEN_TYPE pages[MAX_DETAILS_PAGES];
  int count = detailsPages(deviceId, pages);
  int page = 0;
  for (int i = 0; i < count; i++)
  {
    if (pages[i] == current)
    {
      page = i;
    }
  }
  page = direction > 0 ? (page + 1) % count : (page - 1 + count) % count;
  changeScreen(pages[page], deviceId);
}

void detailsPage(int deviceId, SCREEN_TYPE current, int *page, int *count)
{
  SCREEN_TYPE pages[MAX_DETAILS_PAGES];
  *count = detailsPages(deviceId, pages);
  *page = 1;
  for (int i = 0; i < *count; i++)
  {
    if (pages[i] == current)
    {
      *page = i + 1;
    }
  }
}

#endif
