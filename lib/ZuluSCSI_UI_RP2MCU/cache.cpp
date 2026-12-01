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

#include <scsi2sd.h>
#include "scsi.h"
#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_settings.h"

#include "MessageBox.h"
#include "cache.h"
#include "control_global.h"
#include "UISDNavigator.h"

extern SdFs SD;
FsFile g_fileHandle;
bool g_cacheActive;

int g_maxCount;
int g_currentID;
char g_tmpCacheFilepath[MAX_FILE_PATH];

// The cache files hold fixed size records: file name, folder, size, type and cue file
#define CACHE_RECORD_SIZE (MAX_PATH_LEN * 3 + sizeof(u_int64_t) + sizeof(NAV_OBJECT_TYPE))

// ".cache/cache<ID><cat>.dat", with the ID as one character, 0 to 9 then A to F, as a character
// past 9 like ':' isn't allowed in a file name. cat is '_' for the list of all the images,
// otherwise a category's code.
static void cacheFilePath(char *buffer, int scsiId, char cat)
{
    strcpy(buffer, ".cache/cache0_.dat");
    buffer[12] = scsiEncodeID(scsiId);
    buffer[13] = cat;
}

extern "C" bool doesDeviceHaveAnyCategoryFiles(int scsiId)
{
    int i;
    DeviceMap *deviceMap = &g_devices[scsiId];
    for (i=0;i<g_totalCategories[scsiId];i++)
    {
        if (deviceMap->TotalFilesInCategory[i] > 0)
        {
            return true;
        }
    }
    return false;
}

FsFile appendFile(const char*filenamne)
{
    FsVolume *vol = SD.vol();

    if (SD.exists(filenamne))
    {
        return vol->open(filenamne, O_RDWR | O_APPEND | O_AT_END);
    }
    return vol->open(filenamne, O_WRONLY | O_CREAT);
}

void fileCallback(int count, const char *file, const char *path, u_int64_t size, NAV_OBJECT_TYPE navObjectType, const char *cueFilename)
{
    DeviceMap *deviceMap = &g_devices[g_currentID];

    g_maxCount = count;

    char *lastOpen = strrchr(file, '{');
    char *lastClose = strrchr(file, '}');
    lastOpen+=1;

    if (lastOpen != NULL && lastClose != NULL)
    {
        while(lastOpen != lastClose)
        {
            int i;
            bool found = false;
            for (i=0;i<g_totalCategories[g_currentID];i++)
            {
                if (g_categoryCodeAndNames[g_currentID][i][0] == *lastOpen)
                {
                    deviceMap->TotalFilesInCategory[i]++;
                    
                    cacheFilePath(g_tmpFilepath, g_currentID, *lastOpen);

                    FsFile catHandle = appendFile(g_tmpFilepath);

                    catHandle.write((u_int8_t *)file, MAX_PATH_LEN);
                    catHandle.write((u_int8_t *)path, MAX_PATH_LEN);
                    catHandle.write((u_int8_t *)&size, sizeof(u_int64_t));

                    catHandle.write((u_int8_t *)&navObjectType, sizeof(NAV_OBJECT_TYPE));
                    catHandle.write((u_int8_t *)cueFilename, MAX_PATH_LEN);    

                    catHandle.close();
                    found = true;
                }
            }
            if (!found)
            {
                char disp[2];
                disp[0] = *lastOpen;
                disp[1] = 0;

                logmsg("Unmatched category in filename '", file, "': ", disp);
            }

            lastOpen++;
        }
    }
    g_fileHandle.write((u_int8_t *)file, MAX_PATH_LEN);
    g_fileHandle.write((u_int8_t *)path, MAX_PATH_LEN);
    g_fileHandle.write((u_int8_t *)&size, sizeof(u_int64_t));
    g_fileHandle.write((u_int8_t *)&navObjectType, sizeof(NAV_OBJECT_TYPE));
    g_fileHandle.write((u_int8_t *)cueFilename, MAX_PATH_LEN);    

}

