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

// Actions shared by several screens: messages, ejecting and inserting media,
// and opening the right browser for a device. Declared in control.h.

#if defined(CONTROL_BOARD)

#include "control.h"
#include "cache.h"
#include "MessageBox.h"
#include "UISettings.h"
#include <ZuluSCSI_control_api.h>

void showMessage(const char *title, const char *line1, const char *line2, SCREEN_TYPE screen, int deviceId, uint32_t autoClose_ms)
{
    _messageBox->setBlockingMode(false);
    _messageBox->setReturnScreen(screen);
    _messageBox->setText(title, line1, line2);
    changeScreen(MESSAGE_BOX, deviceId);
    if (autoClose_ms > 0)
    {
        deferredMessageBoxClose(autoClose_ms, screen, deviceId);
    }
}

bool deviceIsEjected(int deviceId)
{
    return g_devices[deviceId].IsRemovable && g_DiskImages[deviceId].ejected;
}

void ejectDevice(int deviceId, SCREEN_TYPE returnScreen)
{
    controlEjectMedia(deviceId);
    showMessage("-- Info --", "Ejecting...", "", returnScreen, deviceId, 1000);
}

void insertDevice(int deviceId, SCREEN_TYPE returnScreen)
{
    controlInsertMedia(deviceId);
    showMessage("-- Info --", "Inserting...", "", returnScreen, deviceId, 1000);
}

bool isDeviceBrowsable(int deviceId)
{
    return g_devices[deviceId].BrowseMethod != BROWSE_METHOD_NOT_BROWSABLE;
}

void browseDevice(int deviceId, SCREEN_TYPE returnScreen)
{
    DeviceMap &map = g_devices[deviceId];
    switch(map.BrowseMethod)
    {
        case BROWSE_METHOD_IMDDIR:
            if (map.HasDirs && ((g_cacheActive && map.BrowseScreenType == SCREEN_BROWSETYPE_FOLDERS) || !g_cacheActive))
            {
                changeScreen(SCREEN_BROWSE, deviceId);
            }
            else
            {
                changeScreen(SCREEN_BROWSE_FLAT, deviceId);
            }
            break;

        case BROWSE_METHOD_IMGX:
        case BROWSE_METHOD_USE_PREFIX:
            changeScreen(SCREEN_BROWSE_FLAT, deviceId);
            break;

        case BROWSE_METHOD_NOT_BROWSABLE:
            showMessage("-- Warning --", "Browsing not", "Supported...", returnScreen, deviceId);
            break;
    }
}

static int defaultScreenDevice()
{
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (g_devices[i].Active && g_devices[i].IsRemovable)
        {
            return i;
        }
    }
    return -1;
}

void defaultScreen(SCREEN_TYPE *screen, int *deviceId)
{
    int id = defaultScreenDevice();
    if (isSimpleDisplay())
    {
        // The only screen, it finds a device with an image folder itself
        *screen = SCREEN_SIMPLE;
        *deviceId = id >= 0 ? id : SCREEN_ID_OTHER;
        return;
    }
    *screen = id >= 0 ? SCREEN_INFO : SCREEN_MAIN;
    *deviceId = id >= 0 ? id : SCREEN_ID_NO_PREVIOUS;
}

void showDefaultScreen()
{
    SCREEN_TYPE screen;
    int id;
    defaultScreen(&screen, &id);
    changeScreen(screen, id);
}

void applyPendingImageLoad()
{
    if (g_pendingLoadComplete > -1)
    {
        // A load started from a browser has finished, so patch the device now
        patchDevice(g_pendingLoadComplete);
        g_pendingLoadComplete = -1;
    }
}

bool syncDeviceImage(int deviceId)
{
    DeviceMap &map = g_devices[deviceId];
    image_config_t &img = g_DiskImages[deviceId];

    // A load from a browser is patched when it finishes
    if (!map.Active || g_pendingLoadIndex != -1)
    {
        return false;
    }

    // The name a UI shows: the folder of a multi bin/cue set, otherwise the image file
    char name[MAX_PATH_LEN];
    bool ejected;
    if (!controlGetMediaStatus(deviceId, name, sizeof(name), &ejected))
    {
        return false;
    }
    if (strcmp(map.LoadedObject, name) == 0 && strcmp(map.Filename, img.current_image) == 0)
    {
        return false;
    }

    strcpy(map.LoadedObject, name);
    map.NavObjectType = img.is_multi_bin_cue() ? NAV_OBJECT_CUE : NAV_OBJECT_NONE;
    patchDevice(deviceId);
    return true;
}

#endif
