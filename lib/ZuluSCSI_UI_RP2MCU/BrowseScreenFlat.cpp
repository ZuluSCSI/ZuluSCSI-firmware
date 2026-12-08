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

#include "BrowseScreenFlat.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_disk.h"
#include "MessageBox.h"

#include "cache.h"
#include "control_global.h"
#include "UISDNavigator.h"
#include "ZuluSCSI_settings.h"
#include "UISettings.h"

// 128x64 layout, the name rows where the Info screen has them
#define FLAT_NAME_Y 14
#define FLAT_NAME_SMALL_Y 30
#define FLAT_KIND_Y 42
#define FLAT_STATUS_Y 54

// 128x32 layout
#define FLAT_COMPACT_NAME_Y 0
#define FLAT_COMPACT_NAME_SMALL_Y 16
#define FLAT_COMPACT_STATUS_Y 24

void BrowseScreenFlat::initImgDir(int index)
{
  if (_deviceMap->BrowseScreenType == SCREEN_BROWSETYPE_FLAT) // Not a category screen (they are > 1)
  {
    if (g_cacheActive)
    {
      _totalObjects = _deviceMap->TotalFlatFiles;
      _catChar = '_';
    }
    else
    {
      _totalObjects = _deviceMap->TotalFlatFiles;
    }
  }
  else
  {
    // Note, if cache is not active, we can't get here as categoies will be empty
    int catCategory = _deviceMap->BrowseScreenType-SCREEN_BROWSETYPE_CATEGORY;
    _totalObjects = _deviceMap->TotalFilesInCategory[catCategory];
     
    _catChar = g_categoryCodeAndNames[_scsiId][catCategory][0];
  }

  // Find the index of the file 
  if (g_cacheActive)
  {
    _currentObjectIndex = findCacheFile(_scsiId, _catChar, _deviceMap->LoadedObject, _deviceMap->Path);
  }
  else
  {
    _currentObjectIndex = SDNavFindItemIndexByNameAndPathRecursive.FindItemIndexByNameAndPathRecursive(_deviceMap->RootFolder, _deviceMap->LoadedObject, _deviceMap->Path);
  }

  // If none was found, just select the first
  if (_currentObjectIndex == -1)
  {
    _currentObjectIndex = 0;
  }
  
}

void BrowseScreenFlat::initImgX(int index)
{
  _totalObjects = _deviceMap->MaxImgX;

  // Find the index of the file 
  int i;
  u_int64_t size;

  strcpy(_currentObjectPath, "");
  
  for (i=0;i<_totalObjects;i++)
  {
    getImgXByIndex(_scsiId, i, g_tmpFilename, MAX_PATH_LEN, size);

    if (strcmp(_deviceMap->Filename, g_tmpFilename) == 0)
    {
      _currentObjectIndex = i;
      break;
    }
  }
}

void BrowseScreenFlat::initPrefix(int index)
{
  char pre[4];
  strcpy(pre, typeToShortString(_deviceMap->DeviceType));
  pre[2] = scsiEncodeID(index);
  pre[3] = 0;

  if (SDNavTotalPrefixFiles.TotalItems(pre, _totalObjects))
  {
    // Find the index of the file 
    int i;
    u_int64_t size;

    strcpy(_currentObjectPath, "");
    
    for (i=0;i<_totalObjects;i++)
    {
      SDNavPrefixFileByIndex.GetFileByIndex(pre, i, g_tmpFilename, MAX_PATH_LEN, size);

      if (strcmp(_deviceMap->Filename, g_tmpFilename) == 0)
      {
        _currentObjectIndex = i;
        break;
      }
    }
  }
}

void BrowseScreenFlat::sdCardStateChange(bool cardIsPresent)
{
  _currntBrowseScreenType = -1;
  if (_deviceMap != NULL)
  {
    strcpy(_deviceMap->LoadedObject, "");
  }
}

void BrowseScreenFlat::init(int index)
{
  Screen::init(index);
  // The name is moved along by tick(), not by a scroller
  initScrollers(0);
  applyPendingImageLoad();
  bool imageChanged = syncDeviceImage(index);

  // Coming back to the same device and list keeps the position, otherwise start on the loaded image
  bool needToInit = imageChanged || _scsiId != index || _currntBrowseScreenType != g_devices[index].BrowseScreenType;

  _scsiId = index;
  _deviceMap = &g_devices[_scsiId];
  _currntBrowseScreenType = _deviceMap->BrowseScreenType;

  if (needToInit)
  {
    _currentObjectIndex = 0;

    switch(_deviceMap->BrowseMethod)
    {
      case BROWSE_METHOD_IMDDIR:
        initImgDir(index);
        break;

      case BROWSE_METHOD_IMGX:
        initImgX(index);
        break;

      case BROWSE_METHOD_USE_PREFIX:
        initPrefix(index);
        break;

      case BROWSE_METHOD_NOT_BROWSABLE:
        break;
    }
  }

  skipBackEntry();
  updateItem();
}

int BrowseScreenFlat::totalItems()
{
  return _totalObjects;
}

void BrowseScreenFlat::updateItem()
{
  if (!onBackEntry())
  {
    loadCurrentItem();
  }
  _name.reset();
}

void BrowseScreenFlat::tick()
{
  if (!onBackEntry() && _name.tick(_currentObjectDisplayName))
  {
    forceDraw();
  }
  Screen::tick();
}

void BrowseScreenFlat::drawTitle()
{
  _display->setCursor(0, 0);
  _display->print(F("Browse"));
  int step = getScrollStep();
  if (step > 1)
  {
    _display->print(F(" x"));
    _display->print(step);
  }
  _display->drawLine(0, 10, _display->width() - 1, 10, WHITE);
}

