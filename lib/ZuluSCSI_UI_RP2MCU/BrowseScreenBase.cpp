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

#include "BrowseScreenBase.h"
#include "UISettings.h"
#include "cache.h"
#include "control_global.h"

// 128x64 layout, same rows as the ZuluControl-firmware browse screen
#define BROWSE_ITEM_Y 16
#define BROWSE_FOLDER_Y 28
#define BROWSE_STATUS_Y 40
#define BROWSE_FOLDER_X 48 // after "Folder: "

// 128x32 layout, the SCSI ID and device icon are in the column on the right
#define BROWSE_COMPACT_FOLDER_Y 8
#define BROWSE_COMPACT_KIND_Y 16
#define BROWSE_COMPACT_STATUS_Y 24

enum
{
  BROWSE_MENU_SELECT,
  BROWSE_MENU_CLOSE,
  BROWSE_MENU_MAP,
  BROWSE_MENU_DEVICE,
  BROWSE_MENU_TYPE,
  BROWSE_MENU_SCROLL // + scroll step index
};

static const char *const s_scrollLabels[TOTAL_SCROLL_STEPS] = {"Scroll 1", "Scroll 10", "Scroll 50"};

bool BrowseScreenBase::keepPosition(int index)
{
  return index == _scsiId && (g_previousScreenType == SCREEN_MENU || g_previousScreenType == MESSAGE_BOX);
}

void BrowseScreenBase::setupBrowseScrollers()
{
  initScrollers(2);
  if (isCompact())
  {
    setupScroller(0, 0, 0, COMPACT_COLUMN_X, 8, 1);
    setupScroller(1, BROWSE_FOLDER_X, BROWSE_COMPACT_FOLDER_Y, COMPACT_COLUMN_X - BROWSE_FOLDER_X, 8, 1);
  }
  else
  {
    setupScroller(0, 0, BROWSE_ITEM_Y, _display->width(), 8, 1);
    setupScroller(1, BROWSE_FOLDER_X, BROWSE_FOLDER_Y, _display->width() - BROWSE_FOLDER_X, 8, 1);
  }
}

bool BrowseScreenBase::onBackEntry()
{
  return _currentObjectIndex >= totalItems();
}

void BrowseScreenBase::updateItem()
{
  if (onBackEntry())
  {
    setScrollerText(0, "");
    setScrollerText(1, "");
    return;
  }

  loadCurrentItem();
  setScrollerText(0, _currentObjectDisplayName);
  setScrollerText(1, _currentObjectPath[0] != '\0' ? _currentObjectPath : "/");
}

void BrowseScreenBase::skipBackEntry()
{
  if (onBackEntry() && totalItems() > 0)
  {
    _currentObjectIndex = 0;
  }
}

void BrowseScreenBase::drawBackEntry(int y, int rowStep, int bottomY, int right, const char *noun)
{
  int total = totalItems();
  char text[24];

  printCentered("Back to", right, y);
  printCentered("Device Screen", right, y + rowStep);
  snprintf(text, sizeof(text), "%d %s%s", total, noun, total == 1 ? "" : "s");
  printCentered(text, right, y + 2 * rowStep);

  // Turning left goes to the last item, right to the first
  drawSideTriangle(0, bottomY, false);
  snprintf(text, sizeof(text), "%d", total);
  _display->setCursor(TRIANGLE_HEIGHT + 2, bottomY);
  _display->print(text);

  int rightArrowX = right - TRIANGLE_HEIGHT - (right < _display->width() ? 2 : 0);
  drawSideTriangle(rightArrowX, bottomY, true);
  printRightAligned("1", rightArrowX - 1, bottomY);
}

void BrowseScreenBase::printCentered(const char *text, int width, int y)
{
  _display->setCursor((width - textWidth(text)) / 2, y);
  _display->print(text);
}

const char *BrowseScreenBase::itemSizeText()
{
  if (_currentObjectType == NAV_OBJECT_DIR)
  {
    return "Dir";
  }
  makeImageSizeStr(_currentObjectSize, _sizeBuffer);
  const char *size = _sizeBuffer;
  while (*size == ' ')
  {
    size++;
  }
  return size;
}

void BrowseScreenBase::printItemKind(int x, int y)
{
  _display->setCursor(x, y);
  if (_currentObjectType == NAV_OBJECT_CUE || _currentObjectType == NAV_OBJECT_CUE_SIMPLE)
  {
    _display->print(F("BinCue "));
  }
  _display->print(itemSizeText());
}

