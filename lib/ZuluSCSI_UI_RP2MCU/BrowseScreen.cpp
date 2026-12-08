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

#include "BrowseScreen.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_disk.h"
#include "MessageBox.h"
#include "control_global.h"
#include "UISDNavigator.h"
#include "ZuluSCSI_settings.h"

void BrowseScreen::init(int index)
{
  Screen::init(index);
  setupBrowseScrollers();
  applyPendingImageLoad();
  bool imageChanged = syncDeviceImage(index);

  // Back from the menu or a message, stay in the same folder at the same item
  bool keep = keepPosition(index) && !imageChanged;

  _scsiId = index;
  _deviceMap = &g_devices[_scsiId];

  if (!keep)
  {
    setFolder(_deviceMap->Path, 0);

    // Start on the loaded image
    NAV_OBJECT_TYPE navObjectType;
    _currentObjectIndex = SDNavFindItemIndexByNameAndPath.FindItemByNameAndPath(_currentObjectPath, _deviceMap->LoadedObject, navObjectType);
    if (_currentObjectIndex == -1)
    {
      _currentObjectIndex = 0;
    }

    rebuildReturnStack();
  }

  skipBackEntry();
  updateItem();
}

// The positions of each parent folder, so ".." returns to the folder it came from
// e.g. ISO3/folder needs a stack of 1, where element 0 is the position of 'folder'
void BrowseScreen::rebuildReturnStack()
{
  _stackDepth = 0;

  bool done = false;
  char folderToCheck[MAX_PATH_LEN];
  char folderToLookFor[MAX_PATH_LEN];

  char *start = _currentObjectPath;
  while(!done)
  {
    char *firstSlash = strchr(start, (char)'/');

    NAV_OBJECT_TYPE navObjectType;

    if (firstSlash == NULL) // End of the list
    {
        done = true;
    }
    else
    {
        int len = (firstSlash - _currentObjectPath);
        strncpy(folderToCheck, _currentObjectPath, ((size_t)len));
        folderToCheck[len] = 0;
        start = firstSlash+1;

        char *secondSlash = strchr(start, (char)'/');
        if (secondSlash == NULL)
        {
          strcpy(folderToLookFor, firstSlash+1);
        }
        else
        {
          int len = (secondSlash - firstSlash)-1;
          strncpy(folderToLookFor, firstSlash+1, ((size_t)len));
          folderToLookFor[len] = 0;
        }
    }

    if (!done)
    {
      int index = SDNavFindItemIndexByNameAndPath.FindItemByNameAndPath(folderToCheck, folderToLookFor, navObjectType);
      if (navObjectType == NAV_OBJECT_DIR && _stackDepth < (int)(sizeof(_returnStack) / sizeof(_returnStack[0])))
      {
        _returnStack[_stackDepth++] = index;
      }
    }
  }
}

void BrowseScreen::sdCardStateChange(bool cardIsPresent)
{
  _stackDepth = 0;
  if (_deviceMap != NULL)
  {
    strcpy(_deviceMap->LoadedObject, "");
  }
}

int BrowseScreen::totalItems()
{
    return _totalObjects + (isCurrentFolderRoot()?0:1);
}

void BrowseScreen::loadCurrentItem()
{
    if (_currentObjectIndex < _totalObjects) // Object from disc
    {
        if (!SDNavItemByIndex.GetObjectByIndex(_currentObjectPath, _currentObjectIndex,  _currentObjectName, (size_t)MAX_PATH_LEN, _currentObjectType, _currentObjectSize, _currentObjectDisplayName))
        {
            logmsg("* ERROR - BrowseScreen::loadCurrentItem(). Couldnt get FindObjectByIndex: ", (int)_scsiId);
        }
        strcpy(_currentObjectDisplayName, _currentObjectName);
    }
    else
    {
        // The last item of a sub folder goes up a level
        strcpy(_currentObjectName, _back);
        strcpy(_currentObjectDisplayName, _currentObjectName);
        _currentObjectType = NAV_OBJECT_DIR;
        _currentObjectSize = 0;
    }
}

void BrowseScreen::selectCurrentItem()
{
    if (_currentObjectIndex < _totalObjects) // Object from disc
    {
        if (_currentObjectType != NAV_OBJECT_DIR)
        {
            loadSelectedImage();
            return;
        }

        int newPathLen = strlen(_currentObjectPath) + strlen(_currentObjectName) + 1;
        if ( newPathLen > (MAX_PATH_LEN-1))
        {
            showMessage("-- Warning --", "Filepath", "too long...", SCREEN_BROWSE, _scsiId);
            return;
        }

        // About to go into a dir, so save the position in the list at this level for when we return.
        if (_stackDepth < (int)(sizeof(_returnStack) / sizeof(_returnStack[0])))
        {
            _returnStack[_stackDepth++] = _currentObjectIndex;
        }

        strcpy(g_tmpFilepath, _currentObjectPath);
        strcat(g_tmpFilepath, "/");
        strcat(g_tmpFilepath, _currentObjectName);

        setFolder(g_tmpFilepath, 0);
    }
    else if (!isCurrentFolderRoot())
    {
        // ".." goes back up to the parent folder, at the folder that was entered
        char *slash = strrchr(_currentObjectPath, (char)'/');
        if (slash != NULL)
        {
            *slash = 0;
        }

        int returnIndex = 0;
        if (_stackDepth > 0)
        {
            returnIndex = _returnStack[--_stackDepth];
        }
        setFolder(_currentObjectPath, returnIndex);
    }

    updateItem();
    forceDraw();
}

void BrowseScreen::setFolder(char *folder, int initialFile)
{
  if (folder != _currentObjectPath)
  {
    strcpy(_currentObjectPath, folder);
  }
  _currentObjectIndex = initialFile;
  SDNavTotalFiles.TotalItems(_currentObjectPath, _totalObjects);
}

bool BrowseScreen::isCurrentFolderRoot()
{
    return strcmp(_currentObjectPath, _deviceMap->RootFolder) == 0;
}

void BrowseScreen::loadSelectedImage()
{
  if (_currentObjectType != NAV_OBJECT_DIR)
  {
      strcpy(g_tmpFilepath, _currentObjectPath);
      strcat(g_tmpFilepath, "/");
      strcat(g_tmpFilepath, _currentObjectName);

      logmsg("Loading Image file: ", g_tmpFilepath);

      // Like the ZuluControl-firmware UI, a loaded image returns to the Info screen
      haltUIUpdates();
      if (loadImageDeferred(_scsiId, g_tmpFilepath, SCREEN_INFO, _scsiId))
      {
        UpdateDeviceInfo(_scsiId, g_tmpFilepath, _currentObjectPath, _currentObjectName, _currentObjectType);
      }
  }
}

// Debug

void BrowseScreen::printStack()
{
  int i;
  logmsg("* STACK: size ", _stackDepth);
  for (i=0;i<_stackDepth;i++)
  {
    logmsg("  Item: ", i, "  val = ", _returnStack[i]);
  }
}

#endif