void purgeCacheFolder()
{
    FsFile cacheFolder;
    FsFile file;
    if (!cacheFolder.open("/.cache")) 
    {
        logmsg("Couldn't open .cache folder");
        return;
    }

    while (file.openNext(&cacheFolder, O_RDONLY)) 
    {
        if (!file.isHidden()) 
        {
            if (!file.getName(g_tmpFilename, MAX_PATH_LEN))
            {
                logmsg("Failed top get filename in cahce folder");
            }
            else
            {
                strcpy(g_tmpFilepath, ".cache/");
                strcat(g_tmpFilepath, g_tmpFilename);

                bool res = SD.remove(g_tmpFilepath);
                if (res == 0)
                {
                    logmsg("Failed to purge file: ", g_tmpFilepath);
                }
            }
        }
        file.close();
    }
}

int GetIndexFromCategoryCode(int scsiId, char cat)
{
    int i;
    for (i=0; i<g_totalCategories[scsiId]; i++)
    {
        if (g_categoryCodeAndNames[scsiId][i][0] == cat)
        {
            return i;
        }
    }
    return -1;
}


extern "C" int findCacheFile(int scsiId, char cat, const char *searchFile, const char *searchPath)
{
    int total = 0;
    DeviceMap *deviceMap = &g_devices[scsiId];

    if (cat == '_')
    {
        total = deviceMap->TotalFlatFiles;
    }
    else
    {
        int catIndex  = GetIndexFromCategoryCode(scsiId, cat);
        total = deviceMap->TotalFilesInCategory[catIndex];
    }

    cacheFilePath(g_tmpCacheFilepath, scsiId, cat);

    FsVolume *vol = SD.vol();
    FsFile fHandle = vol->open(g_tmpCacheFilepath, O_RDONLY);

    int i;
    int blockSize = CACHE_RECORD_SIZE;

    char file[MAX_FILE_PATH];
    char path[MAX_FILE_PATH];

    for (i=0;i<total;i++)
    {
        int offset = blockSize * i;

        fHandle.seek(offset);

        fHandle.read(file, MAX_PATH_LEN);
        fHandle.read(path, MAX_PATH_LEN);
        
        if (strcmp(searchFile, file) == 0 && strcmp(searchPath, path) == 0)
        {
            fHandle.close();
            return i;
        }
    }

    fHandle.close();
    return -1;
}

extern "C" void getCacheFile(int scsiId, char cat, int index, char *file, char *path, u_int64_t &size, NAV_OBJECT_TYPE &type, char *cueFile)
{
    cacheFilePath(g_tmpCacheFilepath, scsiId, cat);

    FsVolume *vol = SD.vol();
    FsFile fHandle = vol->open(g_tmpCacheFilepath, O_RDONLY);

    int blockSize = CACHE_RECORD_SIZE;
    int offset = blockSize * index;

    fHandle.seek(offset);

    fHandle.read(file, MAX_PATH_LEN);
    fHandle.read(path, MAX_PATH_LEN);
    fHandle.read(&size, sizeof(u_int64_t));
    fHandle.read(&type, sizeof(NAV_OBJECT_TYPE));
    fHandle.read(cueFile, MAX_PATH_LEN);
    
    fHandle.close();
}

// Sorting the cache files alphabetically, with ControlBoardCacheAlphabetical

#define SORT_TEMP_A ".cache/sortA.tmp"
#define SORT_TEMP_B ".cache/sortB.tmp"
#define SORT_MAX_RUN 64   // records sorted in memory at a time, at most

// Alphabetical, ignoring case: by file name, then by folder
static int compareRecords(const uint8_t *a, const uint8_t *b)
{
    int result = strcasecmp((const char *)a, (const char *)b);
    if (result == 0)
    {
        result = strcasecmp((const char *)a + MAX_PATH_LEN, (const char *)b + MAX_PATH_LEN);
    }
    if (result == 0)
    {
        result = strcmp((const char *)a, (const char *)b);
    }
    return result;
}