void BrowseScreenBase::draw()
{
  if (isCompact())
  {
    drawCompact();
    return;
  }

  char title[16];
  int step = getScrollStep();
  if (step > 1)
  {
    snprintf(title, sizeof(title), "Browse x%d", step);
  }
  else
  {
    strcpy(title, "Browse");
  }
  drawDeviceHeader(title, _scsiId, false);

  int total = totalItems();
  if (total == 0)
  {
    printCenteredText("No images", 28);
    return;
  }
  if (onBackEntry())
  {
    drawBackEntry(16, 10, 54, _display->width(), "item");
    return;
  }

  // Row BROWSE_ITEM_Y is the item name scroller
  _display->setCursor(0, BROWSE_FOLDER_Y);
  _display->print(F("Folder:"));

  printItemKind(0, BROWSE_STATUS_Y);

  char counter[24];
  snprintf(counter, sizeof(counter), "%d of %d", _currentObjectIndex + 1, total);
  printRightAligned(counter, _display->width(), BROWSE_STATUS_Y);
}

void BrowseScreenBase::drawCompact()
{
  int total = totalItems();
  if (total == 0)
  {
    printCentered("No images", COMPACT_COLUMN_X, 12);
  }
  else if (onBackEntry())
  {
    drawBackEntry(0, 8, 24, COMPACT_COLUMN_X, "item");
  }
  else
  {
    // Row 0 is the item name scroller
    _display->setCursor(0, BROWSE_COMPACT_FOLDER_Y);
    _display->print(F("Folder:"));

    printItemKind(0, BROWSE_COMPACT_KIND_Y);

    // No title row, so the scroll step goes beside the position
    int step = getScrollStep();
    if (step > 1)
    {
      _display->setCursor(0, BROWSE_COMPACT_STATUS_Y);
      _display->print("x");
      _display->print(step);
    }

    char counter[24];
    snprintf(counter, sizeof(counter), "%d of %d", _currentObjectIndex + 1, total);
    printRightAligned(counter, COMPACT_COLUMN_X, BROWSE_COMPACT_STATUS_Y);
  }

  drawCompactIdColumn(_scsiId, getIconForType(_deviceMap->DeviceType, true));
}

void BrowseScreenBase::rotaryChange(int direction)
{
  int total = totalItems();
  if (total <= 0)
  {
    return;
  }
  resetScrollerDelay();


  // The ring is [0, total], total being the "Back to Device Screen" entry. A big step that
  // would wrap past either end stops on that entry instead of skipping over it, and from that
  // entry the dial goes to the last item to the left and the first to the right, whatever the step.
  int step = getScrollStep();
  if (direction > 0)
  {
    if (_currentObjectIndex >= total)
    {
      _currentObjectIndex = 0;
    }
    else if (_currentObjectIndex + step >= total)
    {
      _currentObjectIndex = total;
    }
    else
    {
      _currentObjectIndex += step;
    }
  }
  else if (direction < 0)
  {
    if (_currentObjectIndex >= total)
    {
      _currentObjectIndex = total - 1;
    }
    else if (_currentObjectIndex - step < 0)
    {
      _currentObjectIndex = total;
    }
    else
    {
      _currentObjectIndex -= step;
    }
  }

  updateItem();
  forceDraw();
}

void BrowseScreenBase::shortRotaryPress()
{
  resetScrollerDelay();
  if (onBackEntry())
  {
    changeScreen(SCREEN_INFO, _scsiId);
  }
  else
  {
    selectCurrentItem();
  }
}

void BrowseScreenBase::shortEjectPress()
{
  // A big scroll step is reset first, then eject leaves
  if (getScrollStep() > 1)
  {
    setScrollStep(1);
    showMessage("-- Info --", "Scroll reset", "to 1", screenType(), _scsiId, 1000);
    return;
  }
  changeScreen(SCREEN_INFO, _scsiId);
}

void BrowseScreenBase::shortUserPress()
{
  int total = totalItems();
  _menuCount = 0;

  _menuItems[_menuCount] = "Select";
  _menuActions[_menuCount++] = BROWSE_MENU_SELECT;
  // A step bigger than the list is pointless, Scroll 1 is always offered
  for (int i = 0; i < TOTAL_SCROLL_STEPS; i++)
  {
    if (i == 0 || total >= scrollStepByIndex(i))
    {
      _menuItems[_menuCount] = s_scrollLabels[i];
      _menuActions[_menuCount++] = BROWSE_MENU_SCROLL + i;
    }
  }
  _menuItems[_menuCount] = "Close";
  _menuActions[_menuCount++] = BROWSE_MENU_CLOSE;
  _menuItems[_menuCount] = "Map";
  _menuActions[_menuCount++] = BROWSE_MENU_MAP;
  _menuItems[_menuCount] = "Device";
  _menuActions[_menuCount++] = BROWSE_MENU_DEVICE;
  if (hasBrowseTypes(_scsiId))
  {
    _menuItems[_menuCount] = "Browse Type";
    _menuActions[_menuCount++] = BROWSE_MENU_TYPE;
  }

  showMenu(0, "Browse Menu", _menuItems, _menuCount, screenType(), _scsiId, &BrowseScreenBase::onMenuAction, this);
}