// The image's size on the left and its position in the list on the right, with the scroll
// step in front of the position when there's no title row for it
void BrowseScreenFlat::drawStatus(int y, bool showStep)
{
  const char *size = itemSizeText();
  _display->setCursor(0, y);
  _display->print(size);

  int step = showStep ? getScrollStep() : 1;
  char counter[32];
  for (int attempt = 0; attempt < 2; attempt++)
  {
    int n = step > 1 ? snprintf(counter, sizeof(counter), "x%d ", step) : 0;
    snprintf(counter + n, sizeof(counter) - n, attempt == 0 ? "%d of %d" : "%d/%d", _currentObjectIndex + 1, totalItems());
    if (textWidth(size) + 6 + textWidth(counter) <= _display->width())
    {
      break;
    }
  }
  printRightAligned(counter, _display->width(), y);
}

void BrowseScreenFlat::draw()
{
  bool compact = isCompact();
  if (!compact)
  {
    drawTitle();
  }

  if (totalItems() == 0)
  {
    printCenteredText("No images", compact ? 12 : 28);
    return;
  }
  if (onBackEntry())
  {
    if (compact)
    {
      drawBackEntry(0, 8, 24, _display->width(), "image");
    }
    else
    {
      drawBackEntry(16, 10, 54, _display->width(), "image");
    }
    return;
  }

  // Without the SCSI ID and device icon where the name loops round
  _name.draw(_currentObjectDisplayName, NULL,
             compact ? FLAT_COMPACT_NAME_Y : FLAT_NAME_Y, compact ? FLAT_COMPACT_NAME_SMALL_Y : FLAT_NAME_SMALL_Y);

  // No room for this on the compact layout
  if (!compact && (_currentObjectType == NAV_OBJECT_CUE || _currentObjectType == NAV_OBJECT_CUE_SIMPLE))
  {
    _display->setCursor(0, FLAT_KIND_Y);
    _display->print(F("BinCue"));
  }

  drawStatus(compact ? FLAT_COMPACT_STATUS_Y : FLAT_STATUS_Y, compact);
}

void BrowseScreenFlat::selectCurrentItem()
{
  loadSelectedImage();
}

void BrowseScreenFlat::loadCurrentItem()
{
  switch(_deviceMap->BrowseMethod)
  {
    case BROWSE_METHOD_IMDDIR:
      if (_currentObjectIndex < _totalObjects) // Object from disc
      {
          if (g_cacheActive)
          {
            getCacheFile(_scsiId, _catChar, _currentObjectIndex, _currentObjectName, _currentObjectPath, _currentObjectSize, _currentObjectType, _currentObjectDisplayName);     
          }
          else
          {
            SDNavFileByIndexRecursive.GetObjectByIndexRecursive(_deviceMap->RootFolder, _currentObjectIndex, _currentObjectName, _currentObjectPath, MAX_FILE_PATH, _currentObjectSize, _currentObjectType, _currentObjectDisplayName);
          }
          strcpy(_currentObjectDisplayName, _currentObjectName);
      }  
      break;

    case BROWSE_METHOD_IMGX:
      getImgXByIndex(_scsiId, _currentObjectIndex, _currentObjectName, MAX_PATH_LEN, _currentObjectSize);
      strcpy(_currentObjectDisplayName, _currentObjectName);
      _currentObjectType = NAV_OBJECT_FILE;
      break;

    case BROWSE_METHOD_USE_PREFIX:
    {
      char pre[4];
      strcpy(pre, typeToShortString(_deviceMap->DeviceType));
      pre[2] = scsiEncodeID(_scsiId);
      pre[3] = '\0';
      SDNavPrefixFileByIndex.GetFileByIndex(pre, _currentObjectIndex, _currentObjectName, MAX_PATH_LEN, _currentObjectSize);
      strcpy(_currentObjectDisplayName, _currentObjectName);
      _currentObjectType = NAV_OBJECT_FILE;
    } 
    case BROWSE_METHOD_NOT_BROWSABLE:
      break;
  }
}

void BrowseScreenFlat::loadSelectedImage()
{
  switch(_deviceMap->BrowseMethod)
  {
    case BROWSE_METHOD_IMDDIR:
      strcpy(g_tmpFilepath, _currentObjectPath);
      strcat(g_tmpFilepath, "/");
      strcat(g_tmpFilepath, _currentObjectName);

      haltUIUpdates();
      if (loadImageDeferred(_scsiId, g_tmpFilepath, SCREEN_INFO, _scsiId))
      {
        UpdateDeviceInfo(_scsiId, g_tmpFilepath, _currentObjectPath, _currentObjectName, _currentObjectType);
      }
      break;

    case BROWSE_METHOD_IMGX:
      strcpy(g_tmpFilepath, _currentObjectName);

      haltUIUpdates();
      if (loadImageDeferred(_scsiId, g_tmpFilepath, SCREEN_INFO, _scsiId))
      {
        // The images are in the root folder
        UpdateDeviceInfo(_scsiId, g_tmpFilepath, "", _currentObjectName, NAV_OBJECT_FILE);
      }
      break;

    case BROWSE_METHOD_USE_PREFIX:
      strcpy(g_tmpFilepath, _currentObjectName);

      haltUIUpdates();
      if (loadImageDeferred(_scsiId, g_tmpFilepath, SCREEN_INFO, _scsiId))
      {
        // The images are in the root folder
        UpdateDeviceInfo(_scsiId, g_tmpFilepath, "", _currentObjectName, NAV_OBJECT_FILE);
      }
      break;

    case BROWSE_METHOD_NOT_BROWSABLE:
      break;
  }
    
}

#endif