static bool readRecord(FsFile &file, uint8_t *record)
{
    if (file.read(record, CACHE_RECORD_SIZE) != (int)CACHE_RECORD_SIZE)
    {
        return false;
    }
    // The name and folder are strings, make sure they end
    record[MAX_PATH_LEN - 1] = '\0';
    record[2 * MAX_PATH_LEN - 1] = '\0';
    return true;
}

/**
 * Sort a cache file alphabetically, on the SD card as there isn't the memory to hold it.
 * Runs of as many records as fit in the first half of the SCSI data buffer are sorted in memory
 * and written to a temporary file, then pairs of runs are merged between two temporary files
 * until there is one run, which replaces the cache file. The SCSI bus is free while the cache is
 * built, and the second half of the buffer is where the scan reads cue sheets.
 */
static void sortCacheFile(const char *path)
{
    FsVolume *vol = SD.vol();
    uint8_t *buffer = scsiDev.data;
    const uint32_t recordSize = CACHE_RECORD_SIZE;
    uint32_t perRun = (sizeof(scsiDev.data) / 2) / recordSize;
    if (perRun > SORT_MAX_RUN)
    {
        perRun = SORT_MAX_RUN;
    }
    if (perRun < 2)
    {
        return;
    }

    FsFile in = vol->open(path, O_RDONLY);
    if (!in)
    {
        return;
    }
    uint32_t count = in.fileSize() / recordSize;
    if (count < 2)
    {
        in.close();
        return;
    }

    // Runs sorted in memory
    FsFile out = vol->open(SORT_TEMP_A, O_WRONLY | O_CREAT | O_TRUNC);
    if (!out)
    {
        in.close();
        logmsg("Couldn't create ", SORT_TEMP_A, " to sort ", path);
        return;
    }
    uint8_t order[SORT_MAX_RUN];
    for (uint32_t start = 0; start < count; start += perRun)
    {
        uint32_t n = count - start < perRun ? count - start : perRun;
        for (uint32_t i = 0; i < n; i++)
        {
            readRecord(in, buffer + i * recordSize);
        }
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t j = i;
            while (j > 0 && compareRecords(buffer + order[j - 1] * recordSize, buffer + i * recordSize) > 0)
            {
                order[j] = order[j - 1];
                j--;
            }
            order[j] = i;
        }
        for (uint32_t i = 0; i < n; i++)
        {
            out.write(buffer + order[i] * recordSize, recordSize);
        }
        platform_reset_watchdog();
    }
    in.close();
    out.close();

    // Merge pairs of runs, back and forth between the temporary files, until there is one run
    const char *from = SORT_TEMP_A;
    const char *to = SORT_TEMP_B;
    uint8_t *recordA = buffer;
    uint8_t *recordB = buffer + recordSize;
    for (uint32_t run = perRun; run < count; run *= 2)
    {
        FsFile a = vol->open(from, O_RDONLY);
        FsFile b = vol->open(from, O_RDONLY);
        FsFile merged = vol->open(to, O_WRONLY | O_CREAT | O_TRUNC);
        if (!a || !b || !merged)
        {
            logmsg("Couldn't open the temporary files to sort ", path);
            a.close();
            b.close();
            merged.close();
            return;
        }
        for (uint32_t start = 0; start < count; start += 2 * run)
        {
            uint32_t leftA = count - start < run ? count - start : run;
            uint32_t startB = start + leftA;
            uint32_t leftB = count - startB < run ? count - startB : run;
            a.seekSet((uint64_t)start * recordSize);
            b.seekSet((uint64_t)startB * recordSize);
            bool haveA = leftA > 0 && readRecord(a, recordA);
            bool haveB = leftB > 0 && readRecord(b, recordB);
            while (haveA || haveB)
            {
                if (haveA && (!haveB || compareRecords(recordA, recordB) <= 0))
                {
                    merged.write(recordA, recordSize);
                    leftA--;
                    haveA = leftA > 0 && readRecord(a, recordA);
                }
                else
                {
                    merged.write(recordB, recordSize);
                    leftB--;
                    haveB = leftB > 0 && readRecord(b, recordB);
                }
            }
            platform_reset_watchdog();
        }
        a.close();
        b.close();
        merged.close();

        const char *swap = from;
        from = to;
        to = swap;
    }

    // The sorted records replace the cache file
    SD.remove(path);
    if (!SD.rename(from, path))
    {
        logmsg("Couldn't replace ", path, " with the sorted ", from);
    }
    SD.remove(to);
    dbgmsg("Sorted ", path, ", ", (int)count, " images");
}