void BrowseScreenBase::onMenuAction(void *ctx, int menuId, int selected)
{
  BrowseScreenBase *self = (BrowseScreenBase *)ctx;
  if (selected < 0 || selected >= self->_menuCount)
  {
    return;
  }

  int action = self->_menuActions[selected];
  switch (action)
  {
    case BROWSE_MENU_SELECT:
      self->shortRotaryPress();
      break;

    case BROWSE_MENU_MAP:
      changeScreen(SCREEN_MAIN, self->_scsiId);
      break;

    case BROWSE_MENU_DEVICE:
      changeScreen(SCREEN_INFO, self->_scsiId);
      break;

    case BROWSE_MENU_TYPE:
      showBrowseTypeMenu(self->_scsiId, self->screenType());
      break;

    case BROWSE_MENU_CLOSE:
      break;

    default:
      // Scroll steps, the menu returns to the browser at the same position
      setScrollStep(scrollStepByIndex(action - BROWSE_MENU_SCROLL));
      break;
  }
}

// Browse type menu

static struct
{
  int deviceId;
  char labels[MENU_MAX_ITEMS][20];
  const char *items[MENU_MAX_ITEMS];
  int types[MENU_MAX_ITEMS];
  int count;
} s_browseTypeMenu;

bool hasBrowseTypes(int deviceId)
{
  DeviceMap &map = g_devices[deviceId];
  return map.BrowseMethod == BROWSE_METHOD_IMDDIR && (map.HasDirs || doesDeviceHaveAnyCategoryFiles(deviceId));
}

static void onBrowseTypeMenu(void *ctx, int menuId, int selected)
{
  if (selected < 0 || selected >= s_browseTypeMenu.count)
  {
    return;
  }
  int deviceId = s_browseTypeMenu.deviceId;
  int type = s_browseTypeMenu.types[selected];
  g_devices[deviceId].BrowseScreenType = (SCREEN_BROWSETYPES)type;
  changeScreen(type == SCREEN_BROWSETYPE_FOLDERS ? SCREEN_BROWSE : SCREEN_BROWSE_FLAT, deviceId);
}

void showBrowseTypeMenu(int deviceId, SCREEN_TYPE returnScreen)
{
  DeviceMap &map = g_devices[deviceId];
  int n = 0;
  int current = 0;

  s_browseTypeMenu.deviceId = deviceId;
  if (map.HasDirs)
  {
    snprintf(s_browseTypeMenu.labels[n], sizeof(s_browseTypeMenu.labels[n]), "Folders");
    s_browseTypeMenu.types[n++] = SCREEN_BROWSETYPE_FOLDERS;
  }
  snprintf(s_browseTypeMenu.labels[n], sizeof(s_browseTypeMenu.labels[n]), "Flat (%d)", map.TotalFlatFiles);
  s_browseTypeMenu.types[n++] = SCREEN_BROWSETYPE_FLAT;

  // Category names start with their one letter code
  for (int cat = 0; cat < g_totalCategories[deviceId] && n < MENU_MAX_ITEMS; cat++)
  {
    snprintf(s_browseTypeMenu.labels[n], sizeof(s_browseTypeMenu.labels[n]), "%.10s (%d)",
             &g_categoryCodeAndNames[deviceId][cat][1], map.TotalFilesInCategory[cat]);
    s_browseTypeMenu.types[n++] = SCREEN_BROWSETYPE_CATEGORY + cat;
  }

  for (int i = 0; i < n; i++)
  {
    s_browseTypeMenu.items[i] = s_browseTypeMenu.labels[i];
    if (s_browseTypeMenu.types[i] == map.BrowseScreenType)
    {
      current = i;
    }
  }
  s_browseTypeMenu.count = n;

  showMenu(0, "Browse Type", s_browseTypeMenu.items, n, returnScreen, deviceId, onBrowseTypeMenu, NULL, -1, current);
}

#endif