// By setting this, there are implicitely no categories
void clearCacheData()
{
    int i;
    for (i = 0; i < S2S_MAX_TARGETS; i++)
    {
        DeviceMap *deviceMap = &g_devices[i];

        deviceMap->BrowseScreenType = SCREEN_BROWSETYPE_FOLDERS;
        deviceMap->TotalFlatFiles = 0;

        int j;
        for (j=0;j<g_totalCategories[i];j++)
        {
            deviceMap->TotalFilesInCategory[j] = 0;
        }

        g_totalCategories[i] = 0;  // blank categories as we don't need them
    }
}

void buildCache()
{
    _messageBox->setText("-- Busy --", "Building", "Cache...");
    changeScreen(MESSAGE_BOX, -1);
    _messageBox->tick(); // During boot, there is no loop, so manually trigger the tick, to draw the screen

    if (!SD.exists(".cache"))
    {
        bool res = SD.mkdir(".cache");
        if (res ==0)
        {
            logmsg("Failed to create cache folder");
        }
    }

    purgeCacheFolder();

    int i;
    for (i = 0; i < S2S_MAX_TARGETS; i++)
    {
        DeviceMap *deviceMap = &g_devices[i];

        g_currentID = i;
        deviceMap->BrowseScreenType = SCREEN_BROWSETYPE_FOLDERS;
        deviceMap->TotalFlatFiles = 0;

        int j;
        for (j=0;j<g_totalCategories[i];j++)
        {
            deviceMap->TotalFilesInCategory[j] = 0;
        }

        switch(deviceMap->BrowseMethod)
        {
            case BROWSE_METHOD_NOT_BROWSABLE:
                break;

            case BROWSE_METHOD_IMDDIR:
            {
                cacheFilePath(g_tmpFilepath, i, '_');
                g_fileHandle = appendFile(g_tmpFilepath);

                // The callback sets it to each image's index, so it stays -1 for no images
                g_maxCount = -1;
                bool hasDirs = false;
                SDNavScanFilesRecursive.ScanFilesRecursive(deviceMap->RootFolder, hasDirs, fileCallback);

                g_fileHandle.close();

                deviceMap->HasDirs = hasDirs;

                deviceMap->TotalFlatFiles = g_maxCount+1;

                // The list of all the images and each category's list, alphabetically
                if (g_scsi_settings.getSystem()->controlBoardCacheAlphabetical)
                {
                    cacheFilePath(g_tmpCacheFilepath, i, '_');
                    sortCacheFile(g_tmpCacheFilepath);
                    for (j = 0; j < g_totalCategories[i]; j++)
                    {
                        if (deviceMap->TotalFilesInCategory[j] > 1)
                        {
                            cacheFilePath(g_tmpCacheFilepath, i, g_categoryCodeAndNames[i][j][0]);
                            sortCacheFile(g_tmpCacheFilepath);
                        }
                    }
                }

                if (!deviceMap->HasDirs)
                {
                    // default to flat browser if no sub folders
                    deviceMap->BrowseScreenType = SCREEN_BROWSETYPE_FLAT;
                }
                break;
            }
            case BROWSE_METHOD_IMGX:
                // No caching needed
                break;

            case BROWSE_METHOD_USE_PREFIX:
                // Assumption: file will be in the root folder (Dir and Dir(0..9) appear broken)
                // TODO - not implemented yet but is it needed? would seem like a low number of images for this style?
                break;
        }
    }
}

#endif