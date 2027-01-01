/**
 * SCSI2SD V6 - Copyright (C) 2013 Michael McMaster <michael@codesrc.com>
 * Portions Copyright (C) 2014 Doug Brown <doug@downtowndougbrown.com>
 * Portions Copyright (C) 2023-2026 Eric Helgeson <eric@bluescsi.com>
 * ZuluSCSI™ - Copyright (c) 2022-2026 Rabbit Hole Computing™
 *
 * This file is licensed under the GPL version 3 or any later version. 
 * It is derived from disk.c in SCSI2SD V6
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


// This file implements the main SCSI disk emulation and data streaming.
// It is derived from disk.c in SCSI2SD V6.

#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_settings.h"
#include "ZuluSCSI_blink.h"
#ifdef ENABLE_AUDIO_OUTPUT
#  include "ZuluSCSI_audio.h"
#endif
#include "ZuluSCSI_cdrom.h"
#include "ZuluSCSI_tape.h"
#include "ZuluSCSI_iotrace.h"
#include "custom_vendor_inquiry.h"
#include "ZuluSCSI_partition_table.h"
#include "ImageBackingStore.h"
#include "ROMDrive.h"
#include "vhd_support.h"
#include <new> // For placement new
#include "QuirksCheck.h"
#include <minIni.h>
#include <string.h>
#include <stdio.h>
#include <strings.h>
#include <assert.h>
#include <SdFat.h>

#include "ui.h"

extern "C" {
#include <scsi2sd_time.h>
#include <sd.h>
#include <mode.h>
}

#include "SDNavigator.h"
#include <ZuluSCSI_platform_config.h>
#ifdef PLATFORM_AS400
#include "as400_values.h"
#include "ZuluSCSI_sd_zero.h"
#include "ZuluSCSI_unmap.h"
#include "ZuluSCSI_gap_layout.h"
#endif

#ifndef PLATFORM_MAX_SCSI_SPEED
#define PLATFORM_MAX_SCSI_SPEED S2S_CFG_SPEED_ASYNC_50
#endif

// This can be overridden in platform file to set the size of the transfers
// used when reading from SCSI bus and writing to SD card.
// When SD card access is fast, these are usually better increased.
// If SD card access is roughly same speed as SCSI bus, these can be left at 512
#ifndef PLATFORM_OPTIMAL_MIN_SD_WRITE_SIZE
#define PLATFORM_OPTIMAL_MIN_SD_WRITE_SIZE 512
#endif

#ifndef PLATFORM_OPTIMAL_MAX_SD_WRITE_SIZE
#define PLATFORM_OPTIMAL_MAX_SD_WRITE_SIZE 1024
#endif

// Optimal size for the last write in a write request.
// This is often better a bit smaller than PLATFORM_OPTIMAL_SD_WRITE_SIZE
// to reduce the dead time between end of SCSI transfer and finishing of SD write.
#ifndef PLATFORM_OPTIMAL_LAST_SD_WRITE_SIZE
#define PLATFORM_OPTIMAL_LAST_SD_WRITE_SIZE 512
#endif

int8_t scsiParseId(const char scsi_id_text)
{
    if (scsi_id_text >= '0' && scsi_id_text <= '9')
        return scsi_id_text - '0';
    if (scsi_id_text >= 'A' && scsi_id_text <= 'F')
        return scsi_id_text - 'A' + 10;
    return -1;
}

#ifdef  DYNAMIC_SCSI_ID
// SCSI ID read from the GPIO I2C expander at boot. -1 = not available.
static int8_t g_dynamic_scsi_id = -1;

void scsiDiskSetDynamicId(int8_t id)
{
    g_dynamic_scsi_id = (id >= 0 && id < S2S_MAX_TARGETS) ? id : -1;
    if (g_dynamic_scsi_id >= 0)
        logmsg("Dynamic SCSI ID: ", (int)g_dynamic_scsi_id);
}

int8_t scsiDiskGetDynamicId()
{
    return g_dynamic_scsi_id;
}

bool scsiDiskHasDynamicDirs()
{
    static const char * const dirs[] = {
        "HDn", "CDn", "REn", "MOn", "TPn", "FDn", "ZPn", "JZn"
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
    {
        if (SD.exists(dirs[i]))
            return true;
    }
    return false;
}

bool scsiDiskHasDynamicIniImage()
{
    // Keys in [SCSIn] that name an image all by themselves. A section that
    // only carries setting overrides (Vendor, BlockSize, ...) is deliberately
    // not enough: those only matter once an 'n'-named file or directory has
    // been found, and that path resolves the ID lazily on its own. Querying
    // the expander for a section that cannot produce an image would make an
    // unmated SCA board wait in configDynamicScsiId() for nothing.
    static const char * const keys[] = {
        "Partition", "IMG0", "IMG00", "ImgDir"
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
    {
        if (ini_haskey(DYNAMIC_SCSI_INI_SECTION, keys[i], CONFIGFILE))
            return true;
    }
    return false;
}
#endif

char scsiEncodeID(const uint8_t scsi_id)
{
    if (scsi_id >= 0xA && scsi_id <= 0xF)
        return 'A' + (scsi_id - 0xA);
    else if (scsi_id >= 0 && scsi_id <= 9)
        return '0' + scsi_id;
    return '\0';
}

// One bit per SCSI ID, set once the ignored duplicate section has been logged
static uint16_t g_reported_duplicate_sections = 0;

void scsiResetIniSectionWarnings()
{
    g_reported_duplicate_sections = 0;
}

const char *scsiGetIniSection(const uint8_t scsi_id, char *buffer, size_t buffer_size)
{
    assert(buffer != NULL && buffer_size >= SCSI_INI_SECTION_SIZE);

    memcpy(buffer, "SCSI", 4);
    size_t len = 4;
    if (scsi_id >= 10)
        buffer[len++] = '0' + scsi_id / 10;
    buffer[len++] = '0' + scsi_id % 10;
    buffer[len] = '\0';

    if (scsi_id < 0xA || scsi_id > 0xF)
    {
        // IDs 0 to 9 have only one possible spelling, higher IDs do not exist
        return buffer;
    }

    // IDs 10 to 15 can also be written with a hexadecimal digit, e.g. [SCSIB] for ID 11.
    char legacy_section[SCSI_INI_SECTION_SIZE];
    memcpy(legacy_section, "SCSI", 4);
    legacy_section[4] = scsiEncodeID(scsi_id);
    legacy_section[5] = '\0';

    if (!ini_hassection(buffer, CONFIGFILE))
    {
        // No decimal section for this ID, fall back to the hexadecimal one
        memcpy(buffer, legacy_section, sizeof(legacy_section));
    }
    else if (ini_hassection(legacy_section, CONFIGFILE)
             && !(g_reported_duplicate_sections & (1 << scsi_id)))
    {
        g_reported_duplicate_sections |= (1 << scsi_id);
        logmsg("---- Using [", buffer, "] and ignoring [", legacy_section, "] as they both refer to SCSI ID: ", (int) scsi_id );
    }

    return buffer;
}

/************************************************/
/* ROM drive support (in microcontroller flash) */
/************************************************/

// Check if rom drive exists and activate it
bool scsiDiskActivateRomDrive()
{
#ifndef PLATFORM_HAS_ROM_DRIVE
    return false;
#else

    uint32_t maxsize = platform_get_romdrive_maxsize() - PLATFORM_ROMDRIVE_PAGE_SIZE;
    logmsg("-- Platform supports ROM drive up to ", (int)(maxsize / 1024), " kB");

    romdrive_hdr_t hdr = {};
    if (!romDriveCheckPresent(&hdr))
    {
        logmsg("---- ROM drive image not detected");
        return false;
    }

    if (ini_getbool("SCSI", "DisableROMDrive", 0, CONFIGFILE))
    {
        logmsg("---- ROM drive disabled in ini file, not enabling");
        return false;
    }

    long rom_scsi_id = ini_getl("SCSI", "ROMDriveSCSIID", -1, CONFIGFILE);
    if (rom_scsi_id >= 0 && rom_scsi_id <= S2S_MAX_TARGETS)
    {
        hdr.scsi_id = rom_scsi_id;
        logmsg("---- ROM drive SCSI id overriden in ini file, changed to ", (int)hdr.scsi_id);
    }

    if (s2s_getConfigById(hdr.scsi_id))
    {
        logmsg("---- ROM drive SCSI id ", (int)hdr.scsi_id, " is already in use, not enabling");
        return false;
    }

    logmsg("---- Activating ROM drive, SCSI id ", (int)hdr.scsi_id, " size ", (int)(hdr.imagesize / 1024), " kB");
    g_scsi_settings.initDevice(hdr.scsi_id, hdr.drivetype);
    bool status = scsiDiskOpenHDDImage(hdr.scsi_id, "ROM:", 0, hdr.blocksize, hdr.drivetype);

    if (!status)
    {
        logmsg("---- ROM drive activation failed");
        return false;
    }
    else
    {
        return true;
    }

#endif
}

bool scsiDiskTypeIsRemovable(S2S_CFG_TYPE type)
{
  switch (type)
  {
  case S2S_CFG_OPTICAL:
  case S2S_CFG_MO:
  case S2S_CFG_FLOPPY_14MB:
  case S2S_CFG_ZIP100:
  case S2S_CFG_JAZ:
  case S2S_CFG_REMOVABLE:
  case S2S_CFG_SEQUENTIAL:
    return true;
  default:
    return false;
  }
}

/***********************/
/* Image configuration */
/***********************/

extern SdFs SD;
extern bool g_sdcard_present;
SdDevice sdDev = {2, 256 * 1024 * 1024 * 2}; /* For SCSI2SD */

image_config_t g_DiskImages[S2S_MAX_TARGETS];

// Iomega Jaz: software protection of the cartridge, kept in RAM only (the real
// drive stores it on the cartridge). The copy in RAM is kept per SCSI ID outside
// of image_config_t, because that is cleared and filled again on every eject.
// State codes as used by the Iomega driver: 0 none, 2 write protected,
// 3 write protected with password, 5 read/write protected with password.
struct jaz_protection_t
{
    char imageName[MAX_FILE_PATH + 1]; // the protection belongs to this image
    uint8_t state;
    bool unlocked; // protection lifted until the next eject
    bool persistent; // can be saved in the VHD footer
    bool readSession; // state 5 just set: the mounted volume stays readable until eject
    uint8_t passwordLen;
    uint8_t password[32];
};
static jaz_protection_t g_jazProtection[S2S_MAX_TARGETS];
#define jazProt(img) (g_jazProtection[(img).scsiId & S2S_CFG_TARGET_ID_BITS])

// Drive model of an Iomega Jaz target: 0 = not decided yet, 1 = Jaz 1GB (J.83),
// 2 = Jaz 2GB (E.17). Like the hardware of a real drive it is fixed after the
// first image was loaded and stays until the next reboot, so a folder with
// images of different sizes does not change the drive.
static uint8_t g_jazModel[S2S_MAX_TARGETS];

extern "C"
int scsiDiskJazModelFor(int scsiId)
{
    int model = g_jazModel[scsiId & S2S_CFG_TARGET_ID_BITS];
    return model == 0 ? 2 : model; // the 2GB drive reads both disk sizes
}

// The protection of an image in the fixed VHD format is saved in the metadata block of
// its VHD footer (state, password length, password as plain text). Other images keep the
// protection in RAM only.
static bool jazIsVhdName(const char *name);
static bool jazProtectionLoad(image_config_t &img, const char *filename);
static void jazProtectionSave(image_config_t &img);

void scsiDiskResetImages()
{
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        g_DiskImages[i].clear();
    }
}

void image_config_t::setDeviceType(S2S_CFG_TYPE device_type)
{
    deviceType = device_type;
    if (deviceType == S2S_CFG_SEQUENTIAL)
    {
        tapeInit(scsiId & S2S_CFG_TARGET_ID_BITS);
    }
}

void image_config_t::clear()
{
    if (deviceType == S2S_CFG_SEQUENTIAL)
    {
        tapeDeinit(S2S_CFG_TARGET_ID_BITS & scsiId);
    }
    image_directory.isOpen();
    {
        image_directory.close();
    }
    this->~image_config_t();
    // Value-initialization zeroes every member and then constructs the class
    // members. Do not memset the struct afterwards, that also zeroes the class
    // members' vtable pointers (e.g. ZCFsFile in ImageBackingStore) and any
    // virtual call on them then jumps to an invalid address.
    new (this) image_config_t();
}

uint32_t image_config_t::get_capacity_lba()
{
    if (bin_container.isOpen() && cuesheetfile.isOpen())
    {
        size_t halfbufsize = sizeof(scsiDev.data) / 2;
        char *cuebuf = (char*)&scsiDev.data[halfbufsize];
        cuesheetfile.seekSet(0);
        int len = cuesheetfile.read(cuebuf, halfbufsize);
        if (len == 0)
            return 0;
        CUEParser parser(cuebuf);
        CUETrackInfo const *track;
        CUETrackInfo last_track = {0};
        if (bin_container.isDir())
        {
            FsFile bin_file;
            uint64_t prev_capacity = 0;
            // Find last track
            while((track = parser.next_track(prev_capacity)) != nullptr)
            {
                last_track = *track;
                if (!bin_file.open(&bin_container, track->filename, O_RDONLY | O_BINARY))
                {
                    dbgmsg("Unable to open cue/multi-bin image file \"", track->filename, "\" to determine total capacity");
                    return 0;
                }
                prev_capacity = bin_file.size();
                bin_file.close();
            }
            if (last_track.track_number != 0)
                return last_track.data_start  + prev_capacity / last_track.sector_length;
            else
                return 0;
        }
        else
        {
            // Single bin file
            while((track = parser.next_track()) != nullptr)
            {
                last_track = *track;
            }
            return last_track.track_number == 0 ? 0 : last_track.data_start + (bin_container.size() - last_track.file_offset) / last_track.sector_length;
        }
    }
    else
        return file.size() / scsiDev.target->liveCfg.bytesPerSector;

}

void scsiDiskCloseSDCardImages()
{
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (!g_DiskImages[i].file.isRom())
        {
            g_DiskImages[i].file.close();
            g_DiskImages[i].has_image_directory = false;
            g_DiskImages[i].bin_container.close();
            g_DiskImages[i].cuesheetfile.close();
        }
    }
}


// remove path and extension from filename
void extractFileName(const char* path, char* output) {

    const char *lastSlash, *lastDot;
    int fileNameLength;

    lastSlash = strrchr(path, '/');
    if (!lastSlash) lastSlash = path;
        else lastSlash++;

    lastDot = strrchr(lastSlash, '.');
    if (lastDot && (lastDot > lastSlash)) {
        fileNameLength = lastDot - lastSlash;
        strncpy(output, lastSlash, fileNameLength);
        output[fileNameLength] = '\0';
    } else {
        strcpy(output, lastSlash);
    }
}

void setNameFromImage(image_config_t &img, const char *filename) {

    char image_name[MAX_FILE_PATH];

    extractFileName(filename, image_name);
    memset(img.vendor, 0, 8);
    strncpy(img.vendor, image_name, 8);
    memset(img.prodId, 0, 8);
    strncpy(img.prodId, image_name+8, 8);
}

// Load values for target image configuration from given section if they exist.
// Otherwise keep current settings.
static void scsiDiskSetImageConfig(uint8_t target_idx)
{
    image_config_t &img = g_DiskImages[target_idx];
    scsi_system_settings_t *devSys = g_scsi_settings.getSystem();
    scsi_device_settings_t *devCfg = g_scsi_settings.getDevice(target_idx);
    img.scsiId = target_idx;
    img.file.setScsiId(target_idx); // IOTrace Layer B tagging only
    memset(img.vendor, 0, sizeof(img.vendor));
    memset(img.prodId, 0, sizeof(img.prodId));
    memset(img.revision, 0, sizeof(img.revision));
    memset(img.serial, 0, sizeof(img.serial));

    img.setDeviceType((S2S_CFG_TYPE)devCfg->deviceType);
    img.mediumType = devCfg->mediumType;
    img.deviceTypeModifier = devCfg->deviceTypeModifier;
    img.sectorsPerTrack = devCfg->sectorsPerTrack;
    img.headsPerCylinder = devCfg->headsPerCylinder;
    img.quirks = devSys->quirks;
    img.rightAlignStrings = devCfg->rightAlignStrings;
    img.name_from_image = devCfg->nameFromImage;
    img.prefetchbytes = devCfg->prefetchBytes;
    img.reinsert_on_inquiry = devCfg->reinsertOnInquiry;
    img.reinsert_after_eject = devCfg->reinsertAfterEject;
    img.eject_on_stop = devCfg->ejectOnStop;
    if (devCfg->ejectButton > 0)
    {
        uint8_t eject_button_bit = 1 << (devCfg->ejectButton - 1);
        if ((eject_button_bit & EJECT_BTN_MASK) == 0)
        {
            logmsg("---- For SCSI target ", (int)target_idx, ": EjectButton=", (int)devCfg->ejectButton," is over the usable button number(s) ", (int)EJECT_BTN_MAX);
        }
        else
        {
            setEjectButton(target_idx, devCfg->ejectButton);
        }
    }
    uint8_t cow_button_bit = 1 << (devCfg->cowButton - 1);
    if ((devCfg->cowButton > 0) && (cow_button_bit & (((EJECT_BTN_MASK | USER_BTN_MASK) << 1) | 1)))
    {
        platform_set_cow_button(cow_button_bit);
    }
    img.ejectFixedDiskEnable = devCfg->ejectFixedDiskEnable;
    img.ejectFixedDiskDelay = devCfg->ejectFixedDiskDelay;
    img.ejectFixedDiskReadOnly = devCfg->ejectFixedDiskReadOnly;
    img.ejectFixedDiskPending = false;
    img.ejectFixedDiskWriteBlocked = false;
    img.vendorExtensions = devCfg->vendorExtensions;

#ifdef ENABLE_AUDIO_OUTPUT
    uint16_t vol = devCfg->vol;
    // Set volume on both channels
    audio_set_volume(target_idx, (vol << 8) | vol);
#endif

    memcpy(img.vendor, devCfg->vendor, sizeof(img.vendor));
    memcpy(img.prodId, devCfg->prodId, sizeof(img.prodId));
    memcpy(img.revision, devCfg->revision, sizeof(img.revision));
    memcpy(img.serial, devCfg->serial, sizeof(img.serial));
}

static bool find_chs_capacity(uint64_t lba, uint16_t max_cylinders, uint8_t min_heads, uint16_t &c, uint8_t &h, uint8_t &s)
{
    bool found_chs = false;
    uint32_t cylinders;
    for (uint8_t heads = 16 ; heads >= min_heads; heads--)
    {
        if (lba % heads != 0)
            continue;
        for (uint8_t sectors = 63; sectors >= 1; sectors--)
        {
            if (lba % (heads * sectors) == 0)
            {
                cylinders = lba / (heads * sectors);
                if (cylinders > max_cylinders)
                    continue;
                found_chs = true;
                c = (uint16_t) cylinders;
                h = heads;
                s = sectors;
                break;
            }
        }
        if (found_chs)
            break;
    }
    return found_chs;
}

static void autoConfigGeometry(image_config_t &img)
{
    const char *method = "INI config";
    if (img.sectorsPerTrack == 0 || img.headsPerCylinder == 0)
    {
        uint16_t cyl = 0;
        uint8_t head = 255;
        uint8_t sect = 63;
        bool found_chs = false;

        if (img.deviceType == S2S_CFG_FLOPPY_14MB && img.scsiSectors <= 2880)
        {
            method = "device type floppy";
            sect = 18;
            head = 2;
            found_chs = true;
        }
        else if (img.scsiSectors <= 1032192)
        {
            found_chs = find_chs_capacity(img.scsiSectors, 1024, 1, cyl, head, sect);
            method = "image size";
        }
        else if (img.scsiSectors <= 16514064)
        {
            found_chs = find_chs_capacity(img.scsiSectors, 16383, 9, cyl, head, sect);
            if (!found_chs)
                found_chs = find_chs_capacity(img.scsiSectors, 32767, 5, cyl, head, sect);
            if (!found_chs)
                found_chs = find_chs_capacity(img.scsiSectors, 65535, 1, cyl, head, sect);
            method = "image size";
        }

        if (!found_chs)
        {
            head = 255;
            sect = 63;
            method = "defaults";
        }

        img.sectorsPerTrack = sect;
        img.headsPerCylinder = head;
    }
    if (img.bytesPerSector == DEFAULT_BLOCKSIZE)
    {
        bool divisible = (img.scsiSectors % ((uint32_t)img.sectorsPerTrack * img.headsPerCylinder)) == 0;
        logmsg("---- Drive geometry from ", method,
            ": SectorsPerTrack=", (int)img.sectorsPerTrack,
            " HeadsPerCylinder=", (int)img.headsPerCylinder,
            " total sectors ", (int)img.scsiSectors,
            divisible ? " (divisible)" : " (not divisible)"
            );
        }
}

static bool isProcessorDevice(S2S_CFG_TYPE type)
{
    return type == S2S_CFG_AMIGAWIFI || type == S2S_CFG_NETWORK || type == S2S_CFG_AUDIO;
}

bool scsiDiskOpenHDDImage(int target_idx, const char *filename, int scsi_lun, int blocksize, S2S_CFG_TYPE type, bool use_prefix)
{
    image_config_t &img = g_DiskImages[target_idx];
    img.cuesheetfile.close();
    img.bin_container.close();
    img.cdrom_binfile_index = -1;
    img.cdrom_track_end_lba = 0;
    scsiDiskSetImageConfig(target_idx);

    // Re-evaluate the tape framing on every image open, including IMGn swaps.
    // TapeImageFormatN overrides the target default only for image N.
    // Other images continue using TapeImageFormat (backward compatible).
    if (img.deviceType == S2S_CFG_SEQUENTIAL)
    {
        img.mountedTapeImageFormat = g_scsi_settings.getDevice(target_idx)->tapeImageFormat;
        if (img.image_index >= 0 && img.image_index <= IMAGE_INDEX_MAX)
        {
            char section[SCSI_INI_SECTION_SIZE];
            char key[32];
            char value[16];
            scsiGetIniSection(target_idx, section, sizeof(section));
            snprintf(key, sizeof(key), "TapeImageFormat%d", img.image_index);
            if (ini_haskey(section, key, CONFIGFILE))
            {
                ini_gets(section, key, "", value, sizeof(value), CONFIGFILE);
                if (strcasecmp(value, "E11") == 0)
                    img.mountedTapeImageFormat = 1;
                else if (strcasecmp(value, "SIMH") == 0)
                    img.mountedTapeImageFormat = 0;
                else
                    logmsg("---- WARNING: unknown ", key, " '", value,
                           "'; using TapeImageFormat default");
            }
        }
        logmsg("---- Tape framing for SCSI ID ", target_idx, " image ",
               img.image_index, ": ",
               img.mountedTapeImageFormat == 1 ? "E11" : "SIMH");
    }

    // PART:n resolves to a RAW:start:end mapping via the SD card's own
    // MBR/GPT partition table (see ZuluSCSI_partition_table.h) -- checked
    // and validated here, before ImageBackingStore ever gets involved, so
    // a failed check can refuse to present the SCSI ID at all rather than
    // opening a bad mapping. `resolvedFilename` must outlive the
    // ImageBackingStore construction below, hence it's declared in this
    // function's own scope rather than the `if` block's.
    char resolvedFilename[32];
    if (strncasecmp(filename, "PART:", 5) == 0)
    {
        uint32_t partitionNumber = strtoul(filename + 5, NULL, 0);
        partition_extent_t extent;

        if (!partitionTableResolve(partitionNumber, &extent))
        {
            logmsg("---- Partition ", (int)partitionNumber, " not found on SD card, not presenting as SCSI device ", target_idx);
            img.scsiId = target_idx;
            partitionTableClearClaim(target_idx);
            return false;
        }

        // The SD card's own mounted FAT/exFAT volume (zuluscsi.ini,
        // firmware, tape/CD images) is never itself tracked as a PART:n
        // claim, so nothing above stops a config typo from mapping the
        // *admin* partition itself as a PART:n disk -- e.g. the
        // documented layout (utils/as400_part_planner.py) puts the admin
        // volume at PART:1 and AS/400 disks at PART:2.., so `IMG0 =
        // PART:1` where `PART:2` was meant would otherwise silently
        // present zuluscsi.ini/firmware/images as a writable SCSI disk.
        // Check the resolved extent against SD.vol()'s own already-
        // mounted data area directly (same public accessors
        // print_sd_info() already uses) -- refusing this up front is far
        // better than discovering a corrupted config volume after the
        // fact.
        {
            uint32_t volDataStart = SD.vol()->dataStartSector();
            uint64_t volDataEnd = (uint64_t)volDataStart +
                (uint64_t)SD.vol()->clusterCount() * SD.vol()->sectorsPerCluster();
            uint64_t partEnd = (uint64_t)extent.startSector + extent.sectorCount;
            if (extent.startSector < volDataEnd && volDataStart < partEnd)
            {
                logmsg("---- Partition ", (int)partitionNumber, " (sectors ", (int)extent.startSector,
                       "-", (int)(extent.startSector + extent.sectorCount - 1),
                       ") overlaps the SD card's own mounted FAT/exFAT volume (data area starts at sector ",
                       (int)volDataStart, "). Not presenting as SCSI device ", target_idx,
                       " -- this would let the host overwrite zuluscsi.ini/firmware/images");
                img.scsiId = target_idx;
                partitionTableClearClaim(target_idx);
                return false;
            }
        }

        // AU-boundary alignment is a performance hint, not a correctness
        // requirement (unlike the too-small/overlap checks below) -- warn
        // and continue rather than refusing to present the device.
        // Standard partitioning tools (gdisk, fdisk, etc.) commonly align
        // to 1 MiB, which is smaller than some SD cards' preferred AU
        // size (observed: 4096 KB), so a hard block here would reject
        // correctly, conventionally-partitioned cards for no functional
        // reason.
        uint32_t auSizeSectors = 0;
        if (!partitionTableCheckAlignment(extent.startSector, &auSizeSectors))
        {
            logmsg("---- WARNING: Partition ", (int)partitionNumber, "'s start is unaligned to the SD card's preferred ",
                   (int)(auSizeSectors / 2), " KB boundary. This will increase read/write latency but is not an error.");
        }

        #ifdef PLATFORM_AS400
        // Too-small check: only meaningful when this target declares an
        // expected capacity (currently: an AS400_DiskProfile). Without
        // one, whatever the partition provides simply becomes the
        // device's capacity, same as RAW: today. requiredBytes accounts
        // for AlignUnalignedAccesses's gapped layout (see
        // ZuluSCSI_gap_layout.h) when the target has it enabled -- a
        // gapped partition genuinely needs more physical space than
        // sectors*blockSize alone.
        uint32_t profileBlockSize = 0, profileSectors = 0;
        if (getAS400ProfileCapacity(target_idx, &profileBlockSize, &profileSectors) &&
            profileBlockSize > 0 && profileSectors > 0)
        {
            zuluscsi_align_unaligned_t alignMode = gapLayoutResolveAuto(
                (zuluscsi_align_unaligned_t)g_scsi_settings.getDevice(target_idx)->alignUnalignedAccesses, profileBlockSize);
            uint64_t requiredBytes = gapLayoutPhysicalSize(alignMode, profileBlockSize, profileSectors);
            uint64_t haveBytes = (uint64_t)extent.sectorCount * SD_SECTOR_SIZE;
            if (haveBytes < requiredBytes)
            {
                logmsg("---- Partition is too small, disk profile + alignment gapping require ",
                       (int)(requiredBytes / (1024 * 1024)), " MB (", (unsigned long long)requiredBytes,
                       " bytes), partition only has ", (int)(haveBytes / (1024 * 1024)), " MB (",
                       (unsigned long long)haveBytes, " bytes). Not presenting as SCSI device ", target_idx);
                img.scsiId = target_idx;
                partitionTableClearClaim(target_idx);
                return false;
            }
        }
        #endif // PLATFORM_AS400

        partition_conflict_t conflicts[PARTITION_TABLE_MAX_INDEX];
        int conflictCount = 0;
        if (partitionTableCheckOverlap(target_idx, extent.startSector, extent.sectorCount,
                                        conflicts, PARTITION_TABLE_MAX_INDEX, &conflictCount))
        {
            char list[128] = {0};
            for (int i = 0; i < conflictCount && i < PARTITION_TABLE_MAX_INDEX; i++)
            {
                char one[32];
                snprintf(one, sizeof(one), "%s%d (SCSI ID %d)", i == 0 ? "" : ", ",
                         (int)conflicts[i].partitionNumber, conflicts[i].targetIdx);
                strncat(list, one, sizeof(list) - strlen(list) - 1);
            }
            logmsg("---- Partition ", (int)partitionNumber, " overlaps with partition(s) ", list,
                   ". Not presenting as SCSI device ", target_idx);
            img.scsiId = target_idx;
            partitionTableClearClaim(target_idx);
            return false;
        }

        partitionTableRegisterClaim(target_idx, partitionNumber, extent.startSector, extent.sectorCount);

        snprintf(resolvedFilename, sizeof(resolvedFilename), "RAW:0x%lX:0x%lX",
                 (unsigned long)extent.startSector, (unsigned long)(extent.startSector + extent.sectorCount - 1));
        filename = resolvedFilename;
    }
    else
    {
        partitionTableClearClaim(target_idx);
    }

    auto device_config = g_scsi_settings.getDevice(target_idx);

    // Close existing file and construct new one in-place
    img.file.~ImageBackingStore();

    if (isProcessorDevice(type))
    {
        new (&img.file) ImageBackingStore(true);
    }
    else
    {
        // scsiId passed directly here (rather than via setScsiId() afterwards)
        // so it's already known when _internal_open() runs during construction --
        // see ImageBackingStore's constructor comment.
        new (&img.file) ImageBackingStore(filename, blocksize, device_config, target_idx);
    }

    if (img.file.isOpen())
    {
        img.bytesPerSector = blocksize;
        img.scsiSectors = img.file.size() / blocksize;

        // A RAW:/PART:-backed device's size() naturally reports "however
        // much physical space is available" (the extent's own size, or --
        // with AlignUnalignedAccesses on -- however many whole gapped
        // units fit in it), not the disk's true capacity: PART:n
        // partitions routinely have some margin beyond what a profile
        // strictly needs (the too-small check below only validates a
        // lower bound, never an upper one), and that margin becomes
        // real, phantom extra sectors reported to the host if left
        // unclamped. Confirmed as a real bug via hardware testing: a
        // ~190MB margin on a real partition turned into 345,652 sectors
        // of capacity beyond a profile's own documented, fixed geometry
        // -- these are real physical IBM disk models with an exact
        // capacity OS/400 expects, so overreporting it is a genuine
        // device-identity mismatch, not just wasted space.
#ifdef PLATFORM_AS400
        {
            uint32_t profileBlockSize = 0, profileSectors = 0;
            if (getAS400ProfileCapacity(target_idx, &profileBlockSize, &profileSectors) &&
                profileSectors > 0 && profileSectors < img.scsiSectors)
            {
                // img.scsiSectors alone only feeds CHS geometry math below --
                // ReadCapacity and the read/write bounds check both derive
                // capacity fresh from img.file.size(), so the clamp has to
                // land inside ImageBackingStore itself (m_logicalSectorCount,
                // or m_endsector for a non-gapped raw device) or it never
                // actually reaches the host. Only log success once the
                // clamp is confirmed to have actually taken effect --
                // clampLogicalSectorCount() can decline (e.g. a plain
                // FsFile-backed image, which has no oversized "extent" to
                // shrink in the first place), and claiming a clamp
                // happened when it didn't would actively mislead whoever
                // is reading the log while the phantom-sector overreporting
                // this exists to fix silently persists.
                if (img.file.clampLogicalSectorCount(profileSectors))
                {
                    logmsg("---- Clamping reported capacity from ", (int)img.scsiSectors,
                           " to ", (int)profileSectors, " sectors to match the AS400_DiskProfile's own declared geometry");
                    img.scsiSectors = img.file.size() / blocksize;
                }
            }
        }
#endif

        img.scsiId = target_idx | S2S_CFG_TARGET_ENABLED;
        img.sdSectorStart = 0;
        bool tape_is_tap_format = false;

        S2S_CFG_TYPE setting_type = (S2S_CFG_TYPE) g_scsi_settings.getDevice(target_idx)->deviceType;
        if ( setting_type != S2S_CFG_NOT_SET)
        {
            type = setting_type;
        }

        // Detect SIMH .tap format with filename extension
        char *extension = strrchr(filename, '.');
        if (type == S2S_CFG_SEQUENTIAL && extension && strcasecmp(extension, ".tap") == 0)
        {
            logmsg("---- SIMH simulated tape drive format detected with extension ", extension);
            tape_is_tap_format = true;
        }

        // A .tap image is rewritten and truncated in place, which only a
        // regular file can do. RAW:/PART: backing has a fixed size and cannot
        // represent a logical end of data, so refuse it rather than misbehave.
        if (tape_is_tap_format && img.file.isRaw())
        {
            logmsg("---- Error: ", filename, ": SIMH .tap tape images must be regular files, RAW:/PART: backing is not supported for them");
            img.file.close();
            return false;
        }

        if (img.scsiSectors == 0 && !isProcessorDevice(type) && !img.file.isFolder() && !tape_is_tap_format)
        {
            logmsg("---- Error: image file ", filename, " is empty");
            img.file.close();
            return false;
        }

        uint32_t sector_begin = 0, sector_end = 0;
        if (img.file.isRom() || isProcessorDevice(type) || img.file.isFolder() || tape_is_tap_format)
        {
            // Contiguous file doesn't matter for these types
        }
        else if (img.file.isContiguous() && img.file.contiguousRange(&sector_begin, &sector_end))
        {
#ifdef ZULUSCSI_HARDWARE_CONFIG
            if (g_hw_config.is_active())
            {
                dbgmsg("----  Device spans SD card sectors ", (int)sector_begin, " to ", (int)sector_end);
            }
            else
#endif // ZULUSCSI_HARDWARE_CONFIG
            {
                dbgmsg("---- Image file is contiguous, SD card sectors ", (int)sector_begin, " to ", (int)sector_end);
            }
        }
        else
        {
            logmsg("---- WARNING: file ", filename, " is not contiguous. This will increase read latency.");
        }

        if (type == S2S_CFG_FIXED)
        {
            logmsg("---- Configuring as disk drive");
            img.setDeviceType(S2S_CFG_FIXED);
            autoConfigGeometry(img);
#ifdef CONTAINER_IMAGE_SUPPORT
            if (img.file.isContainer())
            {
                logmsg("---- Image is inside a ", img.file.containerTypeName(), " container");
            }
#endif
        }
        else if (type == S2S_CFG_OPTICAL)
        {
            logmsg("---- Configuring as CD-ROM drive");
            img.setDeviceType(S2S_CFG_OPTICAL);
            if (g_scsi_settings.getDevice(target_idx)->vendorExtensions & VENDOR_EXTENSION_OPTICAL_PLEXTOR)
            {
                logmsg("---- Plextor 0xD8 vendor extension enabled");
            }
        }
        else if (type == S2S_CFG_FLOPPY_14MB)
        {
            logmsg("---- Configuring as floppy drive");
            img.setDeviceType(S2S_CFG_FLOPPY_14MB);
            autoConfigGeometry(img);
        }
        else if (type == S2S_CFG_MO)
        {
            logmsg("---- Configuring as magneto-optical");
            img.setDeviceType(S2S_CFG_MO);
        }
#ifdef ZULUSCSI_NETWORK
        else if (type == S2S_CFG_NETWORK)
        {
            logmsg("---- Configuring as network based on image name");
            img.setDeviceType(S2S_CFG_NETWORK);
        }
        else if (type == S2S_CFG_AMIGAWIFI)
        {
            if (!platform_network_supported())
            {
                logmsg("---- Error: network not supported on this device, ignoring ", filename);
                img.file.close();
                return false;
            }
            logmsg("---- Configuring as network based on image name");
            img.deviceType = S2S_CFG_AMIGAWIFI;
        }
#endif // ZULUSCSI_NETWORK
#ifdef ENABLE_AUDIO_STREAM
        else if (type == S2S_CFG_AUDIO)
        {
            logmsg("---- Configuring as PCM audio device based on image name");
            img.setDeviceType(S2S_CFG_AUDIO);
        }
#endif // ENABLE_AUDIO_STREAM
        else if (type == S2S_CFG_REMOVABLE)
        {
            logmsg("---- Configuring as removable drive");
            img.setDeviceType(S2S_CFG_REMOVABLE);
        }
        else if (type == S2S_CFG_SEQUENTIAL)
        {
            logmsg("---- Configuring as tape drive");
            img.setDeviceType(S2S_CFG_SEQUENTIAL);
            tapeSetIsTap(target_idx, tape_is_tap_format);
            logmsg("---- Medium block size max is ", tape_is_tap_format ? TAPE_TAP_BLOCK_SIZE_MAX : TAPE_BLOCK_SIZE_MAX);
        }
        else if (type == S2S_CFG_ZIP100)
        {
            logmsg("---- Configuration as Iomega Zip100");
            img.setDeviceType(S2S_CFG_ZIP100);
            if(img.file.size() != ZIP100_DISK_SIZE)
            {
                logmsg("---- Zip 100 disk (", (int)img.file.size(), " bytes) is not exactly ", ZIP100_DISK_SIZE, " bytes, may not work correctly");
            }
        }
        else if (type == S2S_CFG_JAZ)
        {
            logmsg("---- Configuration as Iomega Jaz");
            img.setDeviceType(type);
            uint64_t jazSize = img.file.size();
            if (jazSize != JAZ1GB_DISK_SIZE && jazSize != JAZ2GB_DISK_SIZE)
            {
                logmsg("---- Jaz disk (", (int)(jazSize / 1024), " KiB) is neither ", (int)(JAZ1GB_DISK_SIZE / 1024), " nor ", (int)(JAZ2GB_DISK_SIZE / 1024), " KiB, may not work correctly");
            }

            // Drive model: Jaz 1GB (Iomega driver 4, System 7.1) or Jaz 2GB (driver
            // 5 and later, needs System 7.5). JazDrive = 1GB or 2GB in the [SCSIn]
            // section sets it, otherwise the size of the first image decides:
            // 1GB image = Jaz 1GB drive, 2GB image = Jaz 2GB drive. The model is
            // then kept until the next reboot.
            char jazSection[SCSI_INI_SECTION_SIZE];
            scsiGetIniSection(target_idx, jazSection, sizeof(jazSection));
            // An image that cannot be used by this drive is ignored and the next image
            // of the folder is loaded. Returns the status of loading the next image.
            auto jazIgnoreImage = [&]() -> bool
            {
                static int jazSkipDepth = 0;
                static char jazSkipFirst[MAX_FILE_PATH]; // first ignored image, to stop after a full round
                img.file.getFilename(img.current_image, sizeof(img.current_image));
                img.file.close();
                if (jazSkipDepth == 0) strncpy(jazSkipFirst, img.current_image, sizeof(jazSkipFirst));
                char jazNext[MAX_FILE_PATH];
                if (jazSkipDepth < 32 && scsiDiskGetNextImageName(img, jazNext, sizeof(jazNext)) &&
                    strcmp(jazNext, img.current_image) != 0 && strcmp(jazNext, jazSkipFirst) != 0)
                {
                    jazSkipDepth++;
                    bool jazStatus = scsiDiskOpenHDDImage(target_idx, jazNext, scsi_lun, blocksize, type, use_prefix);
                    jazSkipDepth--;
                    return jazStatus;
                }
                logmsg("---- No other usable Jaz image found on SCSI ID ", target_idx);
                return false;
            };

            // Jaz images must be fixed VHD images (.vhd): the serial number and the
            // protection are kept in the footer, and nothing is written into the disk.
            if (!jazIsVhdName(filename))
            {
                logmsg("---- WARNING: ignoring Jaz image '", filename, "', it is not a fixed VHD image (.vhd)");
                return jazIgnoreImage();
            }

            uint8_t &jazModel = g_jazModel[target_idx & S2S_CFG_TARGET_ID_BITS];
            if (jazModel == 0)
            {
                char jazDrive[16] = {};
                ini_gets(jazSection, "JazDrive", "", jazDrive, sizeof(jazDrive), CONFIGFILE);
                if (strcasecmp(jazDrive, "1GB") == 0 || strcmp(jazDrive, "1") == 0) jazModel = 1;
                else if (strcasecmp(jazDrive, "2GB") == 0 || strcmp(jazDrive, "2") == 0) jazModel = 2;
                else
                {
                    if (jazDrive[0] != '\0')
                    {
                        logmsg("---- Unknown JazDrive value '", jazDrive, "', use 1GB or 2GB. Choosing the drive by the image size");
                    }
                    jazModel = (jazSize > JAZ_1GB_DISK_MAX_SIZE) ? 2 : 1;
                }
                // The identity strings were made with the default (2GB) model
                // before the model was known, build them again.
                g_scsi_settings.initDevice(target_idx, type, true);
                scsi_device_settings_t *jazDev = g_scsi_settings.getDevice(target_idx);
                memcpy(img.vendor, jazDev->vendor, sizeof(img.vendor));
                memcpy(img.prodId, jazDev->prodId, sizeof(img.prodId));
                memcpy(img.revision, jazDev->revision, sizeof(img.revision));
            }
            logmsg("---- Jaz drive model: Jaz ", jazModel == 1 ? "1GB" : "2GB");
            if (jazModel == 1 && jazSize > JAZ_1GB_DISK_MAX_SIZE)
            {
                // A 2GB cartridge has other outer dimensions and does not fit into
                // a Jaz 1GB drive at all. Ignore the image and load the next one.
                logmsg("---- Jaz 1GB drive: ignoring ", filename, ", a 2GB disk does not fit into this drive (set JazDrive = 2GB to use it)");
                return jazIgnoreImage();
            }

            // Remaining life of the format and of the medium, shown by the
            // Iomega Tools in "Disk Information". A new cartridge is 100 %.
            long formatLife = ini_getl(jazSection, "JazFormatLife", 100, CONFIGFILE);
            long diskLife = ini_getl(jazSection, "JazDiskLife", 100, CONFIGFILE);
            img.jazFormatLife = formatLife < 0 ? 0 : (formatLife > 100 ? 100 : formatLife);
            img.jazDiskLife = diskLife < 0 ? 0 : (diskLife > 100 ? 100 : diskLife);
            scsiDiskJazLoadSerial(img, filename);
            jazProtectionLoad(img, filename);
            logmsg("---- Jaz disk serial number ", img.jazSerial);
            logmsg("---- Jaz format life remaining ", (int)img.jazFormatLife,
                   " %, disk life remaining ", (int)img.jazDiskLife, " %");
        }

        quirksCheck(&img);

        if (img.name_from_image)
        {
            setNameFromImage(img, filename);
            logmsg("---- Vendor / product id set from image file name");
        }

        if (isProcessorDevice(type))
        {
            // prefetch not used, skip emitting log message
        }
        else if (img.prefetchbytes > 0)
        {
            logmsg("---- Read prefetch enabled: ", (int)img.prefetchbytes, " bytes");
        }
        else
        {
            logmsg("---- Read prefetch disabled");
        }

        size_t base_filename_len = strlen(filename) - 4;
        if (img.deviceType == S2S_CFG_OPTICAL &&
            strncasecmp(filename + base_filename_len, ".bin", 4) == 0)
        {
            // Check for .cue sheet with single .bin file
            char *cuesheetname = new char[MAX_FILE_PATH + 1];
            strncpy(cuesheetname, filename, base_filename_len);
            cuesheetname[base_filename_len] = '\0';
            strlcat(cuesheetname, ".cue", MAX_FILE_PATH + 1);
            img.cuesheetfile = SD.open(cuesheetname, O_RDONLY);

            if (img.cuesheetfile.isOpen())
            {
                logmsg("---- Found CD-ROM CUE sheet at ", cuesheetname);
                if (!cdromValidateCueSheet(img))
                {
                    logmsg("---- Failed to parse cue sheet, using as plain binary image");
                    img.cuesheetfile.close();
                }
                else
                {
                    // Set bin container to single bin file
                    img.bin_container.open(filename);
                    // If bin container is a directory close the file
                    if (img.bin_container.isDir())
                    {
                        img.bin_container.close();
                    }

                    else
                    {
                        // CD image is valid, reset audio and clear last track info
#ifdef ENABLE_AUDIO_OUTPUT
                        audio_reset(target_idx);
#endif
                        memset(&img.cdrom_trackinfo, 0, sizeof(img.cdrom_trackinfo));
                        img.cdrom_track_end_lba = 0;
                    }
                }
            }
            else
            {
                logmsg("---- No CUE sheet found at ", cuesheetname, ", using as plain binary image");
            }
            delete[] cuesheetname;
            cuesheetname = nullptr;
        }
        else if (img.deviceType == S2S_CFG_OPTICAL && img.file.isFolder())
        {
            // The folder should contain .cue sheet and one or several .bin files
            char *foldername = new char[MAX_FILE_PATH + 1];
            char *cuesheetname = new char[MAX_FILE_PATH + 1];
            img.file.getFoldername(foldername, MAX_FILE_PATH + 1);
            FsFile folder = SD.open(foldername, O_RDONLY);
            bool valid = false;
            bool has_cue_sheet = false;
            img.cuesheetfile.close();
            while (!valid && img.cuesheetfile.openNext(&folder, O_RDONLY))
            {
                img.cuesheetfile.getName(cuesheetname, MAX_FILE_PATH + 1);

                if (strncasecmp(cuesheetname + strlen(cuesheetname) - 4, ".cue", 4) == 0)
                {
                    if (img.cuesheetfile.isHidden())
                    {
                        logmsg("---- ",  foldername, "/" ,cuesheetname, " is hidden, skipping");
                        continue;
                    }
                    has_cue_sheet = true;
                    valid = cdromValidateCueSheet(img);
                    if (valid)
                    {
                        binCueInUse(target_idx, foldername);
                    }
                }
            }
            delete[] cuesheetname;
            cuesheetname = nullptr;

            if (valid)
            {
                img.bin_container.open(foldername);
                memset(&img.cdrom_trackinfo, 0, sizeof(img.cdrom_trackinfo));
                img.cdrom_track_end_lba = 0;
                img.bin_container.getName(img.current_image, sizeof(img.current_image));
#ifdef ENABLE_AUDIO_OUTPUT                
                audio_reset(target_idx);
#endif
            }
            else
            {
                if (has_cue_sheet)
                {
                    logmsg("---- No valid .cue sheet found in folder '", foldername, "'");
                    logmsg("!! Please fix or remove folder, invalid .cue sheet can cause image handling issues. !!" );
                }
                img.cuesheetfile.close();
                img.file.close();
                img.scsiId = target_idx & (~S2S_CFG_TARGET_ENABLED);
            }

            delete[] foldername;
            foldername = nullptr;

            return valid;
        }
        else if (img.deviceType == S2S_CFG_SEQUENTIAL && img.file.isFolder())
        {
            // multi file tape that implements tape markers
            char name[MAX_FILE_PATH + 1] = {0};
            img.file.getFoldername(name, sizeof(name));
            img.bin_container.open(name);
            FsFile file;
            bool valid = false;
            uint32_t tape_mark_count = 0;
            while(file.openNext(&img.bin_container))
            {
                file.getName(name, sizeof(name));
                if(!file.isDir() && !file.isHidden() && scsiDiskFilenameValid(name))
                {
                    valid = true;
                    tape_mark_count++;
                }
            }

            setTapeMarkCount(target_idx, tape_mark_count);
            
            if (!valid)
            {
                // if there are no valid image files, create one
                file.open(&img.bin_container, TAPE_DEFAULT_NAME, O_CREAT);
                file.close();
            }

        }

        img.use_prefix = use_prefix;
        img.file.getFilename(img.current_image, sizeof(img.current_image));
        return true;
    }
    else
    {
        logmsg("---- Failed to load image '", filename, "', ignoring");
        return false;
    }
}

static void checkDiskGeometryDivisible(image_config_t &img)
{
    if (!img.geometrywarningprinted)
    {
        uint32_t sectorsPerHeadTrack = img.sectorsPerTrack * img.headsPerCylinder;
        // max CHS in sectors is 1024 cyls * 256 heads * 63 sectors/track
        // normally devices will limit to 255 heads for DOS but 256 is used as a corner case
        if (img.scsiSectors <= 1024 * 256 * 63 && img.scsiSectors % sectorsPerHeadTrack != 0)
        {
            dbgmsg("WARNING: Host used command ", scsiDev.cdb[0],
                " which is affected by drive geometry. Current settings are ",
                (int)img.sectorsPerTrack, " sectors x ", (int)img.headsPerCylinder, " heads = ",
                (int)sectorsPerHeadTrack, " but image size of ", (int)img.scsiSectors,
                " sectors is not divisible. This can cause error messages in diagnostics tools, but is usually safe to ignore.");
            img.geometrywarningprinted = true;
        }
    }
}

bool scsiDiskFilenameValid(const char* name, bool quiet)
{
    // Check first character
    if (!isalnum(name[0]))
    {
        // ignore files that don't start with a letter or a number
        return false;
    }

    // Check file extension
    const char *extension = strrchr(name, '.');
    if (extension)
    {
        const char *ignore_exts[] = {
            ".rom_loaded", ".rom_bkup", ".cue", ".txt", ".rtf", ".md", ".nfo", ".pdf", ".doc", 
	    ".ini", ".mid", ".midi", ".aiff", ".mp3", ".m4a",
            ".ori", // Kiosk mode original images
            ".tmp", // COW dirty files (contains only the writes)
#if ENABLE_COW==0
            ".cow", // If COW is not enabled, we ignore .cow files
#endif
#ifndef CONTAINER_IMAGE_SUPPORT
            // to avoid container corruption, skip container formats
            // that would be supported if CONTAINER_IMAGE_SUPPORT was enabled
            ".vhd",
#endif
            NULL
        };
        const char *archive_exts[] = {
            ".tar", ".tgz", ".gz", ".bz2", ".tbz2", ".xz", ".zst", ".z",
            ".zip", ".zipx", ".rar", ".lzh", ".lha", ".lzo", ".lz4", ".arj",
            ".dmg", ".hqx", ".cpt", ".7z", ".s7z", ".mid", ".wav", ".aiff",
            NULL
        };

        for (int i = 0; ignore_exts[i]; i++)
        {
            if (strcasecmp(extension, ignore_exts[i]) == 0)
            {
                // ignore these without log message
                return false;
            }
        }
        for (int i = 0; archive_exts[i]; i++)
        {
            if (strcasecmp(extension, archive_exts[i]) == 0)
            {
                if (!quiet) logmsg("-- Ignoring compressed file ", name);
                return false;
            }
        }
    }
    return true;
}

bool scsiDiskFolderContainsCueSheet(FsFile *dir)
{
    FsFile file;
    char filename[MAX_FILE_PATH + 1];
    while (file.openNext(dir, O_RDONLY))
    {
        if (file.getName(filename, sizeof(filename)) &&
            (strncasecmp(filename + strlen(filename) - 4, ".cue", 4) == 0))
        {
            return true;
        }
    }

    return false;
}

bool scsiDiskFolderIsTapeFolder(FsFile *dir)
{
    char filename[MAX_FILE_PATH + 1];
    dir->getName(filename, sizeof(filename));
    // string starts with 'tp', the 3rd character is a SCSI ID or the dynamic ID char,
    // and the name has more than 3 characters — e.g. "tp0 - tape 01" or "tpn - tape"
    if (strlen(filename) > 3 && strncasecmp("tp", filename, 2) == 0
        && (scsiParseId(filename[2]) > 0 || tolower(filename[2]) == DYNAMIC_SCSI_ID_CHAR))
    {
        return true;
    }
    return false;
}

static void scsiDiskCheckDir(const char * dir_name, int target_idx, image_config_t* img, S2S_CFG_TYPE type, const char* type_name)
{
    bool found = false;
    if (!img->has_image_directory)
    {
        FsFile root = SD.open("/");
        FsFile &file = img->image_directory;  
        while (file.openNext(&root))
        {
            char filename[MAX_FILE_PATH + 1];
            file.getName(filename, sizeof(filename));
            if (file.isDir() && strncasecmp(dir_name, filename, 3) == 0)
            {
                if (type == S2S_CFG_OPTICAL && scsiDiskFolderContainsCueSheet(&file))
                {
                    logmsg("-- Treating ", filename, " directory as a bin/cue folder");
                }
                else
                {
                    found = true;
                    img->deviceType = type;
                    img->has_image_directory = true;
                    logmsg("SCSI", target_idx, " searching default ", type_name, " image directory '", filename, "'");
                    setRootFolder(target_idx, false, filename);
                    g_scsi_settings.initDevice(target_idx, type);
                    break;
                }
            }
        }
        if (!found)
            file.close();
        root.close();
    }
}


// Load values for target configuration from given section if they exist.
// Otherwise keep current settings.
static void scsiDiskSetConfig(int target_idx)
{

    image_config_t &img = g_DiskImages[target_idx];
    img.scsiId = target_idx;
    img.file.setScsiId(target_idx); // IOTrace Layer B tagging only

    scsiDiskSetImageConfig(target_idx);

    char section[SCSI_INI_SECTION_SIZE];
    scsiGetIniSection(target_idx, section, sizeof(section));
    char tmp[32];
#ifdef DYNAMIC_SCSI_ID
    bool is_dynamic = (g_dynamic_scsi_id >= 0 && target_idx == (int)g_dynamic_scsi_id);
#endif


    tmp[0] = '\0';
#ifdef DYNAMIC_SCSI_ID
    // [SCSIn] ImgDir takes priority over [SCSI<X>] ImgDir for the dynamic target.
    if (is_dynamic)
        ini_gets(DYNAMIC_SCSI_INI_SECTION, "ImgDir", "", tmp, sizeof(tmp), CONFIGFILE);
#endif
    if (!tmp[0])
        ini_gets(section, "ImgDir", "", tmp, sizeof(tmp), CONFIGFILE);

    if (tmp[0])
    {
        logmsg("SCSI", target_idx, " using image directory '", tmp, "'");
        img.has_image_directory = true;

        setRootFolder(target_idx, true, tmp);
    }
    else
    {
#ifdef DYNAMIC_SCSI_ID
        // For the dynamic target, check HDn/CDn/etc. directories first.
        // These take priority over the hardcoded HD<X>/CD<X>/etc. directories.
        if (is_dynamic)
        {
            scsiDiskCheckDir("HDn", target_idx, &img, S2S_CFG_FIXED, "disk");
            scsiDiskCheckDir("CDn", target_idx, &img, S2S_CFG_OPTICAL, "optical");
            scsiDiskCheckDir("REn", target_idx, &img, S2S_CFG_REMOVABLE, "removable");
            scsiDiskCheckDir("MOn", target_idx, &img, S2S_CFG_MO, "magneto-optical");
            scsiDiskCheckDir("TPn", target_idx, &img, S2S_CFG_SEQUENTIAL, "tape");
            scsiDiskCheckDir("FDn", target_idx, &img, S2S_CFG_FLOPPY_14MB, "floppy");
            scsiDiskCheckDir("ZPn", target_idx, &img, S2S_CFG_ZIP100, "Iomega Zip 100");
            scsiDiskCheckDir("JZn", target_idx, &img, S2S_CFG_JAZ, "Iomega Jaz");
        }
#endif
        strcpy(tmp, "HD0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_FIXED, "disk");

        strcpy(tmp, "CD0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_OPTICAL, "optical");

        strcpy(tmp, "RE0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_REMOVABLE, "removable");

        strcpy(tmp, "MO0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_MO, "magneto-optical");

        strcpy(tmp, "TP0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_SEQUENTIAL, "tape");

        strcpy(tmp, "FD0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_FLOPPY_14MB, "floppy");

        strcpy(tmp, "ZP0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_ZIP100, "Iomega Zip 100");

        strcpy(tmp, "JZ0");
        tmp[2] = scsiEncodeID(target_idx);
        scsiDiskCheckDir(tmp, target_idx, &img, S2S_CFG_JAZ, "Iomega Jaz");

    }

#if defined(CONTROL_BOARD)
    g_totalCategories[target_idx] = 0;
    
    int i;
    for (i=0;i<MAX_CATEGORIES;i++)
    {
        char key[5] = "Cat0";
        key[3] = '0' + i;

        ini_gets(section, key, "", tmp, sizeof(tmp), CONFIGFILE);

        if (tmp[0] != '\0')
        {
            strcpy(g_categoryCodeAndNames[target_idx][g_totalCategories[target_idx]++], tmp);
            logmsg("Found cat '", tmp, "' for ID ", target_idx);
        }
    }
#endif
    g_scsi_settings.initDevice(target_idx, (S2S_CFG_TYPE)img.deviceType, true);

}

// Compares the prefix of both files and the scsi ID
// cd3-name.iso and CD3-otherfile.bin matches, zp3.img or cd4-name.iso would not
static bool compare_prefix(const char* name, const char* compare)
{
    if (strlen(name) >= 3 && strlen(compare) >= 3)
    {
        if (tolower(name[0]) == tolower(compare[0])
            && tolower(name[1]) == tolower(compare[1])
            && tolower(name[2]) == tolower(compare[2])
        )
        return true;
    }
    return false;
}

/***********************/
/* Start/stop commands */
/***********************/
void scsiDiskCloseTray(image_config_t &img)
{
    if (img.ejected)
    {
        uint8_t target = img.scsiId & S2S_CFG_TARGET_ID_BITS;
        const auto *cfg = g_scsi_settings.getDevice(target);
        if (cfg->manualMediaLoad)
        {
            // Only an operator-selected image reopens the backing file after eject.
            if (!img.file.isOpen())
                return;
        }
        else if (img.deviceType == S2S_CFG_SEQUENTIAL &&
                 !cfg->tapeImageLoop && img.image_index > IMAGE_INDEX_MAX)
        {
            // A finite tape set remains unloaded after its last IMG entry.
            dbgmsg("------ Tape image sequence exhausted on ID ", (int)target,
                   "; leaving medium absent");
            return;
        }
        dbgmsg("------ Device close tray on ID ", (int)target);
        img.ejected = false;
        if (img.deviceType == S2S_CFG_SEQUENTIAL)
        {
            tapeRewind(img, target);
        }

        if (scsiDev.boardCfg.flags & S2S_CFG_ENABLE_UNIT_ATTENTION)
        {
#ifdef PLATFORM_AS400
            // During a 9404-B10 CISC LIC install, the host unloads tape 1
            // and polls for tape 2. It accepts the initial NOT READY /
            // MEDIUM NOT PRESENT (02/3A00), but a follow-up UNIT ATTENTION /
            // MEDIUM MAY HAVE CHANGED (06/2800) causes SRC 6346/3010.
            // Suppress only that media-change notification for the captured
            // CISC tape identity; retain it for disk and all other devices.
            // This is an on-hardware diagnostic compatibility workaround.
            if (img.deviceType == S2S_CFG_SEQUENTIAL &&
                img.quirks == S2S_CFG_QUIRKS_AS400 &&
                isAS400TDC3600TapeIdentity(target))
            {
                dbgmsg("------ Suppressing medium-change UNIT ATTENTION for B10 TDC 3600 tape ID ", (int)target);
            }
            else
#endif
            {
                dbgmsg("------ Posting UNIT ATTENTION after medium change");
                scsiDev.targets[target].unitAttention = NOT_READY_TO_READY_TRANSITION_MEDIUM_MAY_HAVE_CHANGED;
            }
        }
    }
}

 
// ManualMediaLoad: take the medium out of an ejected drive. Closing the backing
// file keeps host LOAD/START, INQUIRY, status polling, the eject button and
// bus reset from reinserting it; only an operator-selected image reopens it.
void scsiDiskManualMediaLoadRemoveMedium(image_config_t &img)
{
    logmsg("ManualMediaLoad: ejected media on SCSI ID ", (int)(img.scsiId & S2S_CFG_TARGET_ID_BITS),
           ", drive stays empty until an image is selected");
    img.reinsert_after_eject = false;
    img.file.close();
}

// Eject and switch image
void doPerformEject(image_config_t &img)
{
    uint8_t target = img.scsiId & S2S_CFG_TARGET_ID_BITS;
    if (img.deviceType == S2S_CFG_FIXED)
    {
        if (img.ejectFixedDiskReadOnly)
        {
            // Set drive to read-only
            dbgmsg("------ Setting fixed disk read-only on ID ", (int)target);
            img.ejectFixedDiskWriteBlocked = true;
            blink_cancel();
            blinkStatus(g_scsi_settings.getDevice(target)->ejectBlinkTimes, g_scsi_settings.getDevice(target)->ejectBlinkPeriod);

            if (scsiDev.boardCfg.flags & S2S_CFG_ENABLE_UNIT_ATTENTION)
            {
                dbgmsg("------ Posting UNIT ATTENTION after read-only change");
                scsiDev.targets[target].unitAttention = POWER_ON_RESET_OR_BUS_DEVICE_RESET_OCCURRED;
            }
        }
        else if (switchNextImage(img))
        {
            // Image switch successful
            scsiDiskCloseTray(img);
            img.reinsert_after_eject = false;
            blink_cancel();
            blinkStatus(g_scsi_settings.getDevice(target)->ejectBlinkTimes, g_scsi_settings.getDevice(target)->ejectBlinkPeriod);

            if (scsiDev.boardCfg.flags & S2S_CFG_ENABLE_UNIT_ATTENTION)
            {
                dbgmsg("------ Posting UNIT ATTENTION after disk image change");
                scsiDev.targets[target].unitAttention = POWER_ON_RESET_OR_BUS_DEVICE_RESET_OCCURRED;
            }
        }
    }
    else
    {
        const auto *cfg = g_scsi_settings.getDevice(target);
        if (!img.ejected)
        {
            blink_cancel();
            blinkStatus(cfg->ejectBlinkTimes, cfg->ejectBlinkPeriod);
            dbgmsg("------ Device open tray on ID ", (int)target);
            img.ejected = true;
            jazProt(img).unlocked = false; // a lifted protection is valid until eject only
            jazProt(img).readSession = false;
            if (cfg->manualMediaLoad)
            {
                scsiDiskManualMediaLoadRemoveMedium(img);
            }
            else if (cfg->autoAdvanceImage &&
                !switchNextImage(img) &&
                img.deviceType == S2S_CFG_SEQUENTIAL &&
                !cfg->tapeImageLoop &&
                img.image_index > IMAGE_INDEX_MAX)
            {
                // The host unloaded the last tape. Close its file so the
                // virtual drive reports no medium rather than the old tape.
                img.file.close();
                logmsg("Tape image sequence exhausted on ID ", (int)target,
                       "; no next image, medium remains absent");
            }
            if (cfg->reinsertImmediately)
            {
                scsiDiskCloseTray(img);
            }
        }
        else if (!cfg->manualMediaLoad)
        {
            scsiDiskCloseTray(img);
        }
        // ManualMediaLoad: a repeated eject leaves the drive as it is, so an image
        // the operator has already selected stays selected.
    }
}

int findNextImageAfter(image_config_t &img,
        const char* dirname, const char* filename,
        char* buf, size_t buflen, bool ignore_prefix)
{
    FsFile dir;
    if (dirname[0] == '\0')
    {
        logmsg("Image directory name invalid for ID", (img.scsiId & S2S_CFG_TARGET_ID_BITS));
        return 0;
    }
    if (!dir.open(dirname))
    {
        logmsg("Image directory '", dirname, "' couldn't be opened");
        return 0;
    }
    if (!dir.isDir())
    {
        logmsg("Can't find images in '", dirname, "', not a directory");
        dir.close();
        return 0;
    }
    if (dir.isHidden())
    {
        logmsg("Image directory '", dirname, "' is hidden, skipping");
        dir.close();
        return 0;
    }

    char first_name[MAX_FILE_PATH] = {'\0'};
    char candidate_name[MAX_FILE_PATH] = {'\0'};
    FsFile file;
    while (file.openNext(&dir, O_RDONLY))
    {
        if (file.isDir() && !scsiDiskFolderContainsCueSheet(&file)) continue;
        if (!file.getName(buf, MAX_FILE_PATH))
        {
            logmsg("Image directory '", dirname, "' had invalid file");
            continue;
        }
        if (!scsiDiskFilenameValid(buf)) continue;
        if (file.isHidden()) {
            logmsg("Image '", dirname, "/", buf, "' is hidden, skipping file");
            continue;
        }

        if (!ignore_prefix && img.use_prefix && !compare_prefix(filename, buf)) continue;

        // keep track of the first item to allow wrapping
        // without having to iterate again
        if (first_name[0] == '\0' || strcasecmp(buf, first_name) < 0)
        {
            strncpy(first_name, buf, sizeof(first_name));
        }

        // discard if no selected name, or if candidate is before (or is) selected
        // or prefix searching is enabled and file doesn't contain current prefix
        if (filename[0] == '\0' || strcasecmp(buf, filename) <= 0) continue;

        // if we got this far and the candidate is either 1) not set, or 2) is a
        // lower item than what has been encountered thus far, it is the best choice
        if (candidate_name[0] == '\0' || strcasecmp(buf, candidate_name) < 0)
        {
            strncpy(candidate_name, buf, sizeof(candidate_name));
        }
    }

    if (candidate_name[0] != '\0')
    {
        img.image_index++;
        strncpy(img.current_image, candidate_name, sizeof(img.current_image));
        strncpy(buf, candidate_name, buflen);
        return strlen(candidate_name);
    }
    else if (first_name[0] != '\0')
    {
        img.image_index = 0;
        strncpy(img.current_image, first_name, sizeof(img.current_image));
        strncpy(buf, first_name, buflen);
        return strlen(first_name);
    }
    else
    {
        logmsg("Image directory '", dirname, "' was empty");
        img.has_image_directory = false;
        return 0;
    }
}

int scsiDiskReadImgX(const char *section, int index, char *buf, size_t buflen)
{
    buf[0] = '\0';
    if (index < 0 || index > IMAGE_INDEX_MAX)
        return 0;

    char key[6] = "IMG00";
    if (index < 10)
    {
        key[3] = '0' + index;
        key[4] = '\0';
    }
    else
    {
        key[3] = '0' + index / 10;
        key[4] = '0' + index % 10;
    }

    buf[0] = '\0';
    int ret = ini_gets(section, key, "", buf, buflen, CONFIGFILE);
    if (buf[0] == '\0' && index < 10)
    {
        key[3] = '0';
        key[4] = '0' + index;
        ret = ini_gets(section, key, "", buf, buflen, CONFIGFILE);
    }

    // Partition=n is a friendlier alias for IMG0 = PART:n (maintainer request,
    // see README.md's "Raw sector-range and partition access" section) --
    // only applies to image index 0, and only when IMG0/IMG00 wasn't set
    // explicitly, which always takes precedence.
    if (buf[0] == '\0' && index == 0)
    {
        long partitionNumber = ini_getl(section, "Partition", 0, CONFIGFILE);
        if (partitionNumber >= 1)
        {
            ret = snprintf(buf, buflen, "PART:%ld", partitionNumber);
        }
    }

    return ret;
}

int scsiDiskGetNextImageName(image_config_t &img, char *buf, size_t buflen)
{
    int target_idx = img.scsiId & S2S_CFG_TARGET_ID_BITS;

    char section[SCSI_INI_SECTION_SIZE];
    scsiGetIniSection(target_idx, section, sizeof(section));
#ifdef DYNAMIC_SCSI_ID
    bool is_dynamic = (g_dynamic_scsi_id >= 0 && target_idx == (int)g_dynamic_scsi_id);
#endif
    // sanity check: is provided buffer is long enough to store a filename?
    assert(buflen >= MAX_FILE_PATH);

    // find the next filename
    char nextname[MAX_FILE_PATH];
    int nextlen;

    char currentname[MAX_FILE_PATH];
    // Test to see if we have a multi bin/cue file in a directory. Use the directory name instead
    if (img.is_multi_bin_cue())
    {
        img.bin_container.getName(currentname, sizeof(currentname));
    }
    else
    {
        strcpy(currentname, img.current_image);
    }

    if (img.has_image_directory)
    {
        // image directory was found during startup
        char dirname[MAX_FILE_PATH + 1];
        char key[] = "ImgDir";
        int dirlen = 0;
#ifdef DYNAMIC_SCSI_ID
        // For the dynamic target, check [SCSIn] ImgDir first, then [SCSI<X>].
        if (is_dynamic)
            dirlen = ini_gets(DYNAMIC_SCSI_INI_SECTION, key, "", dirname, sizeof(dirname), CONFIGFILE);
#endif
        if (!dirlen)
            dirlen = ini_gets(section, key, "", dirname, sizeof(dirname), CONFIGFILE);
        if (!dirlen)
        {
            if (!img.image_directory.isOpen())
            {
                logmsg("Default image directory is not open");
                return 0;
            }
            dirlen = img.image_directory.getName(dirname, sizeof(dirname));
        }

        // find the next filename

        nextlen = findNextImageAfter(img, dirname, currentname, nextname, sizeof(nextname));

        if (nextlen == 0)
        {
#if defined(CONTROL_BOARD)
            logmsg("Couldn't find file in root. Looking in subfolders");

            char path[MAX_PATH_LEN];
            char file[MAX_PATH_LEN];
            if (SDNavGetFirstFileRecursive.GetFirstFileRecursive(dirname, file, path))
            {
                strcpy(buf, path);
                if ( (strlen(path) + strlen(file)+  2) >= MAX_FILE_PATH)
                {
                    logmsg("Error. Path too long. Trying to join '", path, "' with '", file, '"');
                    return 0;
                }
                        
                strcat(buf, "/");
                strcat(buf, file);

                setFolder(target_idx, path);

                logmsg("Found file: ", buf);
                img.has_image_directory = true; // findNextImageAfter cleared this if we got here, so restore it as we did actually find something
                return strlen(buf);
            }
            else
            {
#endif
                logmsg("Image directory was empty for ID", target_idx);
                return 0;
#if defined(CONTROL_BOARD)
            }
#endif
        }
        else if (buflen < nextlen + dirlen + 2)
        {
            logmsg("Directory '", dirname, "' and file '", nextname, "' exceed allowed length");
            return 0;
        }
        else
        {
            // construct a return value
            strncpy(buf, dirname, buflen);
            if (buf[strlen(buf) - 1] != '/') strcat(buf, "/");
            strcat(buf, nextname);
            return dirlen + nextlen;
        }
    }
    else if (img.use_prefix)
    {
        nextlen = findNextImageAfter(img, "/", currentname, nextname, sizeof(nextname));
        if (nextlen == 0)
        {
            logmsg("Next file with the same prefix as ", currentname," not found for ID", target_idx);
        }
        else if (buflen < nextlen + 1)
        {
            logmsg("Next file exceeds, '",nextname, "' exceed allowed length");
        }
        else
        {
            // construct a return value
            strncpy(buf, nextname, buflen);
            return nextlen;
        }
        img.image_index = -1;
        return 0;
    }
    else
    {
        // Only sequential targets may opt out of the standard IMG wraparound.
        // IMAGE_INDEX_MAX is used at startup to select IMG0; MAX+1 is
        // reserved as the persistent exhausted state after the final eject.
        const bool finiteTapeSet =
            img.deviceType == S2S_CFG_SEQUENTIAL &&
            !g_scsi_settings.getDevice(target_idx)->tapeImageLoop;
        if (finiteTapeSet && img.image_index > IMAGE_INDEX_MAX)
            return 0;
        while (1)
        {
            img.image_index++;
            if (img.image_index > IMAGE_INDEX_MAX || img.image_index < 0)
            {
                img.image_index = 0;
            }

            // For the dynamic target, check [SCSIn] IMG keys first, then [SCSI<X>].
            int ret = 0;
            buf[0] = '\0';
#ifdef DYNAMIC_SCSI_ID
            if (is_dynamic)
                ret = scsiDiskReadImgX(DYNAMIC_SCSI_INI_SECTION, img.image_index, buf, buflen);
#endif
            if (!ret || buf[0] == '\0')
                ret = scsiDiskReadImgX(section, img.image_index, buf, buflen);

            if (buf[0] != '\0')
            {
                img.deviceType = g_scsi_settings.getDevice(target_idx)->deviceType;
                return ret;
            }
            else if (img.image_index > 0)
            {
                if (finiteTapeSet)
                {
                    // Do not present IMG0 again after the final volume.
                    img.image_index = IMAGE_INDEX_MAX + 1;
                    buf[0] = '\0';
                    return 0;
                }
                // Standard behavior: wrap back to first image.
                img.image_index = -1;
            }
            else
            {
                img.image_index = -1;
                return 0;
            }
        }
    }
}

void scsiDiskLoadConfig(int target_idx)
{
    // Then settings specific to target ID
    scsiDiskSetConfig(target_idx);

#ifdef DYNAMIC_SCSI_ID
    // Apply [SCSIn] on top of the [SCSI<X>] settings that scsiDiskSetConfig loaded,
    // then immediately sync g_scsi_settings → g_DiskImages so that scsiDiskGetNextImageName
    // reads the final device type and settings (not the pre-override values).
    bool is_dynamic = (g_dynamic_scsi_id >= 0 && target_idx == (int)g_dynamic_scsi_id);
    if (is_dynamic)
    {
        g_scsi_settings.applyDynamicSectionOverrides(target_idx);
        scsiDiskSetImageConfig(target_idx);
    }
#endif
    // Check if we have image specified by name
    char filename[MAX_FILE_PATH];
    image_config_t &img = g_DiskImages[target_idx];
    img.image_index = IMAGE_INDEX_MAX;
    int blocksize = 0;
    if (scsiDiskGetNextImageName(img, filename, sizeof(filename)))
    {
        // Record that a real image was configured for this ID -- before
        // the open attempt below, which may fail -- so a failure here
        // doesn't look identical to "never configured" (see the field's
        // own comment in ZuluSCSI_disk.h for why that distinction
        // matters: autoCreateAS400ProfileImages() must not paper over a
        // failed PART:n/RAW:/file open by creating an unrelated new file).
        img.image_config_attempted = true;

        if (img.deviceType == S2S_CFG_SEQUENTIAL)
        {
            // set custom tape density
            img.tapeDensity = g_scsi_settings.getDevice(target_idx)->tapeDensity;
            img.tapeBufferedMode = g_scsi_settings.getDevice(target_idx)->tapeBufferedMode;

            if (scsiDev.targets[target_idx].liveCfg.bytesPerSector != 0)
            {
                // For tape drives, keep byte per sector between SD card reinserts as it can be set by the OS
                blocksize = scsiDev.targets[target_idx].liveCfg.bytesPerSector;
                g_scsi_settings.getDevice(target_idx)->blockSize = blocksize;
            }
        }
        else
        {
            if (g_scsi_settings.getDevice(target_idx)->blockSize == 0)
            {
                // set the default block size now that we know the device type
                g_scsi_settings.getDevice(target_idx)->blockSize = img.deviceType == S2S_CFG_OPTICAL ?  DEFAULT_BLOCKSIZE_OPTICAL : DEFAULT_BLOCKSIZE;
            }
            blocksize = getBlockSize(filename, target_idx);
        }

        // Unlike findHDDImages() (ZuluSCSI.cpp), which handles images found
        // by scanning the root SD directory, this function handles images
        // found via the per-ID default subdirectory convention (TP0/, HD0/,
        // etc., set up by scsiDiskSetConfig()/scsiDiskCheckDir() above) or an
        // explicit ImgDir=. That path never used to call
        // parseCustomInquiryData() at all, so any AS/400 identity data for
        // an ID configured this way was silently never loaded -- confirmed
        // against a real boot log where an AS/400 tape drive in TP0/ served
        // Zulu's generic identity instead of the compiled-in AS/400 tape
        // defaults.
        parseCustomInquiryData(target_idx, (S2S_CFG_TYPE) img.deviceType);

#ifdef PLATFORM_AS400
        if (isAS400ProfileMissing(target_idx))
        {
            logmsg("-- Not opening '", filename, "' for id: ", target_idx, ", its AS400_DiskProfile was not found");
            return;
        }
#endif

        logmsg("-- Opening '", filename, "' for id: ", target_idx);
        scsiDiskOpenHDDImage(target_idx, filename, 0, blocksize, (S2S_CFG_TYPE) img.deviceType, img.use_prefix);
    }
}

uint32_t getBlockSize(const char *filename, uint8_t scsi_id)
{
    // Parse block size (HD00_NNNN)
    uint32_t block_size = g_scsi_settings.getDevice(scsi_id)->blockSize;
    const char *blksizestr = strchr(filename, '_');
    if (blksizestr)
    {
        size_t char_till_underscore = blksizestr - filename;
        if (char_till_underscore > 2 && char_till_underscore <= 4)
        {
            int blktmp = strtoul(blksizestr + 1, NULL, 10);
            if (8 <= blktmp && blktmp <= 64 * 1024)
            {
                block_size = blktmp;
                logmsg("-- Using custom block size, ",(int) block_size," from filename: ", filename);
            }
        }
    }
    return block_size;
}

uint8_t getEjectButton(uint8_t idx)
{
    return g_DiskImages[idx].ejectButton;
}

void setEjectButton(uint8_t idx, int8_t eject_button)
{
    g_DiskImages[idx].ejectButton = eject_button;
    g_scsi_settings.getDevice(idx)->ejectButton = eject_button;
    platform_set_eject_button(eject_button);

}

// Check if we have multiple drive images to cycle when drive is ejected.
bool switchNextImage(image_config_t &img, const char* next_filename)
{
    // Check if we have a next image to load, so that drive is closed next time the host asks.
    
    int target_idx = img.scsiId & S2S_CFG_TARGET_ID_BITS;
    char filename[MAX_FILE_PATH];
    if (next_filename == nullptr)
    {
        scsiDiskGetNextImageName(img, filename, sizeof(filename));
    }
    else
    {
        strncpy(filename, next_filename, MAX_FILE_PATH);
    }

#ifdef ENABLE_AUDIO_OUTPUT
    // if in progress for this device, terminate audio playback immediately (Annex C)
    audio_stop(target_idx);
    // Reset position tracking for the new image
    audio_get_status_code(target_idx); // trash audio status code
#endif

    if (filename[0] != '\0')
    {
        logmsg("Switching to next image for id ", target_idx, ": ", filename);
        img.file.close();

        // set default blocksize for CDs
        int block_size = getBlockSize(filename, target_idx);
        bool status = scsiDiskOpenHDDImage(target_idx, filename, 0, block_size, (S2S_CFG_TYPE) img.deviceType, img.use_prefix);

        if (status)
        {
            if (next_filename != nullptr)
            {
                // present the drive as ejected until the host queries it again,
                // to make sure host properly detects the media change
                img.ejected = true;
                img.reinsert_after_eject = true;
                if (img.deviceType == S2S_CFG_OPTICAL) img.cdrom_events = 2; // New Media
            }
            return true;
        }
    }
    else
    {
        logmsg("Switch to next image failed because target filename was empty.");
    }

    return false;
}


bool scsiDiskCheckAnyImagesConfigured()
{
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (g_DiskImages[i].file.isOpen() && (g_DiskImages[i].scsiId & S2S_CFG_TARGET_ENABLED))
        {
            return true;
        }
    }

    return false;
}

image_config_t &scsiDiskGetImageConfig(int target_idx)
{
    assert(target_idx >= 0 && target_idx < S2S_MAX_TARGETS);
    return g_DiskImages[target_idx];
}

bool scsiDiskExposesCardFileSystem()
{
    FsVolume *vol = SD.vol();
    if (!g_sdcard_present || !vol)
    {
        return false;
    }

    // The file system occupies the sectors from the start of the card (or the
    // start of its partition) to the end of its last cluster. Counting from
    // sector 0 can only make this answer "yes" more often, never less often.
    uint64_t fs_end = (uint64_t)vol->dataStartSector() + (uint64_t)vol->clusterCount() * vol->sectorsPerCluster();

    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        uint32_t bgn = 0;
        uint32_t end = 0;
        if (g_DiskImages[i].file.isOpen() && g_DiskImages[i].file.rawSectorRange(&bgn, &end) && bgn < fs_end)
        {
            return true;
        }
    }
    return false;
}

static void diskEjectAction(uint8_t buttonId)
{
    controlBoardEjectButtonPressed();
    bool found = false;
    for (uint8_t i = 0; i < S2S_MAX_TARGETS; i++)
    {
        image_config_t &img = g_DiskImages[i];
        if (img.ejectButton == 0) continue;
        uint8_t eject_button_bit = 1 << (img.ejectButton - 1);
        if (eject_button_bit & buttonId)
        {
            if (img.deviceType == S2S_CFG_OPTICAL)
            {
                found = true;
                logmsg("Eject button ", (int)img.ejectButton, " pressed, passing to CD drive SCSI ID: ", (int)i);
                cdromPerformEject(img);
            }
            else if (img.deviceType == S2S_CFG_ZIP100 
                    || S2S_CFG_IS_JAZ(img.deviceType)
                    || img.deviceType == S2S_CFG_REMOVABLE 
                    || img.deviceType == S2S_CFG_FLOPPY_14MB 
                    || img.deviceType == S2S_CFG_MO
                    || img.deviceType == S2S_CFG_SEQUENTIAL)
            {
                found = true;
                logmsg("Eject button ", (int)img.ejectButton, " pressed, passing to device SCSI ID: ", (int)i);
                doPerformEject(img);
            }
            else if (img.deviceType == S2S_CFG_FIXED
                    && img.ejectFixedDiskEnable)
            {
                found = true;
                uint8_t target = img.scsiId & S2S_CFG_TARGET_ID_BITS;
                if (!img.ejectFixedDiskPending && !img.ejectFixedDiskWriteBlocked)
                {
                    logmsg("Eject button ", (int)img.ejectButton, " pressed, scheduling eject for fixed disk SCSI ID: ", (int)i);
                    img.ejectFixedDiskPending = true;
                    img.ejectFixedDiskTimer = millis();
                    blink_cancel();
                    // Blink with f/4 until eject completed
                    blinkStatus((uint32_t)(-1), g_scsi_settings.getDevice(target)->ejectBlinkPeriod * 4);
                }
                else
                {
                    logmsg("Eject button ", (int)img.ejectButton, " pressed, but eject in progress or already ejected for SCSI ID: ", (int)i);
                }
            }
        }
    }

    // The simple control board display uses an eject button to step through the SCSI IDs, so one
    // without drives is expected there
    if (!found && g_scsi_settings.getSystem()->controlBoardInterface != CONTROL_BOARD_INTERFACE_SIMPLE_DISPLAY)
    {
        uint8_t button_num = 0;
        for (uint8_t i = 0; i < 8; i++)
        {
            if (buttonId & (1 << i))
            {
                button_num = i + 1;
                break;
            }
        }
        logmsg("Eject button ", (int)button_num, " pressed, but no drives with EjectButton=", (int)button_num, " setting found!");
    }
}

uint8_t diskEjectButtonUpdate(bool immediate)
{
    // treat '1' to '0' transitions as eject actions
    static uint8_t previous = 0x00;
    uint8_t bitmask = platform_get_buttons() & EJECT_BTN_MASK;
    uint8_t ejectors = (previous ^ bitmask) & previous;
    previous = bitmask;

    // defer ejection until the bus is idle
    static uint8_t deferred = 0x00;
    if (!immediate)
    {
        deferred |= ejectors;
        return 0;
    }
    else
    {
        ejectors |= deferred;
        deferred = 0;

        if (ejectors)
        {
            uint8_t mask = 1;
            for (uint8_t i = 0; i < S2S_MAX_TARGETS; i++)
            {
                if (ejectors & mask) diskEjectAction(ejectors & mask);
                mask = mask << 1;
            }
        }

        diskEjectDelayCheck();

        return ejectors;
    }
}

void diskEjectDelayCheck(void)
{
    for (uint8_t i = 0; i < S2S_MAX_TARGETS; i++)
    {
        image_config_t &img = g_DiskImages[i];
        if (img.ejectFixedDiskPending)
        {
            if ((uint32_t)(millis() - img.ejectFixedDiskTimer) > img.ejectFixedDiskDelay) {
                logmsg("Eject delay with no write activity expired, performing eject for SCSI ID: ", (int)i);
                img.ejectFixedDiskPending = false;
                blink_cancel();
                doPerformEject(img);
            }
        }
    }
}

bool scsiDiskCheckAnyNetworkDevicesConfigured()
{
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (g_DiskImages[i].file.isOpen() && (g_DiskImages[i].scsiId & S2S_CFG_TARGET_ENABLED) && (g_DiskImages[i].deviceType == S2S_CFG_NETWORK || g_DiskImages[i].deviceType == S2S_CFG_AMIGAWIFI))
        {
            return true;
        }
    }
    return false;
}


/*******************************/
/* Config handling for SCSI2SD */
/*******************************/

extern "C"
void s2s_configInit(S2S_BoardCfg* config)
{
    char tmp[72];

    if (SD.exists(CONFIGFILE))
    {
        logmsg("Reading configuration from " CONFIGFILE);
    }
    else
    {
        logmsg("Config file " CONFIGFILE " not found, using defaults");
    }

    // Get default values from system preset, if any
    ini_gets("SCSI", "System", "", tmp, sizeof(tmp), CONFIGFILE);
    scsi_system_settings_t *sysCfg = g_scsi_settings.initSystem(tmp);
    initUIPostSDInit(true);
    if (g_scsi_settings.getSystemPreset() != SYS_PRESET_NONE)
    {
        logmsg("Active configuration (using system preset \"", g_scsi_settings.getSystemPresetName(), "\"):");
    }
    else
    {
        logmsg("Active configuration:");
    }

    memset(config, 0, sizeof(S2S_BoardCfg));
    memcpy(config->magic, "BCFG", 4);
    config->flags = 0;
    config->startupDelay = 0;
    config->selectionDelay = sysCfg->selectionDelay;
    config->flags6 = 0;
    config->scsiSpeed = PLATFORM_MAX_SCSI_SPEED;
    int maxSyncSpeed = sysCfg->maxSyncSpeed;
    if (maxSyncSpeed < 5 && config->scsiSpeed > S2S_CFG_SPEED_ASYNC_50)
        config->scsiSpeed = S2S_CFG_SPEED_ASYNC_50;
    else if (maxSyncSpeed < 10 && config->scsiSpeed > S2S_CFG_SPEED_SYNC_5)
        config->scsiSpeed = S2S_CFG_SPEED_SYNC_5;
    else if (maxSyncSpeed < 20 && config->scsiSpeed > S2S_CFG_SPEED_SYNC_10)
        config->scsiSpeed = S2S_CFG_SPEED_SYNC_10;

    logmsg("-- SelectionDelay = ", (int)config->selectionDelay);

    if (sysCfg->enableUnitAttention)
    {
        logmsg("-- EnableUnitAttention = Yes");
        config->flags |= S2S_CFG_ENABLE_UNIT_ATTENTION;
    }
    else
    {
        logmsg("-- EnableUnitAttention = No");
    }

    if (sysCfg->enableSCSI2)
    {
        logmsg("-- EnableSCSI2 = Yes");
        config->flags |= S2S_CFG_ENABLE_SCSI2;
    }
    else
    {
        logmsg("-- EnableSCSI2 = No");
    }

    if (sysCfg->enableSelLatch)
    {
        logmsg("-- EnableSelLatch = Yes");
        config->flags |= S2S_CFG_ENABLE_SEL_LATCH;
    }
    else
    {
        logmsg("-- EnableSelLatch = No");
    }

    if (sysCfg->mapLunsToIDs)
    {
        logmsg("-- MapLunsToIDs = Yes");
        config->flags |= S2S_CFG_MAP_LUNS_TO_IDS;
    }
    else
    {
        logmsg("-- MapLunsToIDs = No");
    }

#ifdef PLATFORM_HAS_PARITY_CHECK
    if (sysCfg->enableParity)
    {
        logmsg("-- EnableParity = Yes");
        config->flags |= S2S_CFG_ENABLE_PARITY;
    }
    else
    {
        logmsg("-- EnableParity = No");
    }
#endif

#if defined(PLATFORM_MAX_BUS_WIDTH) && PLATFORM_MAX_BUS_WIDTH > 0
    uint8_t busWidth = sysCfg->maxBusWidth;
    if (busWidth > PLATFORM_MAX_BUS_WIDTH) busWidth = PLATFORM_MAX_BUS_WIDTH;
    logmsg("-- Bus width = ", (int)busWidth, " (", (int)(8 << busWidth), " bits)");
    config->busWidth = busWidth;
#endif

    memset(tmp, 0, sizeof(tmp));
    ini_gets("SCSI", "WiFiMACAddress", "", tmp, sizeof(tmp), CONFIGFILE);
    if (tmp[0])
    {
        // convert from "01:23:45:67:89" to { 0x01, 0x23, 0x45, 0x67, 0x89 }
        int mac[6];
        if (sscanf(tmp, "%x:%x:%x:%x:%x:%x", &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5]) == 6)
        {
            config->wifiMACAddress[0] = mac[0];
            config->wifiMACAddress[1] = mac[1];
            config->wifiMACAddress[2] = mac[2];
            config->wifiMACAddress[3] = mac[3];
            config->wifiMACAddress[4] = mac[4];
            config->wifiMACAddress[5] = mac[5];
        }
        else
        {
            logmsg("Invalid MAC address format: \"", tmp, "\"");
            memset(config->wifiMACAddress, 0, sizeof(config->wifiMACAddress));
        }
    }

    memset(tmp, 0, sizeof(tmp));
    ini_gets("SCSI", "WiFiSSID", "", tmp, sizeof(tmp), CONFIGFILE);
    if (strlen(tmp) >= sizeof(config->wifiSSID))
    {
        logmsg("ERROR: WiFiSSID is longer than ", (int)(sizeof(config->wifiSSID) - 1), " characters, ignored");
    }
    else if (tmp[0])
    {
        strcpy(config->wifiSSID, tmp);
    }


    memset(tmp, 0, sizeof(tmp));
    ini_gets("SCSI", "WiFiPassword", "", tmp, sizeof(tmp), CONFIGFILE);
    if (strlen(tmp) >= sizeof(config->wifiPassword))
    {
        logmsg("ERROR: WiFiPassword is longer than ", (int)(sizeof(config->wifiPassword) - 1), " characters, not joining Wi-Fi");
        config->wifiSSID[0] = '\0';
    }
    else if (tmp[0])
    {
        strcpy(config->wifiPassword, tmp);
    }

    memset(tmp, 0, sizeof(tmp));
    ini_gets("SCSI", "WiFiSecurity", "", tmp, sizeof(tmp), CONFIGFILE);
    if (tmp[0])
    {
        config->wifiSecurity = g_scsi_settings.stringToWifiSecurity(tmp);
        logmsg("-- WiFiSecurity = ", tmp);
    }

}

extern "C"
void s2s_debugInit(void)
{
}

extern "C"
void s2s_configPoll(void)
{
}

extern "C"
void s2s_configSave(int scsiId, uint16_t byesPerSector)
{
    // Modification of config over SCSI bus is not implemented.
}

extern "C"
const S2S_TargetCfg* s2s_getConfigByIndex(int index)
{
    if (index < 0 || index >= S2S_MAX_TARGETS)
    {
        return NULL;
    }
    else
    {
        return &g_DiskImages[index];
    }
}

extern "C"
const S2S_TargetCfg* s2s_getConfigById(int scsiId)
{
    int i;
    for (i = 0; i < S2S_MAX_TARGETS; ++i)
    {
        const S2S_TargetCfg* tgt = s2s_getConfigByIndex(i);
        if ((tgt->scsiId & S2S_CFG_TARGET_ID_BITS) == scsiId &&
            (tgt->scsiId & S2S_CFG_TARGET_ENABLED))
        {
            return tgt;
        }
    }
    return NULL;
}

bool scsiDiskImageWasConfigured(int scsiId)
{
    if (scsiId < 0 || scsiId >= S2S_MAX_TARGETS)
        return false;
    return g_DiskImages[scsiId].image_config_attempted;
}

/**********************/
/* FormatUnit command */
/**********************/

// Callback once all data has been read in the data out phase.
static void doFormatUnitComplete(void)
{
    scsiDev.phase = STATUS;
}

static void doFormatUnitSkipData(int bytes)
{
    // We may not have enough memory to store the initialisation pattern and
    // defect list data.  Since we're not making use of it yet anyway, just
    // discard the bytes.
    scsiEnterPhase(DATA_OUT);
    int i;
    for (i = 0; i < bytes; ++i)
    {
        scsiReadByte();
    }
}

// Callback from the data out phase.
static void doFormatUnitPatternHeader(void)
{
    int defectLength =
        ((((uint16_t)scsiDev.data[2])) << 8) +
            scsiDev.data[3];

    int patternLength =
        ((((uint16_t)scsiDev.data[4 + 2])) << 8) +
        scsiDev.data[4 + 3];

        doFormatUnitSkipData(defectLength + patternLength);
        doFormatUnitComplete();
}

// Callback from the data out phase.
static void doFormatUnitHeader(void)
{
    int IP = (scsiDev.data[1] & 0x08) ? 1 : 0;
    int DSP = (scsiDev.data[1] & 0x04) ? 1 : 0;

    if (! DSP) // disable save parameters
    {
        // Save the "MODE SELECT savable parameters"
        s2s_configSave(
            scsiDev.target->targetId,
            scsiDev.target->liveCfg.bytesPerSector);
    }

    if (IP)
    {
        // We need to read the initialisation pattern header first.
        scsiDev.dataLen += 4;
        scsiDev.phase = DATA_OUT;
        scsiDev.postDataOutHook = doFormatUnitPatternHeader;
    }
    else
    {
        // Read the defect list data
        int defectLength =
            ((((uint16_t)scsiDev.data[2])) << 8) +
            scsiDev.data[3];
        doFormatUnitSkipData(defectLength);
        doFormatUnitComplete();
    }
}

/************************/
/* ReadCapacity command */
/************************/

static uint64_t getCapacityBlocks(image_config_t &img, uint32_t bytesPerSector)
{
    if (unlikely(isProcessorDevice((S2S_CFG_TYPE)scsiDev.target->cfg->deviceType)))
    {
        return 1;
    }
    return img.file.size() / bytesPerSector;
}

static void storeBe32(uint8_t *dest, uint32_t value)
{
    dest[0] = value >> 24;
    dest[1] = value >> 16;
    dest[2] = value >> 8;
    dest[3] = value;
}

static void storeBe64(uint8_t *dest, uint64_t value)
{
    dest[0] = value >> 56;
    dest[1] = value >> 48;
    dest[2] = value >> 40;
    dest[3] = value >> 32;
    dest[4] = value >> 24;
    dest[5] = value >> 16;
    dest[6] = value >> 8;
    dest[7] = value;
}

static void doReadCapacity()
{
    uint32_t lba = (((uint32_t) scsiDev.cdb[2]) << 24) +
        (((uint32_t) scsiDev.cdb[3]) << 16) +
        (((uint32_t) scsiDev.cdb[4]) << 8) +
        scsiDev.cdb[5];
    int pmi = scsiDev.cdb[8] & 1;

    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint64_t capacity = getCapacityBlocks(img, bytesPerSector);

    if (!pmi && lba)
    {
        // error.
        // We don't do anything with the "partial medium indicator", and
        // assume that delays are constant across each block. But the spec
        // says we must return this error if pmi is specified incorrectly.
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
        scsiDev.phase = STATUS;
    }
    else if (capacity > 0)
    {
        uint32_t highestBlock = capacity - 1 > UINT32_MAX ? UINT32_MAX : (uint32_t)(capacity - 1);

	if (pmi && scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_EWSD)
	{
		highestBlock = 0x00001053;
	}
        storeBe32(scsiDev.data, highestBlock);
        storeBe32(scsiDev.data + 4, bytesPerSector);
        scsiDev.dataLen = 8;
        scsiDev.phase = DATA_IN;
    }
    else
    {
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = NOT_READY;
        scsiDev.target->sense.asc = MEDIUM_NOT_PRESENT;
        scsiDev.phase = STATUS;
    }
}

#ifdef PLATFORM_AS400
/*****************************************/
/* UNMAP / logical block provisioning    */
/*****************************************/

// One UNMAP may release this much in total per descriptor, and carry this many
// descriptors; announced in the Block Limits VPD page. Releasing a range is a
// series of SD erases that nothing can interrupt, so the command time is
// bounded: at most 8 erase units of 4 MB at (at most) SD_ERASE_MAX_MS.
#define UNMAP_MAX_BYTES (32UL * 1024 * 1024)
#define UNMAP_MAX_DESCRIPTORS 4
#define UNMAP_PARAM_MAX (8 + 16 * UNMAP_MAX_DESCRIPTORS)

static bool unmapEligible()
{
    const S2S_TargetCfg *cfg = scsiDev.target->cfg;
    if (cfg->deviceType != S2S_CFG_FIXED || cfg->quirks == S2S_CFG_QUIRKS_AS400 || !sdUnmapAvailable())
    {
        return false;
    }

    // Only an image that is stored as plain sectors on the card can have
    // whole erase units released.
    image_config_t &img = *(image_config_t*)cfg;
    uint32_t bgn = 0;
    uint8_t mode = 0;
    return img.file.isWritable() && !img.ejectFixedDiskWriteBlocked &&
           img.file.linearSdMapping(&bgn, &mode) && mode == ALIGN_UNALIGNED_OFF;
}

extern "C" int scsiDiskUnmapAdvertised(int standardIdentity)
{
    if (!unmapEligible())
    {
        return 0;
    }

    if (!standardIdentity)
    {
        uint16_t len = 0;
        if (getCustomSPD(scsiDev.target->cfg->scsiId, scsiDev.data, &len))
        {
            return 0;
        }
    }
    return 1;
}

extern "C" uint32_t scsiDiskUnmapVpdPage(uint8_t pageCode, uint8_t *buf)
{
    if ((pageCode != 0xB0 && pageCode != 0xB2) || !scsiDiskUnmapAdvertised(0))
    {
        return 0;
    }

    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t unitSectors = 0;
    sdUnmapAvailable(&unitSectors);

    memset(buf, 0, 64);
    buf[1] = pageCode;

    if (pageCode == 0xB0)
    {
        // Block Limits: only the UNMAP fields are filled in, zero means "no
        // limit reported" for the others.
        buf[3] = 0x3C;
        storeBe32(buf + 20, UNMAP_MAX_BYTES / bytesPerSector);
        storeBe32(buf + 24, UNMAP_MAX_DESCRIPTORS);
        uint32_t granularity = unitSectors * 512 / bytesPerSector;
        storeBe32(buf + 28, granularity ? granularity : 1);
        return 64;
    }

    // Logical Block Provisioning: UNMAP supported, thin provisioned.
    buf[3] = 4;
    buf[5] = 0x80;
    buf[6] = 0x02;
    return 8;
}

// Callback from the data out phase of UNMAP: the parameter list.
static void doUnmapParameters(void)
{
    scsiDev.postDataOutHook = nullptr;

    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint64_t capacity = getCapacityBlocks(img, bytesPerSector);
    uint32_t maxBlocks = UNMAP_MAX_BYTES / bytesPerSector;

    // Block descriptors follow an 8 byte header. A descriptor cut off by the
    // end of the parameter list is ignored.
    uint32_t listLen = scsiDev.dataLen;
    uint32_t descLen = (((uint32_t)scsiDev.data[2]) << 8) | scsiDev.data[3];
    if (descLen > listLen - 8)
    {
        descLen = listLen - 8;
    }
    uint32_t count = descLen / 16;

    scsiDev.phase = STATUS;
    if (count > UNMAP_MAX_DESCRIPTORS)
    {
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = INVALID_FIELD_IN_PARAMETER_LIST;
        return;
    }

    // Copied out first: the descriptors are in scsiDev.data, which the SD
    // access below is free to use. Nothing is released unless every
    // descriptor is valid.
    uint64_t lbas[UNMAP_MAX_DESCRIPTORS];
    uint32_t blocks[UNMAP_MAX_DESCRIPTORS];
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t *d = scsiDev.data + 8 + 16 * i;
        uint64_t lba = 0;
        for (int b = 0; b < 8; b++)
        {
            lba = (lba << 8) | d[b];
        }
        uint32_t n = (((uint32_t)d[8]) << 24) | (((uint32_t)d[9]) << 16) | (((uint32_t)d[10]) << 8) | d[11];

        if (n > maxBlocks)
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = INVALID_FIELD_IN_PARAMETER_LIST;
            return;
        }
        if (lba > capacity || n > capacity - lba)
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
            return;
        }
        lbas[i] = lba;
        blocks[i] = n;
    }

    uint32_t released_total = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t released = 0;
        sdUnmapSectors(img.file, bytesPerSector, (uint32_t)lbas[i], blocks[i], &released);
        released_total += released;
    }
    scsiDiskPrefetchInvalidate(scsiDev.target->targetId);

    dbgmsg("------ Unmap of ", (int)count, " range(s) released ", (int)(released_total / 2048), " MB with the SD card's erase");
}
#endif // PLATFORM_AS400

static void doReadCapacity16()
{
    uint64_t lba =
        (((uint64_t) scsiDev.cdb[2]) << 56) +
        (((uint64_t) scsiDev.cdb[3]) << 48) +
        (((uint64_t) scsiDev.cdb[4]) << 40) +
        (((uint64_t) scsiDev.cdb[5]) << 32) +
        (((uint64_t) scsiDev.cdb[6]) << 24) +
        (((uint64_t) scsiDev.cdb[7]) << 16) +
        (((uint64_t) scsiDev.cdb[8]) << 8) +
        scsiDev.cdb[9];
    uint32_t allocationLength =
        (((uint32_t) scsiDev.cdb[10]) << 24) +
        (((uint32_t) scsiDev.cdb[11]) << 16) +
        (((uint32_t) scsiDev.cdb[12]) << 8) +
        scsiDev.cdb[13];
    int pmi = scsiDev.cdb[14] & 1;

    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint64_t capacity = getCapacityBlocks(img, bytesPerSector);

    if (!pmi && lba)
    {
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
        scsiDev.phase = STATUS;
    }
    else if (capacity > 0)
    {
        uint64_t highestBlock = capacity - 1;

        if (pmi && scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_EWSD)
        {
            highestBlock = 0x00001053;
        }

#ifdef PLATFORM_AS400
        int unmap = scsiDiskUnmapAdvertised(0); // may use scsiDev.data as scratch
#endif
        memset(scsiDev.data, 0, 32);
        storeBe64(scsiDev.data, highestBlock);
        storeBe32(scsiDev.data + 8, bytesPerSector);
#ifdef PLATFORM_AS400
        if (unmap)
        {
            // Logical block provisioning enabled (LBPME), without a promise
            // that unmapped blocks read as zeros (LBPRZ = 0).
            scsiDev.data[14] = 0x80;
        }
#endif
        scsiDev.dataLen = allocationLength < 32 ? allocationLength : 32;
        scsiDev.phase = DATA_IN;
        }
        else
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = NOT_READY;
            scsiDev.target->sense.asc = MEDIUM_NOT_PRESENT;
            scsiDev.phase = STATUS;
        }
}

// Serial numbers of Iomega Jaz disks: 18 digits. Serial number and protection state are
// metadata of the image, they are never written into the data area of the image, because
// the host can see and use all of it. A Jaz image in the fixed VHD format (name ends in
// ".vhd") keeps them in the reserved area of its VHD footer, which is hidden from the host.
// All other images have a serial number derived from the file name and keep the
// protection in RAM only (lost at power off).
#define JAZ_META_OFFSET 256 // inside the reserved area (bytes 85..511) of the VHD footer
#define JAZ_META_MAGIC "ZuluJaz1"
#define JAZ_META_MAGIC_LEN 8
#define JAZ_META_SERIAL 8 // 18 bytes
#define JAZ_META_STATE 26
#define JAZ_META_PWLEN 27
#define JAZ_META_PW 28 // up to 32 bytes, plain text

struct jaz_meta_t
{
    bool hasBlock; // the footer has a metadata block
    char serial[19];
    uint8_t state;
    uint8_t passwordLen;
    uint8_t password[32];
};

static uint8_t g_jazFooter[VHD_FOOTER_SIZE]; // static, the stack is small here

static bool jazIsVhdName(const char *name)
{
    size_t len = strlen(name);
    return len >= 4 && strcasecmp(name + len - 4, ".vhd") == 0;
}

static bool jazSerialValid(const char *s)
{
    for (int i = 0; i < 18; i++)
    {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static void jazSerialGenerate(const char *imgname, uint64_t imgsize, bool unique, char serial[19])
{
    // Mix the name and size of the image. A new serial also mixes the time and
    // the identity of the SD card, so that equally named images differ.
    uint32_t h0 = 0x811C9DC5U;
    uint32_t h1 = 0x9E3779B9U;
    uint32_t seed[6] = {(uint32_t)imgsize, (uint32_t)(imgsize >> 32), 0, 0, 0, 0};
    if (unique)
    {
        cid_t sd_cid;
        seed[2] = millis();
        seed[3] = micros();
        if (SD.card()->readCID(&sd_cid))
        {
            seed[4] = sd_cid.psn();
            seed[5] = ((uint32_t)sd_cid.mdtYear() << 8) | sd_cid.mdtMonth();
        }
    }
    for (const char *p = imgname; *p; p++)
    {
        h0 = (h0 ^ (uint8_t)*p) * 0x01000193U;
        h1 = (h1 ^ (uint8_t)*p) * 0x85EBCA6BU;
    }
    for (int i = 0; i < 6; i++)
    {
        h0 = (h0 ^ seed[i]) * 0x01000193U;
        h0 ^= h0 >> 15;
        h1 = (h1 ^ seed[i]) * 0x85EBCA6BU;
        h1 ^= h1 >> 13;
    }

    // "000" and 15 decimal digits
    uint64_t value = (((uint64_t)h0 << 32) | h1) % 1000000000000000ULL;
    serial[0] = serial[1] = serial[2] = '0';
    for (int i = 17; i >= 3; i--)
    {
        serial[i] = '0' + (value % 10);
        value /= 10;
    }
    serial[18] = '\0';
}

static bool jazMetaFromFooter(const uint8_t *footer, jaz_meta_t &m)
{
    const uint8_t *b = footer + JAZ_META_OFFSET;
    memset(&m, 0, sizeof(m));
    if (memcmp(b, JAZ_META_MAGIC, JAZ_META_MAGIC_LEN) != 0) return false;
    if (!jazSerialValid((const char*)b + JAZ_META_SERIAL)) return false;
    memcpy(m.serial, b + JAZ_META_SERIAL, 18);
    m.hasBlock = true;
    uint8_t state = b[JAZ_META_STATE];
    uint8_t len = b[JAZ_META_PWLEN];
    if ((state == 2 || state == 3 || state == 5) && len <= sizeof(m.password) &&
        (state == 2 || len > 0))
    {
        m.state = state;
        m.passwordLen = len;
        memcpy(m.password, b + JAZ_META_PW, len);
    }
    return true;
}

// Reads the VHD footer of a fixed VHD image. The footer is the last 512 bytes of the file.
static bool jazFooterRead(FsFile &f, uint8_t *footer)
{
    uint64_t size = f.fileSize();
    if (size < VHD_FOOTER_SIZE) return false;
    if (!f.seekSet(size - VHD_FOOTER_SIZE) || f.read(footer, VHD_FOOTER_SIZE) != VHD_FOOTER_SIZE) return false;
    if (memcmp(footer, "conectix", 8) != 0) return false;
    uint32_t stored = ((uint32_t)footer[64] << 24) | (footer[65] << 16) | (footer[66] << 8) | footer[67];
    uint8_t copy[4] = {footer[64], footer[65], footer[66], footer[67]};
    memset(footer + 64, 0, 4);
    uint32_t sum = vhd_compute_checksum(footer, VHD_FOOTER_SIZE);
    memcpy(footer + 64, copy, 4);
    return sum == stored;
}

// Returns true if the image is a fixed VHD with a valid footer. m.hasBlock tells whether
// the footer has metadata.
static bool jazMetaRead(const char *imgname, jaz_meta_t &m)
{
    memset(&m, 0, sizeof(m));
    if (!jazIsVhdName(imgname)) return false;
    FsFile f = SD.open(imgname, O_RDONLY);
    if (!f.isOpen()) return false;
    bool ok = jazFooterRead(f, g_jazFooter);
    f.close();
    if (ok) jazMetaFromFooter(g_jazFooter, m);
    return ok;
}

static bool jazMetaWrite(const char *imgname, const jaz_meta_t &m)
{
    if (!jazIsVhdName(imgname)) return false;
    FsFile f = SD.open(imgname, O_RDWR);
    if (!f.isOpen()) return false;
    bool ok = jazFooterRead(f, g_jazFooter);
    if (ok)
    {
        uint8_t *b = g_jazFooter + JAZ_META_OFFSET;
        memset(b, 0, 2 + JAZ_META_PW + sizeof(m.password));
        memcpy(b, JAZ_META_MAGIC, JAZ_META_MAGIC_LEN);
        memcpy(b + JAZ_META_SERIAL, m.serial, 18);
        b[JAZ_META_STATE] = m.state;
        b[JAZ_META_PWLEN] = m.passwordLen;
        memcpy(b + JAZ_META_PW, m.password, m.passwordLen);
        memset(g_jazFooter + 64, 0, 4);
        uint32_t sum = vhd_compute_checksum(g_jazFooter, VHD_FOOTER_SIZE);
        g_jazFooter[64] = sum >> 24; g_jazFooter[65] = sum >> 16;
        g_jazFooter[66] = sum >> 8;  g_jazFooter[67] = sum;
        uint64_t size = f.fileSize();
        ok = f.seekSet(size - VHD_FOOTER_SIZE) &&
             f.write(g_jazFooter, VHD_FOOTER_SIZE) == VHD_FOOTER_SIZE;
        if (ok) f.sync();
    }
    f.close();
    return ok;
}

void scsiDiskJazLoadSerial(image_config_t &img, const char *imgname)
{
    uint64_t size = img.file.size();
    jaz_meta_t m;
    if (jazMetaRead(imgname, m))
    {
        if (m.hasBlock)
        {
            memcpy(img.jazSerial, m.serial, 19);
            return;
        }
        // A VHD without metadata: give it a serial of its own
        jazSerialGenerate(imgname, size, true, m.serial);
        if (img.file.isWritable() && jazMetaWrite(imgname, m))
        {
            memcpy(img.jazSerial, m.serial, 19);
            logmsg("---- Wrote new serial number ", img.jazSerial, " of Jaz disk into the VHD footer of '", imgname, "'");
            return;
        }
    }

    // Not a VHD image, or it cannot be written: use a stable value derived from the name
    jazSerialGenerate(imgname, size, false, img.jazSerial);
    if (jazIsVhdName(imgname))
        logmsg("---- Could not save the serial number in '", imgname, "', using ", img.jazSerial, " derived from the name");
}

static bool jazProtectionLoad(image_config_t &img, const char *filename)
{
    jaz_protection_t &p = jazProt(img);
    if (strncmp(p.imageName, filename, sizeof(p.imageName)) == 0)
    {
        return p.persistent; // same image as before, the state in RAM is current
    }
    memset(&p, 0, sizeof(p));
    strncpy(p.imageName, filename, sizeof(p.imageName) - 1);

    jaz_meta_t m;
    if (jazMetaRead(filename, m))
    {
        p.persistent = true;
        if (m.state != 0)
        {
            p.state = m.state;
            p.passwordLen = m.passwordLen;
            memcpy(p.password, m.password, m.passwordLen);
            logmsg("---- Jaz protection state ", (int)m.state, " restored from the VHD footer");
        }
    }
    return p.persistent;
}

static void jazProtectionSave(image_config_t &img)
{
    jaz_protection_t &p = jazProt(img);
    if (!p.persistent || !img.file.isWritable()) return;
    jaz_meta_t m;
    if (!jazMetaRead(p.imageName, m)) return;
    memcpy(m.serial, img.jazSerial, 19);
    m.state = p.state;
    m.passwordLen = p.passwordLen;
    memcpy(m.password, p.password, p.passwordLen);
    if (!jazMetaWrite(p.imageName, m))
    {
        logmsg("---- Could not save the Jaz protection state in the VHD footer");
    }
}

// Called after an image was created: a Jaz disk in the VHD format gets its own serial
// number in the footer, other images get the serial derived from the name.
bool scsiDiskJazCreateSerial(const char *imgname, char serial[19])
{
    FsFile file = SD.open(imgname, O_RDONLY);
    if (!file.isOpen()) return false;
    uint64_t size = file.fileSize();
    file.close();

    if (!jazIsVhdName(imgname))
    {
        jazSerialGenerate(imgname, size, false, serial);
        return true;
    }
    jaz_meta_t m;
    memset(&m, 0, sizeof(m));
    jazSerialGenerate(imgname, size, true, m.serial);
    memcpy(serial, m.serial, 19);
    return jazMetaWrite(imgname, m);
}

extern "C"
const char *scsiDiskJazSerial()
{
    return ((image_config_t*)scsiDev.target->cfg)->jazSerial;
}

extern "C"
int scsiDiskJazFormatLife()
{
    return ((image_config_t*)scsiDev.target->cfg)->jazFormatLife;
}

extern "C"
int scsiDiskJazDiskLife()
{
    return ((image_config_t*)scsiDev.target->cfg)->jazDiskLife;
}

// Iomega Jaz protection: write protection is enforced for the states 2, 3 and 5.
// Read protection (state 5) is enforced in scsiDiskStartRead().
static bool jazWriteProtected(const image_config_t &img)
{
    return S2S_CFG_IS_JAZ(img.deviceType) && jazProt(img).state != 0 && !jazProt(img).unlocked;
}

extern "C"
int scsiDiskJazProtectionState()
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    jaz_protection_t &p = jazProt(img);
    // 8 is added while the protection is lifted until eject (10, 11, 13). A
    // real Jaz 2GB also accepts the lift command without protection and then
    // reports 8 (measured).
    return p.state + (p.unlocked ? 8 : 0);
}

// Handles the Jaz command 0C (set protection). target is the requested state
// from CDB byte 1: 0 remove, 2/3/5 protect, 8 lift until eject.
// Returns 0 on success, 1 for a wrong password, 2 for an invalid request.
extern "C"
int scsiDiskJazSetProtection(uint8_t target, const uint8_t *password, int len)
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    jaz_protection_t &p = jazProt(img);
    if (len > (int)sizeof(p.password)) return 2;

    bool hasPassword = (p.state == 3 || p.state == 5);
    bool authorized = !hasPassword || p.unlocked ||
        (len == p.passwordLen && memcmp(password, p.password, len) == 0);

    dbgmsg("------ Jaz protection ", (int)p.state, " -> ", (int)target,
           ", password length ", len, authorized ? ", allowed" : ", WRONG PASSWORD");
    if (!authorized) return 1;

    int result = 2;
    switch (target)
    {
    case 0:
    case 2:
        p.state = target;
        p.unlocked = false;
        p.readSession = false;
        p.passwordLen = 0;
        result = 0;
        break;
    case 3:
    case 5:
        if (len == 0) return 2;
        p.state = target;
        p.unlocked = false;
        p.readSession = (target == 5);
        p.passwordLen = len;
        memcpy(p.password, password, len);
        result = 0;
        break;
    case 8:
        p.unlocked = true;
        return 0;
    }
    if (result == 0) jazProtectionSave(img);
    return result;
}

extern "C"
int scsiDiskIsMediumPresent()
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    return !img.ejected && img.file.isOpen();
}

/*************************/
/* TestUnitReady command */
/*************************/
extern "C"
int doTestUnitReady()
{
    int ready = 1;
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    if (unlikely(!scsiDev.target->started || !img.file.isOpen()))
    {
        ready = 0;
        scsiDev.status = CHECK_CONDITION;
        if (scsiDev.target->started
            && !img.file.isOpen()
            && scsiDiskTypeIsRemovable((S2S_CFG_TYPE)img.deviceType))
        {
            // Removable device and the image file is not open, likely because the SD card was removed.
            scsiDev.target->sense.code = NOT_READY;
            scsiDev.target->sense.asc = MEDIUM_NOT_PRESENT;
        }
        else if (scsiDev.target->sense.code == NO_SENSE)
        {
            // AS/400: preserve pending sense (e.g. UNIT ATTENTION / POWER ON RESET)
            // so the host sees it before we overwrite with NOT_READY
            scsiDev.target->sense.code = NOT_READY;
            scsiDev.target->sense.asc = LOGICAL_UNIT_NOT_READY_INITIALIZING_COMMAND_REQUIRED;
        }
        scsiDev.phase = STATUS;
    }
    else if (img.ejected)
    {
        ready = 0;
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = NOT_READY;
        scsiDev.target->sense.asc = MEDIUM_NOT_PRESENT;
        scsiDev.phase = STATUS;

        if (img.reinsert_after_eject)
        {
            // We are now reporting to host that the drive is open.
            // Simulate a "close" for next time the host polls.
            if (img.deviceType == S2S_CFG_OPTICAL) cdromCloseTray(img);
            else scsiDiskCloseTray(img);

        }
    }
    else if (unlikely(!(blockDev.state & DISK_PRESENT)))
    {
        ready = 0;
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = NOT_READY;
        scsiDev.target->sense.asc = MEDIUM_NOT_PRESENT;
        scsiDev.phase = STATUS;
    }
    else if (unlikely(!(blockDev.state & DISK_INITIALISED)))
    {
        ready = 0;
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = NOT_READY;
        scsiDev.target->sense.asc = LOGICAL_UNIT_NOT_READY_CAUSE_NOT_REPORTABLE;
        scsiDev.phase = STATUS;
    }
    return ready;
}

/****************/
/* Seek command */
/****************/

static void doSeek(uint32_t lba)
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t capacity = img.get_capacity_lba();

    if (lba >= capacity)
    {
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
    }
    else
    {
        if (unlikely(scsiDev.target->cfg->deviceType == S2S_CFG_FLOPPY_14MB) ||
            scsiDev.compatMode < COMPAT_SCSI2)
        {
            s2s_delay_ms(10);
        }
        else
        {
#ifdef ENABLE_AUDIO_OUTPUT
            if (scsiDev.target->cfg->deviceType == S2S_CFG_OPTICAL)
            {
                // Uses audio play with a length of 0. CD audio won't actually play,
                // but Read Subchannel will report the proper LBA location 
                if (!img.bin_container.isOpen() || !audio_play(scsiDev.target->targetId, &img, lba, 0, false))
                    dbgmsg("Failed to seek to audio track lba position ", (int) lba);
            }
#endif
            s2s_delay_us(10);
        }
    }
}


/********************************************/
/* Transfer state for read / write commands */
/********************************************/

BlockDevice blockDev = {DISK_PRESENT | DISK_INITIALISED};
Transfer transfer;
static struct {
    uint8_t *buffer;
    uint32_t bytes_sd; // Number of bytes that have been scheduled for transfer on SD card side
    uint32_t bytes_scsi; // Number of bytes that have been scheduled for transfer on SCSI side

#ifdef PLATFORM_AS400
    // For linked command, developed for the AS400
    uint32_t writesame_count; 
    uint8_t  skip_mask[256];
    uint16_t skip_mask_length;
    uint32_t skip_lba;
    uint16_t skip_blocks;    
    uint32_t skip_position;
    uint8_t  skip_command; // Operation code from CDB. This is needed to verify correct follow up linked command.
#endif
    uint32_t bytes_scsi_started;
    uint32_t sd_transfer_start;
    int parityError;
} g_disk_transfer;

static struct {
    bool verify;
    bool write_and_verify;
} g_disk_data_out;

/***********************************/
/* Prefetch buffer for read access */
/***********************************/

#ifdef PREFETCH_BUFFER_SIZE
static struct {
    uint8_t buffer[PREFETCH_BUFFER_SIZE];
    uint32_t firstSector;
    uint32_t bytesPerSector;
    uint32_t numSectors;
    uint8_t scsiId;
} g_scsi_prefetch;
#endif

// Begin writing to prefetch buffer.
// If the buffer is not available, returns NULL.
// Otherwise returns pointer to which caller can write up to maxSectors sectors.
uint8_t *scsiDiskPrefetchBeginWrite(uint8_t scsiId, uint32_t firstSector, uint32_t bytesPerSector, uint32_t *maxSectors)
{
#ifdef PREFETCH_BUFFER_SIZE
    // Verify that there is no current SCSI transfer out of the prefetch buffer
    if (g_scsi_prefetch.numSectors > 0 && !scsiIsWriteFinished(NULL))
    {
        // Check each sector separately
        for (uint32_t i = 0; i < g_scsi_prefetch.numSectors; i++)
        {
            const uint8_t *sector = g_scsi_prefetch.buffer + g_scsi_prefetch.bytesPerSector * i;
            if (!scsiIsWriteFinished(sector + g_scsi_prefetch.bytesPerSector - 1))
            {
                *maxSectors = 0;
                return nullptr;
            }
        }
    }

    g_scsi_prefetch.scsiId = scsiId;
    g_scsi_prefetch.firstSector = firstSector;
    g_scsi_prefetch.bytesPerSector = bytesPerSector;
    g_scsi_prefetch.numSectors = 0;

    *maxSectors = sizeof(g_scsi_prefetch.buffer) / bytesPerSector;
    return g_scsi_prefetch.buffer;
#else
    *maxSectors = 0;
    return NULL;
#endif
}

// Mark prefetch sectors in buffer as valid.
// Should be called after scsiDiskPrefetchBeginWrite().
void scsiDiskPrefetchFinishWrite(uint8_t scsiId, uint32_t firstSector, uint32_t bytesPerSector, uint32_t numSectors)
{
#ifdef PREFETCH_BUFFER_SIZE
    if (scsiId == g_scsi_prefetch.scsiId &&
        bytesPerSector == g_scsi_prefetch.bytesPerSector &&
        firstSector == g_scsi_prefetch.firstSector + g_scsi_prefetch.numSectors)
    {
        g_scsi_prefetch.numSectors += numSectors;
    }
#endif
}

// Check if data is available from prefetch buffer.
// If data is not found, returns NULL.
// Otherwise returns pointer for reading up to numSectors sectors of data, beginning at firstSector.
const uint8_t *scsiDiskPrefetchRead(uint8_t scsiId, uint32_t firstSector, uint32_t bytesPerSector, uint32_t *numSectors)
{
#ifdef PREFETCH_BUFFER_SIZE
    if (scsiId == g_scsi_prefetch.scsiId &&
        bytesPerSector == g_scsi_prefetch.bytesPerSector &&
        firstSector >= g_scsi_prefetch.firstSector &&
        firstSector < g_scsi_prefetch.firstSector + g_scsi_prefetch.numSectors)
    {
        // At least one sector found in prefetch
        uint32_t offset = firstSector - g_scsi_prefetch.firstSector;
        *numSectors = g_scsi_prefetch.numSectors - offset;
        return g_scsi_prefetch.buffer + offset * bytesPerSector;
    }
#endif

    // No sectors in prefetch
    *numSectors = 0;
    return nullptr;
}

// Invalidate SCSI prefetch buffer.
// If scsiId is given, only invalidate if that device has data in buffer.
// If scsiId is not given (value -1), invalidate for all devices.
void scsiDiskPrefetchInvalidate(uint8_t scsiId)
{
#ifdef PREFETCH_BUFFER_SIZE
    if (scsiId == (uint8_t)-1 ||
        (g_scsi_prefetch.scsiId & S2S_CFG_TARGET_ID_BITS) == (scsiId & S2S_CFG_TARGET_ID_BITS))
    {
        g_scsi_prefetch.numSectors = 0;
        g_scsi_prefetch.firstSector = 0;
    }
#endif
}

/*****************/
/* Write command */
/*****************/

void scsiDiskStartWrite(uint32_t lba, uint32_t blocks)
{
    // IOTrace Layer A: one record per Write CDB dispatch, regardless of
    // which specific opcode (Write6/10/12/...) normalized to this common
    // entry point -- scsiDev.cdb[0] still holds that opcode. No-op
    // entirely when IOTrace= is off.
    iotrace_cdb(scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS, scsiDev.cdb[0], (uint16_t)blocks, lba);

    if (unlikely(scsiDev.target->cfg->deviceType == S2S_CFG_FLOPPY_14MB)) {
        // Floppies are supposed to be slow. Some systems can't handle a floppy
        // without an access time
        s2s_delay_ms(10);
    }
#ifdef PLATFORM_AS400
    if(g_disk_transfer.skip_command) {
        if (g_disk_transfer.skip_command == 0xEA)
        {
            if ((lba != g_disk_transfer.skip_lba) || (blocks != g_disk_transfer.skip_blocks)) 
            {
                dbgmsg("Skip Write LBA/block mismatch");
                scsiDev.status = CHECK_CONDITION;
                scsiDev.target->sense.code = ILLEGAL_REQUEST;
                scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
                scsiDev.phase = STATUS;
                g_disk_transfer.skip_command = 0;
                return;
            }
        }        
    }
#endif
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t capacity = img.file.size() / bytesPerSector;

    dbgmsg("------ Write ", (int)blocks, "x", (int)bytesPerSector, " starting at ", (int)lba);

    if (unlikely(blockDev.state & DISK_WP) ||
        unlikely(scsiDev.target->cfg->deviceType == S2S_CFG_OPTICAL) ||
        unlikely(!img.file.isWritable()) ||
        unlikely(img.ejectFixedDiskWriteBlocked) ||
        unlikely(jazWriteProtected(img)))
    {
        logmsg("WARNING: Host attempted write to read-only drive ID ", (int)(img.scsiId & S2S_CFG_TARGET_ID_BITS));
        scsiDev.status = CHECK_CONDITION;
        // SCSI-2 §9.1.12: WRITE PROTECTED (ASC 0x2700) pairs with sense key
        // DATA PROTECT (0x07), not ILLEGAL REQUEST.
        scsiDev.target->sense.code = DATA_PROTECT;
        scsiDev.target->sense.asc = WRITE_PROTECTED;
        scsiDev.phase = STATUS;
    }
    else if (unlikely(((uint64_t) lba) + blocks > capacity))
    {
        logmsg("WARNING: Host attempted write at sector ", (int)lba, "+", (int)blocks,
              ", exceeding image size ", (int)capacity, " sectors (",
              (int)bytesPerSector, "B/sector)");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
    }
    else
    {
        transfer.multiBlock = true;
        transfer.lba = lba;
        transfer.blocks = blocks;
        transfer.currentBlock = 0;
        scsiDev.phase = DATA_OUT;
        scsiDev.dataLen = 0;
        scsiDev.dataPtr = 0;

        scsiDiskPrefetchInvalidate(scsiDev.target->targetId);

        if (img.ejectFixedDiskPending)
        {
            // Reset timer due to write access
            img.ejectFixedDiskTimer = millis();
        }

        image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
        if (!img.file.seek((uint64_t)transfer.lba * bytesPerSector))
        {
            logmsg("Seek to ", transfer.lba, " failed for SCSI ID", (int)scsiDev.target->targetId);
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = MEDIUM_ERROR;
            scsiDev.target->sense.asc = NO_SEEK_COMPLETE;
            scsiDev.phase = STATUS;
        }
    }
}

static void diskSpecialDataOutStop()
{
    g_disk_data_out.verify = false;
    g_disk_data_out.write_and_verify = false;
    scsiDev.dataPtr = 0;
    scsiDev.dataLen = 0;
}

static void diskSpecialDataOutError(uint8_t sense_code, uint16_t asc)
{
    diskSpecialDataOutStop();
    scsiDev.status = CHECK_CONDITION;
    scsiDev.target->sense.code = sense_code;
    scsiDev.target->sense.asc = asc;
    scsiDev.phase = STATUS;
}

static void scsiDiskStartVerify(uint32_t lba, uint32_t blocks)
{
    if (unlikely(scsiDev.target->cfg->deviceType == S2S_CFG_FLOPPY_14MB)) {
        // Floppies are supposed to be slow. Some systems can't handle a floppy
        // without an access time
        s2s_delay_ms(10);
    }

    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t capacity = img.file.size() / bytesPerSector;

    dbgmsg("------ Verify ", (int)blocks, "x", (int)bytesPerSector, " starting at ", (int)lba);

    if (unlikely(((uint64_t) lba) + blocks > capacity))
    {
        logmsg("WARNING: Host attempted verify at sector ", (int)lba, "+", (int)blocks,
              ", exceeding image size ", (int)capacity, " sectors (",
              (int)bytesPerSector, "B/sector)");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
    }
    else if (blocks == 0)
    {
        // No data phase and no medium access are required.
        scsiDev.status = GOOD;
        scsiDev.phase = STATUS;
    }
    else
    {
        transfer.multiBlock = true;
        transfer.lba = lba;
        transfer.blocks = blocks;
        transfer.currentBlock = 0;
        scsiDev.phase = DATA_OUT;
        scsiDev.dataLen = 0;
        scsiDev.dataPtr = 0;
        g_disk_data_out.verify = true;
        g_disk_data_out.write_and_verify = false;

        if (!img.file.seek((uint64_t)transfer.lba * bytesPerSector))
        {
            logmsg("Seek to ", transfer.lba, " failed for SCSI ID", (int)scsiDev.target->targetId);
            diskSpecialDataOutError(MEDIUM_ERROR, NO_SEEK_COMPLETE);
        }
    }
}

static void scsiDiskStartWriteAndVerify(uint32_t lba, uint32_t blocks)
{
    if (unlikely(scsiDev.target->cfg->deviceType == S2S_CFG_FLOPPY_14MB)) {
        // Floppies are supposed to be slow. Some systems can't handle a floppy
        // without an access time
        s2s_delay_ms(10);
    }

    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t capacity = img.file.size() / bytesPerSector;

    dbgmsg("------ Write and verify ", (int)blocks, "x", (int)bytesPerSector, " starting at ", (int)lba);

    if (unlikely(blockDev.state & DISK_WP) ||
        unlikely(scsiDev.target->cfg->deviceType == S2S_CFG_OPTICAL) ||
        unlikely(!img.file.isWritable()) ||
        unlikely(img.ejectFixedDiskWriteBlocked) ||
        unlikely(jazWriteProtected(img)))
    {
        logmsg("WARNING: Host attempted WRITE AND VERIFY to read-only drive ID ", (int)(img.scsiId & S2S_CFG_TARGET_ID_BITS));
        scsiDev.status = CHECK_CONDITION;
        // SCSI-2 §9.1.12: WRITE PROTECTED pairs with sense key DATA PROTECT.
        scsiDev.target->sense.code = DATA_PROTECT;
        scsiDev.target->sense.asc = WRITE_PROTECTED;
        scsiDev.phase = STATUS;
    }
    else if (unlikely(((uint64_t) lba) + blocks > capacity))
    {
        logmsg("WARNING: Host attempted WRITE AND VERIFY at sector ", (int)lba, "+", (int)blocks,
              ", exceeding image size ", (int)capacity, " sectors (",
              (int)bytesPerSector, "B/sector)");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
    }
    else if (blocks == 0)
    {
        // No data phase and no medium access are required.
        scsiDev.status = GOOD;
        scsiDev.phase = STATUS;
    }
    else
    {
        transfer.multiBlock = true;
        transfer.lba = lba;
        transfer.blocks = blocks;
        transfer.currentBlock = 0;
        scsiDev.phase = DATA_OUT;
        scsiDev.dataLen = 0;
        scsiDev.dataPtr = 0;
        g_disk_data_out.verify = false;
        g_disk_data_out.write_and_verify = true;

        scsiDiskPrefetchInvalidate(scsiDev.target->targetId);

        if (img.ejectFixedDiskPending)
        {
            // Reset timer due to write access
            img.ejectFixedDiskTimer = millis();
        }

        if (!img.file.seek((uint64_t)transfer.lba * bytesPerSector))
        {
            logmsg("Seek to ", transfer.lba, " failed for SCSI ID", (int)scsiDev.target->targetId);
            diskSpecialDataOutError(MEDIUM_ERROR, NO_SEEK_COMPLETE);
        }
    }
}

static void scsiDiskVerifyMedium(uint32_t lba, uint32_t blocks)
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t capacity = img.file.size() / bytesPerSector;

    dbgmsg("------ Verify medium ", (int)blocks, "x", (int)bytesPerSector, " starting at ", (int)lba);

    if (unlikely(((uint64_t) lba) + blocks > capacity))
    {
        logmsg("WARNING: Host attempted verify at sector ", (int)lba, "+", (int)blocks,
              ", exceeding image size ", (int)capacity, " sectors (",
              (int)bytesPerSector, "B/sector)");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
    }
    else if (blocks == 0)
    {
        scsiDev.status = GOOD;
        scsiDev.phase = STATUS;
    }
    else
    {
        uint32_t maxBlocksPerChunk = sizeof(scsiDev.data) / bytesPerSector;
        if (maxBlocksPerChunk == 0)
        {
            maxBlocksPerChunk = 1;
        }

        transfer.lba = lba;
        if (!img.file.seek((uint64_t)lba * bytesPerSector))
        {
            logmsg("Seek to ", lba, " failed during VERIFY for SCSI ID ", (int)scsiDev.target->targetId);
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = MEDIUM_ERROR;
            scsiDev.target->sense.asc = NO_SEEK_COMPLETE;
            scsiDev.phase = STATUS;
            return;
        }

        for (uint32_t verifiedBlocks = 0; verifiedBlocks < blocks; )
        {
            platform_poll();
            diskEjectButtonUpdate(false);
            if (scsiDev.resetFlag)
            {
                return;
            }

            uint32_t chunkBlocks = blocks - verifiedBlocks;
            if (chunkBlocks > maxBlocksPerChunk)
            {
                chunkBlocks = maxBlocksPerChunk;
            }
            uint32_t chunkBytes = chunkBlocks * bytesPerSector;
            if (img.file.read(scsiDev.data, chunkBytes) != chunkBytes)
            {
                uint32_t failingLba = lba + verifiedBlocks;
                transfer.lba = failingLba;
                scsiDev.target->sense.info = failingLba;
                logmsg("SD card read failed during VERIFY at sector ", (int)failingLba,
                      " SCSI ID", (int)scsiDev.target->targetId, " error ", SD.sdErrorCode());
                scsiDev.status = CHECK_CONDITION;
                scsiDev.target->sense.code = MEDIUM_ERROR;
                scsiDev.target->sense.asc = UNRECOVERED_READ_ERROR;
                scsiDev.phase = STATUS;
                return;
            }

            verifiedBlocks += chunkBlocks;
            transfer.lba = lba + verifiedBlocks;
            platform_reset_watchdog();
        }

        scsiDev.status = GOOD;
        scsiDev.phase = STATUS;
    }
}

static void scsiDiskHandleVerify(uint64_t lba, uint32_t blocks, bool compareData)
{
    if (lba > UINT32_MAX)
    {
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
        return;
    }

    if (compareData)
    {
        scsiDiskStartVerify((uint32_t)lba, blocks);
        return;
    }

    scsiDiskVerifyMedium((uint32_t)lba, blocks);
}

static void diskVerifyDataOut()
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t compareBufferSize = sizeof(scsiDev.data) / 2;
    uint32_t remainingBlocks = transfer.blocks - transfer.currentBlock;
    uint32_t maxBlocksPerChunk = compareBufferSize / bytesPerSector;
    if (maxBlocksPerChunk == 0)
    {
        maxBlocksPerChunk = 1;
    }
    uint32_t chunkBlocks = remainingBlocks;
    if (chunkBlocks > maxBlocksPerChunk)
    {
        chunkBlocks = maxBlocksPerChunk;
    }
    uint32_t chunkBytes = chunkBlocks * bytesPerSector;
    uint8_t *compareBuffer = scsiDev.data;
    uint8_t *diskBuffer = scsiDev.data + compareBufferSize;

    scsiEnterPhase(DATA_OUT);

    int parityError = 0;
    scsiRead(compareBuffer, chunkBytes, &parityError);
    if (parityError && (scsiDev.boardCfg.flags & S2S_CFG_ENABLE_PARITY))
    {
        diskSpecialDataOutError(ABORTED_COMMAND, SCSI_PARITY_ERROR);
        return;
    }

    if (img.file.read(diskBuffer, chunkBytes) != chunkBytes)
    {
        logmsg("SD card read failed during VERIFY at sector ", (int)(transfer.lba + transfer.currentBlock),
              " SCSI ID", (int)scsiDev.target->targetId, " error ", SD.sdErrorCode());
        diskSpecialDataOutError(MEDIUM_ERROR, UNRECOVERED_READ_ERROR);
        return;
    }

    for (uint32_t block = 0; block < chunkBlocks; block++)
    {
        uint8_t *compareSector = compareBuffer + block * bytesPerSector;
        uint8_t *diskSector = diskBuffer + block * bytesPerSector;
        if (memcmp(compareSector, diskSector, bytesPerSector) != 0)
        {
            uint32_t failingLba = transfer.lba + transfer.currentBlock + block;
            transfer.lba = failingLba;
            scsiDev.target->sense.info = failingLba;
            diskSpecialDataOutError(MISCOMPARE, MISCOMPARE_DURING_VERIFY_OPERATION);
            return;
        }
    }

    transfer.currentBlock += chunkBlocks;
    platform_reset_watchdog();

    if (transfer.currentBlock == transfer.blocks)
    {
        diskSpecialDataOutStop();
        scsiDev.status = GOOD;
        scsiDev.phase = STATUS;
    }
}

static void diskWriteVerifyDataOut()
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t halfBufferSize = sizeof(scsiDev.data) / 2;
    uint32_t remainingBlocks = transfer.blocks - transfer.currentBlock;
    uint32_t maxBlocksPerChunk = halfBufferSize / bytesPerSector;
    if (maxBlocksPerChunk == 0)
    {
        maxBlocksPerChunk = 1;
    }
    uint32_t chunkBlocks = remainingBlocks;
    if (chunkBlocks > maxBlocksPerChunk)
    {
        chunkBlocks = maxBlocksPerChunk;
    }
    uint32_t chunkBytes = chunkBlocks * bytesPerSector;
    uint32_t chunkLba = transfer.lba + transfer.currentBlock;
    uint64_t chunkOffset = (uint64_t)chunkLba * bytesPerSector;
    uint8_t *writeBuffer = scsiDev.data;
    uint8_t *verifyBuffer = scsiDev.data + halfBufferSize;

    scsiEnterPhase(DATA_OUT);

    int parityError = 0;
    scsiRead(writeBuffer, chunkBytes, &parityError);
    if (parityError && (scsiDev.boardCfg.flags & S2S_CFG_ENABLE_PARITY))
    {
        diskSpecialDataOutError(ABORTED_COMMAND, SCSI_PARITY_ERROR);
        return;
    }

    if (img.file.write(writeBuffer, chunkBytes) != chunkBytes)
    {
        logmsg("SD card write failed during WRITE AND VERIFY at sector ", (int)chunkLba,
              " SCSI ID", (int)scsiDev.target->targetId, " error ", SD.sdErrorCode());
        diskSpecialDataOutError(MEDIUM_ERROR, WRITE_ERROR_AUTO_REALLOCATION_FAILED);
        return;
    }

    img.file.flush();

    if (!img.file.seek(chunkOffset))
    {
        logmsg("Seek to ", chunkLba, " failed during WRITE AND VERIFY for SCSI ID ", (int)scsiDev.target->targetId);
        diskSpecialDataOutError(MEDIUM_ERROR, NO_SEEK_COMPLETE);
        return;
    }

    if (img.file.read(verifyBuffer, chunkBytes) != chunkBytes)
    {
        logmsg("SD card read failed during WRITE AND VERIFY at sector ", (int)chunkLba,
              " SCSI ID", (int)scsiDev.target->targetId, " error ", SD.sdErrorCode());
        diskSpecialDataOutError(MEDIUM_ERROR, UNRECOVERED_READ_ERROR);
        return;
    }

    for (uint32_t block = 0; block < chunkBlocks; block++)
    {
        uint8_t *writeSector = writeBuffer + block * bytesPerSector;
        uint8_t *verifySector = verifyBuffer + block * bytesPerSector;
        if (memcmp(writeSector, verifySector, bytesPerSector) != 0)
        {
            uint32_t failingLba = chunkLba + block;
            transfer.lba = failingLba;
            scsiDev.target->sense.info = failingLba;
            diskSpecialDataOutError(MISCOMPARE, MISCOMPARE_DURING_VERIFY_OPERATION);
            return;
        }
    }

    transfer.currentBlock += chunkBlocks;
    platform_reset_watchdog();

    if (transfer.currentBlock == transfer.blocks)
    {
        diskSpecialDataOutStop();
        scsiDev.status = GOOD;
        scsiDev.phase = STATUS;
    }
}

// Called to transfer next block from SCSI bus.
// Usually called from SD card driver during waiting for SD card access.
void diskDataOut_callback(uint32_t bytes_complete)
{
    // For best performance, do SCSI reads in blocks of 4 or more bytes
    bytes_complete &= ~3;

    if (scsiDev.target->transfer.bytes_scsi_started < scsiDev.target->transfer.bytes_scsi)
    {
        // How many bytes remaining in the transfer?
        uint32_t remain = scsiDev.target->transfer.bytes_scsi - scsiDev.target->transfer.bytes_scsi_started;
        uint32_t len = remain;

        // Split read so that it doesn't wrap around buffer edge
        uint32_t bufsize = sizeof(scsiDev.data);
        uint32_t start = (scsiDev.target->transfer.bytes_scsi_started % bufsize);
        if (start + len > bufsize)
            len = bufsize - start;

        // Apply platform-specific optimized transfer sizes
        if (len > PLATFORM_OPTIMAL_SCSI_READ_BLOCK_SIZE)
        {
            len = PLATFORM_OPTIMAL_SCSI_READ_BLOCK_SIZE;
        }

        // Don't overwrite data that has not yet been written to SD card
        uint32_t sd_ready_cnt = scsiDev.target->transfer.bytes_sd + bytes_complete;
        if (scsiDev.target->transfer.bytes_scsi_started + len > sd_ready_cnt + bufsize)
            len = sd_ready_cnt + bufsize - scsiDev.target->transfer.bytes_scsi_started;

        // Keep transfers a multiple of sector size.
        // Macintosh SCSI driver seems to get confused if we have a delay
        // in middle of a sector.
        uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
        if (remain >= bytesPerSector && len % bytesPerSector != 0)
        {
            len -= len % bytesPerSector;
        }

        if (len == 0)
            return;

        // dbgmsg("SCSI read ", (int)start, " + ", (int)len);
        scsiStartRead(&scsiDev.data[start], len, &scsiDev.target->transfer.parityError);
        scsiDev.target->transfer.bytes_scsi_started += len;
    }
}

#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
// Can the last SD card write of the current command complete after the status has been sent?
// Not if the host requires the data to be on the medium before the command completes.
static bool diskDataOutCanBuffer()
{
    uint8_t command = scsiDev.cdb[0];
    bool is_write = (command == 0x0A || command == 0x2A || command == 0xAA || command == 0x8A);
    bool fua = (command != 0x0A) && (scsiDev.cdb[1] & 0x08);
    return is_write && !fua;
}

// The command whose last write was buffered most recently. Only one buffered
// write is in progress at a time, so a new failure belongs to this command.
static struct {
    uint8_t target_id;
    uint32_t lba;
    uint32_t reported_failures; // Failure count already turned into an error
} g_wrbuf_owner = {0xFF, 0, 0};

static TargetState *findTargetState(uint8_t target_id)
{
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (scsiDev.targets[i].cfg && scsiDev.targets[i].targetId == target_id)
        {
            return &scsiDev.targets[i];
        }
    }
    return NULL;
}

// Returns true, once, for each buffered write failure not yet reported
static bool takeWriteBufferFailure()
{
    uint32_t failures = platform_get_sd_write_buffer_failures();
    if (failures == g_wrbuf_owner.reported_failures)
    {
        return false;
    }

    logmsg("Buffered SD card write failed after GOOD status: SCSI ID ", (int)g_wrbuf_owner.target_id,
           ", command LBA ", g_wrbuf_owner.lba, ", ", (int)(failures - g_wrbuf_owner.reported_failures),
           " failure(s)");
    g_wrbuf_owner.reported_failures = failures;
    return true;
}

// Make the failed buffered write a deferred error of the target that issued it
static void setWriteBufferDeferredError()
{
    TargetState *target = findTargetState(g_wrbuf_owner.target_id);
    if (target)
    {
        target->deferredErrorPending = 1;
        target->deferredErrorLba = g_wrbuf_owner.lba;
    }
    else
    {
        logmsg("ERROR: SCSI ID ", (int)g_wrbuf_owner.target_id,
               " of the failed buffered write is not active, the error cannot be reported to the host");
    }
}
#endif

void scsiDiskCheckDeferredErrors()
{
#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
    if (takeWriteBufferFailure())
    {
        setWriteBufferDeferredError();
    }
#endif
}

void diskDataOut()
{
    scsiEnterPhase(DATA_OUT);

    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    if (img.deviceType == S2S_CFG_SEQUENTIAL && tapeIsTap())
    {
        tapeTapDataOut();
        return;
    }
    uint32_t blockcount = (transfer.blocks - transfer.currentBlock);
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;

    // If we are using non-power-of-two sector size, wrapping around
    // the buffer edge doesn't work out. Instead limit the transfer
    // to a smaller section and re-enter diskDataOut().
    uint32_t blocksPerBuffer = sizeof(scsiDev.data) / bytesPerSector;
    if (blockcount > blocksPerBuffer &&
        blocksPerBuffer * bytesPerSector != sizeof(scsiDev.data))
    {
        blockcount = blocksPerBuffer;
    }


    uint32_t i;


    uint32_t blocks_per_buffer;


    g_disk_transfer.buffer = scsiDev.data;
    scsiDev.target->transfer.bytes_scsi = blockcount * bytesPerSector;
    scsiDev.target->transfer.bytes_sd = 0;
    scsiDev.target->transfer.bytes_scsi_started = 0;
    scsiDev.target->transfer.sd_transfer_start = 0;
    scsiDev.target->transfer.parityError = 0;

    while (scsiDev.target->transfer.bytes_sd < scsiDev.target->transfer.bytes_scsi
           && scsiDev.phase == DATA_OUT
           && !scsiDev.resetFlag)
    {
        platform_poll();
        diskEjectButtonUpdate(false);

        // Figure out how many contiguous bytes are available for writing to SD card
        uint32_t bufsize = sizeof(scsiDev.data);
        uint32_t start = scsiDev.target->transfer.bytes_sd % bufsize;
        uint32_t len = 0;

        // How much data until buffer edge wrap?
        uint32_t available = scsiDev.target->transfer.bytes_scsi_started - scsiDev.target->transfer.bytes_sd;
        if (start + available > bufsize)
            available = bufsize - start;

        // Count number of finished sectors
        if (scsiIsReadFinished(&scsiDev.data[start + available - 1]))
        {
            len = available;
        }
        else
        {
            while (len < available && scsiIsReadFinished(&scsiDev.data[start + len + SD_SECTOR_SIZE - 1]))
            {
                len += SD_SECTOR_SIZE;
            }
        }

        // In case the last sector is partial (256 byte SCSI sectors)
        if (len > available)
        {
            len = available;
        }

        // Apply platform-specific write size blocks for optimization
        if (len > PLATFORM_OPTIMAL_MAX_SD_WRITE_SIZE)
        {
            len = PLATFORM_OPTIMAL_MAX_SD_WRITE_SIZE;
        }

        uint32_t remain_in_transfer = scsiDev.target->transfer.bytes_scsi - scsiDev.target->transfer.bytes_sd;
        if (len < bufsize - start && len < remain_in_transfer)
        {
            // Use large write blocks in middle of transfer and smaller at the end of transfer.
            // This improves performance for large writes and reduces latency at end of request.
            uint32_t min_write_size = PLATFORM_OPTIMAL_MIN_SD_WRITE_SIZE;
            if (remain_in_transfer <= PLATFORM_OPTIMAL_MAX_SD_WRITE_SIZE)
            {
                min_write_size = PLATFORM_OPTIMAL_LAST_SD_WRITE_SIZE;
            }

            if (len < min_write_size)
            {
                len = 0;
            }
        }

#ifdef PLATFORM_AS400
        // len above is sized purely by SD write-size optimization
        // (PLATFORM_OPTIMAL_MAX/LAST_SD_WRITE_SIZE), with no awareness of
        // bytesPerSector -- so it is generally not a sector multiple. A
        // Skip Write must commit only whole sectors regardless (it walks
        // the skip mask sector-by-sector; a partial trailing sector would
        // be dropped or offset every following sector). But a gapped
        // image (AlignUnalignedAccesses) needs exactly the same rounding
        // for a PLAIN Write10/WriteVerify too: ImageBackingStore::write()
        // hard-rejects any count that isn't a whole multiple of blockSize
        // for a gapped device (see gappedTransfer()), and this chunking
        // can easily produce one that isn't (e.g. exactly
        // PLATFORM_OPTIMAL_LAST_SD_WRITE_SIZE = 8192 bytes, not a
        // multiple of 522) -- confirmed via real hardware: the write was
        // silently failing here, contributing to a real IPL halt. Round
        // down unconditionally so scsiFinishRead(), the write below, and
        // the bytes_sd credit all agree on the same already-aligned
        // amount. The remainder stays in the SCSI buffer and is picked up
        // whole once the next chunk has enough bytes to complete the
        // sector -- harmless for a non-gapped AS/400 image too, just a
        // slightly more conservative chunk size.
        len -= len % bytesPerSector;
#endif

        if (len == 0)
        {
            // Nothing ready to transfer, check if we can read more from SCSI bus
            diskDataOut_callback(0);
        }
        else
        {
            // Finalize transfer on SCSI side
            scsiFinishRead(&scsiDev.data[start], len, &scsiDev.target->transfer.parityError);

            // Check parity error status before writing to SD card
            if (scsiDev.target->transfer.parityError)
            {
                scsiDev.status = CHECK_CONDITION;
                scsiDev.target->sense.code = ABORTED_COMMAND;
                scsiDev.target->sense.asc = SCSI_PARITY_ERROR;
                scsiDev.phase = STATUS;
                break;
            }

            // Start writing to SD card and simultaneously start new SCSI transfers
            // when buffer space is freed.
            uint8_t *buf = &scsiDev.data[start];
            scsiDev.target->transfer.sd_transfer_start = start;
            // dbgmsg("SD write ", (int)start, " + ", (int)len, " ", bytearray(buf, len));
            platform_set_sd_callback(&diskDataOut_callback, buf);
            //KM//debuglog("DiskDataOut LEN:",len);

#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
            if (scsiDev.target->transfer.bytes_sd + len >= scsiDev.target->transfer.bytes_scsi &&
                diskDataOutCanBuffer())
            {
                // Last write before returning to the main loop. Let the SD card write
                // complete in the background while the main loop handles the next command.
                // Disabled again at the end of this function. A failure is reported to
                // the host as a deferred error, see scsiDiskCheckDeferredErrors().
                g_wrbuf_owner.target_id = scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS;
                g_wrbuf_owner.lba = transfer.lba;
                platform_set_sd_write_buffering(true);
            }
#endif

#ifdef PLATFORM_AS400
            if (g_disk_transfer.writesame_count)
            {
                // Prefill the SCSI buffer with copies of the sector so that we
                // can issue larger SD card transfers. Make sure SD card sector
                // boundaries are aligned to a word boundary.
                int offset = img.file.position() % SD_SECTOR_SIZE;
                uint8_t *writesame_buf = scsiDev.data + offset;
                blocks_per_buffer = (sizeof(scsiDev.data) - offset) / bytesPerSector;
                blocks_per_buffer -= blocks_per_buffer % 4;
                if (blocks_per_buffer > g_disk_transfer.writesame_count)
                    blocks_per_buffer = g_disk_transfer.writesame_count;
                for (i=0; i < blocks_per_buffer; i++)
                {
                    memmove(writesame_buf + (i * bytesPerSector), buf, bytesPerSector);
                }
                uint32_t blocks_written = 0;
                
                while (blocks_written < g_disk_transfer.writesame_count) 
                {
                    uint32_t blocks_to_write = blocks_per_buffer;
                    if ((blocks_written + blocks_to_write) > g_disk_transfer.writesame_count)
                    {
                        blocks_to_write = g_disk_transfer.writesame_count - blocks_written;
                    }

                    uint32_t bytes_to_write = blocks_to_write * bytesPerSector;
                    if (img.file.write(writesame_buf, bytes_to_write) != bytes_to_write)
                    {
                        logmsg("SD card write failed during Write Same: ", SD.sdErrorCode());
                        scsiDev.status = CHECK_CONDITION;
                        scsiDev.target->sense.code = MEDIUM_ERROR;
                        scsiDev.target->sense.asc = WRITE_ERROR_AUTO_REALLOCATION_FAILED;
                        scsiDev.phase = STATUS;
                        break;
                    }
                    blocks_written += blocks_to_write;
                    platform_reset_watchdog();
                }
                g_disk_transfer.writesame_count = 0;
            }
            else if(g_disk_transfer.skip_command == 0xEA)
            {
                // Skip Write: selectively write sectors based on skip mask.
                // len is already a whole number of sectors (aligned above,
                // before scsiFinishRead()), so every byte received in this
                // chunk is consumed here.
                int sectors_remaining = len / bytesPerSector;
                uint8_t *ptr = buf;
                bool write_ok = true;

                while (sectors_remaining > 0)
                {
                    int16_t run = skip_next(sectors_remaining);
                    if (run < 0)
                    {
                        // A rejected seek (out-of-range target) leaves the
                        // position unchanged, not moved -- if left
                        // undetected, the next positive run below would
                        // silently write to the wrong (stale, but still
                        // in-range) sectors instead of failing the
                        // command. Fail explicitly instead.
                        if (!img.file.seek(img.file.position() + (abs(run) * bytesPerSector)))
                        {
                            logmsg("Skip Write mask seek past end of device");
                            write_ok = false;
                            break;
                        }
                    }
                    else if (run > 0)
                    {
                        uint32_t write_bytes = run * bytesPerSector;
                        if (img.file.write(ptr, write_bytes) != write_bytes)
                        {
                            logmsg("SD card write failed during Skip Write: ", SD.sdErrorCode());
                            write_ok = false;
                            break;
                        }
                        sectors_remaining -= run;
                        ptr += write_bytes;
                    }
                    else
                    {
                        break;
                    }
                }

                // The skip mask must cover every sector in this chunk. If the loop
                // exits with sectors unfilled, the mask ran out early - matching the
                // guard already applied to the Skip Read side.
                if (write_ok && sectors_remaining > 0)
                {
                    logmsg("Skip Write mask exhausted with ", (int)sectors_remaining,
                           " sectors unfilled");
                    write_ok = false;
                }

                if (!write_ok)
                {
                    scsiDev.status = CHECK_CONDITION;
                    scsiDev.target->sense.code = MEDIUM_ERROR;
                    scsiDev.target->sense.asc = WRITE_ERROR_AUTO_REALLOCATION_FAILED;
                    scsiDev.phase = STATUS;
                }
            }
            else
#endif
            if (img.file.write(buf, len) != len)
            {
                logmsg("SD card write failed: ", SD.sdErrorCode());
                scsiDev.status = CHECK_CONDITION;
                scsiDev.target->sense.code = MEDIUM_ERROR;
                scsiDev.target->sense.asc = WRITE_ERROR_AUTO_REALLOCATION_FAILED;
                scsiDev.phase = STATUS;
            }
            platform_set_sd_callback(NULL, NULL);
            scsiDev.target->transfer.bytes_sd += len;

            // Reset the watchdog while the transfer is progressing.
            // If the host stops transferring, the watchdog will eventually expire.
            // This is needed to avoid hitting the watchdog if the host performs
            // a large transfer compared to its transfer speed.
            platform_reset_watchdog();
        }
    }

    // Release SCSI bus
    scsiFinishRead(NULL, 0, &scsiDev.target->transfer.parityError);
    transfer.currentBlock += blockcount;
#ifdef PLATFORM_AS400
    // A Skip Write larger than fits in one SD write buffer spans multiple
    // diskDataOut() invocations (skip commands allow up to 256 blocks; at
    // 522 bytes/sector the buffer holds only ~125 per invocation, so any
    // mask above that size needs a second call). skip_command/skip_position/
    // skip_mask must survive until the whole command is done, or the next
    // invocation falls through to a plain contiguous write for the
    // remainder, silently ignoring the mask for however much data is left.
    // Only clear once the command has actually finished, failed, or been
    // reset - not after every invocation.
    if (g_disk_transfer.skip_command &&
        (transfer.currentBlock == transfer.blocks ||
         scsiDev.phase != DATA_OUT || scsiDev.resetFlag))
    {
        g_disk_transfer.skip_command = 0;
    }
#endif
    scsiDev.dataPtr = scsiDev.dataLen = 0;

    if (transfer.currentBlock == transfer.blocks)
    {
        // Verify that all data has been flushed to disk from SdFat cache.
        // Normally does nothing as we do not change image file size and
        // data writes are not cached.
        img.file.flush();
    }

#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
    // Any SD card access after this waits for the buffered write to complete
    platform_set_sd_write_buffering(false);
#endif
}

/*****************/
/* Read command */
/*****************/

void scsiDiskStartRead(uint32_t lba, uint32_t blocks)
{
    {
        // Iomega Jaz with read/write protection: no reading until the password was
        // given. Right after setting the protection the mounted volume stays
        // readable until the next eject. Sense data measured on a real Jaz 1GB:
        // DATA PROTECT, ASC 0x30 ASCQ 0x80 (vendor specific).
        image_config_t &jazImg = *(image_config_t*)scsiDev.target->cfg;
        if (unlikely(S2S_CFG_IS_JAZ(jazImg.deviceType) && jazProt(jazImg).state == 5 &&
                     !jazProt(jazImg).unlocked && !jazProt(jazImg).readSession))
        {
            dbgmsg("------ Jaz read refused, the cartridge is read/write protected");
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = DATA_PROTECT;
            scsiDev.target->sense.asc = 0x3080;
            scsiDev.phase = STATUS;
            return;
        }
    }
    // IOTrace Layer A: see the matching comment in scsiDiskStartWrite().
    iotrace_cdb(scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS, scsiDev.cdb[0], (uint16_t)blocks, lba);

    if (unlikely(scsiDev.target->cfg->deviceType == S2S_CFG_FLOPPY_14MB)) {
        // Floppies are supposed to be slow. Some systems can't handle a floppy
        // without an access time
        s2s_delay_ms(10);
    }
#ifdef PLATFORM_AS400
    // Mirrors scsiDiskStartWrite()'s equivalent check for 0xEA -- the
    // linked Read10 that must immediately follow a Skip Read (0xE8) is
    // never validated against the LBA/block count the skip mask was
    // actually built for. Without this, a stale skip_command (e.g. left
    // armed by an aborted prior Skip Read or a bus reset -- see the
    // other fixes alongside this one) would silently apply its mask to
    // whatever Read10 the host happens to send next, at a completely
    // unrelated LBA, rather than being rejected. This is also a second,
    // independent line of defense against that same stale-state class
    // of bug, not just a mirror of the write side for its own sake.
    if (g_disk_transfer.skip_command) {
        if (g_disk_transfer.skip_command == 0xE8)
        {
            if ((lba != g_disk_transfer.skip_lba) || (blocks != g_disk_transfer.skip_blocks))
            {
                dbgmsg("Skip Read LBA/block mismatch");
                scsiDev.status = CHECK_CONDITION;
                scsiDev.target->sense.code = ILLEGAL_REQUEST;
                scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
                scsiDev.phase = STATUS;
                g_disk_transfer.skip_command = 0;
                return;
            }
        }
    }
#endif

    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t capacity = img.file.size() / bytesPerSector;

    dbgmsg("------ Read ", (int)blocks, "x", (int)bytesPerSector, " starting at ", (int)lba);

    if (unlikely(((uint64_t) lba) + blocks > capacity))
    {
        logmsg("WARNING: Host attempted read at sector ", (int)lba, "+", (int)blocks,
              ", exceeding image size ", (int)capacity, " sectors (",
              (int)bytesPerSector, "B/sector)");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
    }
    else
    {
        transfer.multiBlock = 1;
        transfer.lba = lba;
        transfer.blocks = blocks;
        transfer.currentBlock = 0;
        scsiDev.phase = DATA_IN;
        scsiDev.dataLen = 0;
        scsiDev.dataPtr = 0;

#ifdef PREFETCH_BUFFER_SIZE
        uint32_t prefetch_sectors = 0;
        const uint8_t *prefetch_ptr = scsiDiskPrefetchRead(img.scsiId, transfer.lba, bytesPerSector, &prefetch_sectors);

        if (prefetch_ptr)
        {
            // We have the some sectors already in prefetch cache
            scsiEnterPhase(DATA_IN);

            if (prefetch_sectors > transfer.blocks) prefetch_sectors = transfer.blocks;
            scsiStartWrite(prefetch_ptr, prefetch_sectors * bytesPerSector);
            dbgmsg("------ Found ", (int)prefetch_sectors, " sectors in prefetch cache");
            transfer.currentBlock += prefetch_sectors;
        }

        if (transfer.currentBlock == transfer.blocks)
        {
            while (!scsiIsWriteFinished(NULL) && !scsiDev.resetFlag)
            {
                platform_poll();
                diskEjectButtonUpdate(false);
            }

            scsiFinishWrite();
# ifdef PLATFORM_AS400
            if(g_disk_transfer.skip_command)
            {
                g_disk_transfer.skip_command = 0;
            }
# endif
        }

#endif

        if (transfer.currentBlock < transfer.blocks &&
            !img.file.seek((uint64_t)(transfer.lba + transfer.currentBlock) * bytesPerSector))
        {
            logmsg("Seek to ", transfer.lba, " failed for SCSI ID", (int)scsiDev.target->targetId);
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = MEDIUM_ERROR;
            scsiDev.target->sense.asc = NO_SEEK_COMPLETE;
            scsiDev.phase = STATUS;
        }
    }
}

void diskDataIn_callback(uint32_t bytes_complete)
{
    // On SCSI-1 devices the phase change has some extra delays.
    // Doing it here lets the SD card transfer proceed in background.
    scsiEnterPhase(DATA_IN);

    // For best performance, do writes in blocks of 4 or more bytes
    if (bytes_complete < scsiDev.target->transfer.bytes_sd)
    {
        bytes_complete &= ~3;
    }

    // Machintosh SCSI driver can get confused if pauses occur in middle of
    // a sector, so schedule the transfers in sector sized blocks.
    if (bytes_complete < scsiDev.target->transfer.bytes_sd)
    {
        uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
        if (bytes_complete % bytesPerSector != 0)
        {
            bytes_complete -= bytes_complete % bytesPerSector;
        }
    }

    if (bytes_complete > scsiDev.target->transfer.bytes_scsi)
    {
        // DMA is reading from SD card, bytes_complete bytes have already been read.
        // Send them to SCSI bus now.
        uint32_t len = bytes_complete - scsiDev.target->transfer.bytes_scsi;
        scsiStartWrite(g_disk_transfer.buffer + scsiDev.target->transfer.bytes_scsi, len);
        scsiDev.target->transfer.bytes_scsi += len;
    }

    // Provide a chance for polling request processing
    scsiIsWriteFinished(NULL);
}

// Start a data in transfer using given temporary buffer.
// diskDataIn() below divides the scsiDev.data buffer to two halves for double buffering.
static void start_dataInTransfer(uint8_t *buffer, uint32_t count)
{
    g_disk_transfer.buffer = buffer;
    scsiDev.target->transfer.bytes_scsi = 0;
    scsiDev.target->transfer.bytes_sd = count;

    // Verify that previous write using this buffer has finished
    uint32_t start = millis();
    while (!scsiIsWriteFinished(buffer + count - 1) && !scsiDev.resetFlag)
    {
        if ((uint32_t)(millis() - start) > 5000)
        {
            logmsg("start_dataInTransfer() timeout waiting for previous to finish");
            scsiDev.resetFlag = 1;
        }

        platform_poll();
        diskEjectButtonUpdate(false);
    }
    if (scsiDev.resetFlag) return;

    // Start transferring from SD card
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    platform_set_sd_callback(&diskDataIn_callback, buffer);

    // Guards the diskDataIn_callback() call below: on a read failure,
    // CHECK_CONDITION/STATUS is already set, but diskDataIn_callback()
    // unconditionally calls scsiEnterPhase(DATA_IN) and pushes `count`
    // bytes onto the bus regardless -- flipping the phase straight back
    // to DATA_IN and shipping whatever is in `buffer` (for a Skip Read
    // specifically, the unfilled tail is stale data left over from the
    // *previous* transfer, exactly what the "fail the command instead"
    // comment below says must not reach the host). Applies to both the
    // Skip Read and plain-read failure paths.
    bool transfer_ok = true;

#ifdef PLATFORM_AS400
    if (g_disk_transfer.skip_command == 0xE8)
    {
        // Skip Read: selectively read sectors based on skip mask
        uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
        int sectors_remaining = count / bytesPerSector;
        uint8_t *ptr = buffer;
        bool read_ok = true;

        while (sectors_remaining > 0)
        {
            int16_t run = skip_next(sectors_remaining);
            if (run < 0)
            {
                // A rejected seek (out-of-range target) leaves the
                // position unchanged -- if left undetected, the next
                // positive run below would silently read the wrong
                // (stale, but still in-range) sectors and deliver them to
                // the host instead of failing the command. Fail
                // explicitly instead.
                if (!img.file.seek(img.file.position() + (abs(run) * bytesPerSector)))
                {
                    logmsg("Skip Read mask seek past end of device");
                    read_ok = false;
                    break;
                }
            }
            else if (run > 0)
            {
                uint32_t read_bytes = run * bytesPerSector;
                if (img.file.read(ptr, read_bytes) != (int)read_bytes)
                {
                    read_ok = false;
                    break;
                }
                sectors_remaining -= run;
                ptr += read_bytes;
            }
            else
            {
                break;
            }
        }

        // The skip mask must cover every sector the host expects. If the
        // loop exits with sectors unfilled, those bytes in `buffer` are
        // stale from the previous transfer — shipping them to the host
        // would silently corrupt the read. Fail the command instead.
        if (read_ok && sectors_remaining > 0)
        {
            logmsg("Skip Read mask exhausted with ", (int)sectors_remaining,
                   " sectors unfilled");
            read_ok = false;
        }

        if (!read_ok)
        {
            logmsg("SD card read failed during Skip Read: ", SD.sdErrorCode());
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = MEDIUM_ERROR;
            scsiDev.target->sense.asc = UNRECOVERED_READ_ERROR;
            scsiDev.phase = STATUS;
            transfer_ok = false;
        }
    }
    else
#endif
    if (img.file.read(buffer, count) != count)
    {
        logmsg("SD card read failed: ", SD.sdErrorCode());
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = MEDIUM_ERROR;
        scsiDev.target->sense.asc = UNRECOVERED_READ_ERROR;
        scsiDev.phase = STATUS;
        transfer_ok = false;
    }

    if (transfer_ok)
    {
        diskDataIn_callback(count);
    }
    platform_set_sd_callback(NULL, NULL);

    platform_poll();
    diskEjectButtonUpdate(false);

    // Reset the watchdog while the transfer is progressing.
    // If the host stops transferring, the watchdog will eventually expire.
    // This is needed to avoid hitting the watchdog if the host performs
    // a large transfer compared to its transfer speed.
    platform_reset_watchdog();
}

static void diskDataIn()
{
    // Figure out how many blocks we can fit in buffer
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t maxblocks = sizeof(scsiDev.data) / bytesPerSector;
    uint32_t maxblocks_half = maxblocks / 2;

    // Start transfer in first half of buffer
    // Waits for the previous first half transfer to finish first.
    uint32_t remain = (transfer.blocks - transfer.currentBlock);
    if (remain > 0)
    {
        uint32_t transfer_blocks = std::min(remain, maxblocks_half);
        uint32_t transfer_bytes = transfer_blocks * bytesPerSector;
        start_dataInTransfer(&scsiDev.data[0], transfer_bytes);
        transfer.currentBlock += transfer_blocks;
    }

    // Start transfer in second half of buffer
    // Waits for the previous second half transfer to finish first
    remain = (transfer.blocks - transfer.currentBlock);
    if (remain > 0)
    {
        uint32_t transfer_blocks = std::min(remain, maxblocks_half);
        uint32_t transfer_bytes = transfer_blocks * bytesPerSector;
        start_dataInTransfer(&scsiDev.data[maxblocks_half * bytesPerSector], transfer_bytes);
        transfer.currentBlock += transfer_blocks;
    }

    if (transfer.currentBlock == transfer.blocks)
    {
        // This was the last block, verify that everything finishes

#ifdef PREFETCH_BUFFER_SIZE
        image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
        int maxPrefetchBytes = img.prefetchbytes;
        if (maxPrefetchBytes < 0)
        {
            // img.prefetchbytes (int) is compared against maxPrefetchSectors
            // * bytesPerSector (uint32_t) below -- a negative value gets
            // converted to a huge unsigned number, defeating the per-image
            // clamp entirely, even though the boot-time log (elsewhere in
            // this file) treats "not > 0" as "prefetch disabled". A
            // negative PrefetchBytes= in the ini would silently run
            // prefetch at the full PREFETCH_BUFFER_SIZE-derived cap while
            // the log claims it's off. Clamp here so both agree.
            maxPrefetchBytes = 0;
        }

#ifdef PLATFORM_AS400
        if (g_disk_transfer.skip_command)
        {
            // A Skip Read's masked walk leaves img.file's position at
            // lba+blocks+(interior skipped sectors), not lba+blocks --
            // prefetchFirstSector below assumes the latter. Filling the
            // cache from the wrong position would silently poison it: a
            // later ordinary Read10 covering [lba+blocks, ...) could be
            // served this mismatched data with GOOD status. The existing
            // Skip-Read invalidate (scsiDiskSkip()) only covers stale
            // data already cached *before* the skip started, not this
            // after-the-fact case -- skip read-ahead entirely instead.
            maxPrefetchBytes = 0;
        }
#endif

        uint8_t *prefetchBuffer = NULL;
        uint32_t prefetchFirstSector = transfer.lba + transfer.blocks;
        uint32_t maxPrefetchSectors = 0;
        uint32_t prefetchSectors = 0;

        while (!scsiIsWriteFinished(NULL) && !scsiDev.resetFlag)
        {
            platform_poll();
            diskEjectButtonUpdate(false);

            // Check if prefetch buffer is available
            if (!prefetchBuffer)
            {
                prefetchBuffer = scsiDiskPrefetchBeginWrite(scsiDev.target->cfg->scsiId,
                    prefetchFirstSector, bytesPerSector, &maxPrefetchSectors);
            }

            if (prefetchBuffer)
            {
                uint32_t img_sector_count = img.file.size() / bytesPerSector;
                if (prefetchFirstSector + maxPrefetchSectors > img_sector_count)
                {
                    // Don't try to read past image end.
                    maxPrefetchSectors = img_sector_count - prefetchFirstSector;
                }

                if (maxPrefetchSectors * bytesPerSector > maxPrefetchBytes)
                {
                    // Per-image limit on prefetching
                    maxPrefetchSectors = maxPrefetchBytes / bytesPerSector;
                }

                if (prefetchSectors >= maxPrefetchSectors)
                {
                    // Prefetch done
                    break;
                }

                // We still have time, prefetch next sectors in case this SCSI request
                // is part of a longer linear read. SCSI callback is still invoked so that
                // it can process the simultaneously running SCSI transfer.
                //
                // "Tell callback not to send to SCSI" -- but diskDataIn_callback()
                // actually gates on scsiDev.target->transfer.bytes_scsi (its
                // `bytes_complete > ...bytes_scsi` check), not on
                // g_disk_transfer's own bytes_sd/bytes_scsi fields, which
                // nothing in this file ever reads. Setting the g_disk_transfer
                // copies here was a no-op; this only worked by coincidence
                // because the real transfer.bytes_scsi left over from the
                // just-completed main transfer already happened to be
                // >= bytesPerSector. Set the field the callback actually
                // checks, so the guard holds regardless of that leftover
                // value.
                scsiDev.target->transfer.bytes_scsi = bytesPerSector;
                platform_set_sd_callback(&diskDataIn_callback, g_disk_transfer.buffer);
                uint8_t *prefetchSectorPtr = prefetchBuffer + bytesPerSector * prefetchSectors;
                int status = img.file.read(prefetchSectorPtr, bytesPerSector);
                if (status != bytesPerSector)
                {
                    logmsg("Prefetch read failed: ", status);
                    break;
                }

                platform_set_sd_callback(NULL, NULL);
                prefetchSectors++;
            }
        }

        scsiDiskPrefetchFinishWrite(scsiDev.target->cfg->scsiId,
            prefetchFirstSector, bytesPerSector, prefetchSectors);
#endif

        while (!scsiIsWriteFinished(NULL) && !scsiDev.resetFlag)
        {
            platform_poll();
            diskEjectButtonUpdate(false);
        }

        scsiFinishWrite();
    }

#ifdef PLATFORM_AS400
    // Skip Read (0xE8) may span multiple diskDataIn() invocations across
    // separate main-loop iterations (masks allow up to 2048 bits, well
    // beyond one SD-buffer-sized chunk) -- clearing skip_command only
    // inside the `transfer.currentBlock == transfer.blocks` block above
    // meant an aborted transfer (a Skip Read failure sets phase=STATUS
    // and stops further diskDataIn() calls before currentBlock ever
    // reaches transfer.blocks) left skip_command stuck at 0xE8. The next
    // command from the host -- an ordinary Read10, which the dispatch
    // gate at scsiDiskCommand() allows through unchanged -- would then
    // silently have the stale mask/skip_position applied to it. Mirrors
    // the equivalent, already-correct clearing condition in
    // diskDataOut()'s Skip Write path: clear on completion, on the
    // phase moving away from DATA_IN (any error), or on a bus reset.
    if (g_disk_transfer.skip_command &&
        (transfer.currentBlock == transfer.blocks ||
         scsiDev.phase != DATA_IN || scsiDev.resetFlag))
    {
        g_disk_transfer.skip_command = 0;
    }
#endif
}


#ifdef PLATFORM_AS400
// AS/400 Write Same(10) entry point
void scsiDiskWriteSame(uint32_t lba, uint32_t blocks) 
{
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
    uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
    uint32_t capacity = img.file.size() / bytesPerSector;

    uint32_t writesame_count = 0;
    if(blocks == 0)
        writesame_count = capacity - lba;
    else
        writesame_count = blocks;

    dbgmsg("------ Write Same ", (int)writesame_count, "x", (int)bytesPerSector, " starting at ", (int)lba);



    if (unlikely(((uint64_t) lba) + blocks > capacity))
    {
        logmsg("WARNING: Host attempted write at sector ", (int)lba, "+", (int)blocks,
              ", exceeding image size ", (int)capacity, " sectors (",
              (int)bytesPerSector, "B/sector)");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
        scsiDev.phase = STATUS;
        return;
    }

    int parityError = 0;
    // Read exactly one block from the host, then replicate it
    scsiEnterPhase(DATA_OUT);
    scsiRead(scsiDev.data, bytesPerSector, &parityError);

    // A block of zeros is the usual way to clear a range quickly. Whole erase
    // units inside it can then be released with the SD card's erase instead of
    // programming every zero into the flash (only with SdTrim = Yes and a card
    // that reads erased blocks back as zeros, see ZuluSCSI_sd_zero.h).
    bool pattern_is_zero = true;
    for (uint32_t i = 0; i < bytesPerSector; i++)
    {
        if (scsiDev.data[i] != 0)
        {
            pattern_is_zero = false;
            break;
        }
    }

    if (pattern_is_zero)
    {
        uint32_t released_sectors = 0;
        bool zero_ok = sdZeroSectors(img.file, bytesPerSector, lba, writesame_count, &released_sectors);
        scsiDiskPrefetchInvalidate(scsiDev.target->targetId);

        if (!zero_ok)
        {
            logmsg("SD card write failed during Write Same: ", SD.sdErrorCode());
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = MEDIUM_ERROR;
            scsiDev.target->sense.asc = WRITE_ERROR_AUTO_REALLOCATION_FAILED;
        }
        else if (released_sectors > 0)
        {
            dbgmsg("------ Write Same of zeros released ", (int)(released_sectors / 2048), " MB with the SD card's erase");
        }
        scsiDev.phase = STATUS;
        return;
    }

    const uint32_t buffer_sectors = sizeof(scsiDev.data) / bytesPerSector;
    uint32_t sectors_to_write = std::min(writesame_count, buffer_sectors);
    uint32_t bytes_to_write = sectors_to_write * bytesPerSector;

    // Fill buffer with as much replicated data as possible to speed up writes
    for (uint32_t i = 1; i < sectors_to_write; i++)
    {
        memcpy(scsiDev.data + i * bytesPerSector, scsiDev.data, bytesPerSector);
    }

    img.file.seek((uint64_t)lba * bytesPerSector);

    while (writesame_count > 0)
    {
        sectors_to_write = std::min(writesame_count, buffer_sectors);
        bytes_to_write = sectors_to_write * bytesPerSector;

        if (img.file.write(scsiDev.data, bytes_to_write) != (int)bytes_to_write)
        {
            logmsg("SD card write failed during Write Same: ", SD.sdErrorCode());
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = MEDIUM_ERROR;
            scsiDev.target->sense.asc = WRITE_ERROR_AUTO_REALLOCATION_FAILED;
            scsiDev.phase = STATUS;
            return;
        }

        writesame_count -= sectors_to_write;
        platform_reset_watchdog();
    }
    scsiDiskPrefetchInvalidate(scsiDev.target->targetId);
    scsiDev.phase = STATUS;

}
#endif

#ifdef PLATFORM_AS400
int skip_total_true_bits(uint8_t *mask, size_t masklen) {
    int total = 0;
    for (size_t i = 0; i < masklen; i++) {        
        unsigned char val = mask[i];        
        while (val) {
            val &= (val - 1);
            total++;
        }
    }
    return total;
}


int skip_contiguous_bits(const uint8_t *data, size_t byte_len, size_t bit_start) {    
    //|Byte 0         |Byte 1         |Byte 2         |
    // 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0
    size_t total_bits = byte_len * 8;
    if (bit_start >= total_bits) return 0;

    size_t byte_index = bit_start / 8;
    int bit_offset = 7 - (bit_start % 8);  // MSB-first
    int target_bit = (data[byte_index] >> bit_offset) & 1;

    size_t count = 0;
    for (size_t i = bit_start; i < total_bits; i++) {
        byte_index = i / 8;
        bit_offset = 7 - (i % 8);  // MSB-first
        int current_bit = (data[byte_index] >> bit_offset) & 1;

        if (current_bit != target_bit) break;
        count++;
    }

    return target_bit ? (int)count : -(int)count;
}

int16_t skip_next(int max) {
    int16_t x;
    if(g_disk_transfer.skip_position == (g_disk_transfer.skip_mask_length * 8)) {
        return 0;//We are finished
    }
    else {
        x = skip_contiguous_bits(g_disk_transfer.skip_mask,
            g_disk_transfer.skip_mask_length,
            g_disk_transfer.skip_position);
        if (x > max) x = max; //Maximum is to cap positive response.
        g_disk_transfer.skip_position += abs(x);
        return x;
    }
}

// AS/400 Skip Read/Write entry point
//
// Per IBM ESS SCSI Command Reference SC26-7297-01 §"Skip Read"/"Skip Write"
// (opcodes X'E8' / X'EA', pages 66-67):
//   - Mask Length=0 specifies a mask length of 256.
//   - Transfer Length=0 specifies that no data is to be transferred. This
//     is not an error.
//   - Maximum transfer length is 256 blocks; larger values return Check
//     Condition / Illegal Request - Invalid Field in CDB.
void scsiDiskSkip(uint32_t lba, uint32_t blocks, uint8_t mask_length,uint8_t skip_command) {

    // IOTrace Layer A: see the matching comment in scsiDiskStartWrite().
    // Logged even for a request this function is about to reject (blocks
    // > 256 below) -- that's still a real, informative wire observation.
    iotrace_cdb(scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS, skip_command, (uint16_t)blocks, lba);

    if (blocks > 256)
    {
        logmsg("Skip command rejected: transfer length ", (int)blocks, " > 256");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
        scsiDev.phase = STATUS;
        g_disk_transfer.skip_command = 0;
        return;
    }

    g_disk_transfer.skip_lba = lba;
    g_disk_transfer.skip_blocks = blocks;
    g_disk_transfer.skip_mask_length = mask_length > 0 ? mask_length : 256;

    int parityError = 0;
    scsiEnterPhase(DATA_OUT);

    scsiRead(g_disk_transfer.skip_mask, g_disk_transfer.skip_mask_length, &parityError);

    if (parityError && (scsiDev.boardCfg.flags & S2S_CFG_ENABLE_PARITY))
    {
        // A corrupted mask would put the linked command's blocks at the
        // wrong LBAs, so fail the Skip instead of using it.
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ABORTED_COMMAND;
        scsiDev.target->sense.asc = SCSI_PARITY_ERROR;
        scsiDev.phase = STATUS;
        g_disk_transfer.skip_command = 0;
    }
    else if (skip_total_true_bits(g_disk_transfer.skip_mask, g_disk_transfer.skip_mask_length) != (int) blocks) {
        logmsg("Skip mask bit count mismatch: expected ", (int)blocks,
               " set bits in ", (int)mask_length, " byte mask");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = INVALID_FIELD_IN_PARAMETER_LIST;
        scsiDev.phase = STATUS;
        g_disk_transfer.skip_command = 0;
    }
    else
    {
        g_disk_transfer.skip_command = skip_command;
        g_disk_transfer.skip_position = 0;

        if (skip_command == 0xE8)
        {
            // A Skip Read must gather its data per the mask; invalidate any
            // sectors already sitting in the prefetch cache from a prior
            // ordinary contiguous read now, so the linked Read10 that
            // follows can't be served contiguous data that would silently
            // bypass the mask. No-op if nothing is cached for this ID, or
            // if PREFETCH_BUFFER_SIZE isn't defined at all.
            scsiDiskPrefetchInvalidate(scsiDev.target->targetId);
        }

        // Optional linked command (CDB byte 9 bit 0) is handled by
        // process_Status(): it sends INTERMEDIATE status followed by
        // LINKED COMMAND COMPLETE. Going straight to MESSAGE_IN without
        // a STATUS phase makes the AS/400 IOA reject the message.
        scsiDev.status = GOOD;
        scsiDev.phase = STATUS;
    }
}
#endif


extern "C"
void scsiDiskReportLUNs()
{
    uint8_t select_report = scsiDev.cdb[2];
    uint32_t allocationLength =
        (((uint32_t) scsiDev.cdb[6]) << 24) +
        (((uint32_t) scsiDev.cdb[7]) << 16) +
        (((uint32_t) scsiDev.cdb[8]) << 8) +
        scsiDev.cdb[9];
    if (select_report != 0x00 || allocationLength < 16)
    {
        if (select_report != 0x00)
            dbgmsg("---- Report LUNs report ", select_report, " not supported yet");
        scsiDev.status = CHECK_CONDITION;
        scsiDev.target->sense.code = ILLEGAL_REQUEST;
        scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
        scsiDev.phase = STATUS;
        return;
    }
    memset(scsiDev.data, 0, 16);
    scsiDev.data[3] = 0x08;// (uint32_t)(msb_data[0] - lsb_data[3]) = 8
    scsiDev.dataLen = 16;
    scsiDev.phase = DATA_IN;
}

/********************/
/* Command dispatch */
/********************/

// Handle direct-access scsi device commands
extern "C"
int scsiDiskCommand()
{
    int commandHandled = 1;
    image_config_t &img = *(image_config_t*)scsiDev.target->cfg;

    g_disk_data_out.verify = false;
    g_disk_data_out.write_and_verify = false;

    uint8_t command = scsiDev.cdb[0];
#ifdef PLATFORM_AS400
    // AS/400 skip command validation: if a skip is pending, only allow
    // the expected follow-up read/write command
    if (g_disk_transfer.skip_command)
    {
        bool allowed = false;
        if (g_disk_transfer.skip_command == 0xE8 && (command == 0x08 || command == 0x28))
            allowed = true;
        if (g_disk_transfer.skip_command == 0xEA && (command == 0x0A || command == 0x2A))
            allowed = true;

        if (!allowed)
        {
            g_disk_transfer.skip_command = 0;
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
            scsiDev.phase = STATUS;
            // Handled: returning 0 would let scsi.c keep dispatching the
            // rejected command to the other handlers.
            return 1;
        }
    }
#endif

    if (unlikely(command == 0x1B))
    {
        // START STOP UNIT
        // Enable or disable media access operations.
        //int immed = scsiDev.cdb[1] & 1;
        bool start = scsiDev.cdb[4] & 1;
        bool eject = scsiDev.cdb[4] & 2;

#ifdef PLATFORM_AS400
        // \todo - figure out is AS400 expects a spin up time or not
        // Possibly make it a zuluscsi.ini setting
#endif
        if (start)
        {
            // Start device and close tray if open
            scsiDev.target->started = 1;
            scsiDiskCloseTray(img);
        }
        else if (eject || img.deviceType == S2S_CFG_ZIP100 || img.eject_on_stop)
        {
            // Eject and switch image
            doPerformEject(img);
        }
        else
        {
            // Stop device
            scsiDev.target->started = 0;
        }
    }
    else if (likely(command == 0x08))
    {
        // READ(6)
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[1] & 0x1F) << 16) +
            (((uint32_t) scsiDev.cdb[2]) << 8) +
            scsiDev.cdb[3];
        uint32_t blocks = scsiDev.cdb[4];
        if (unlikely(blocks == 0)) blocks = 256;
        scsiDiskStartRead(lba, blocks);
    }
    else if (likely(command == 0x28))
    {
        // READ(10)
        // Ignore all cache control bits - we don't support a memory cache.

        uint32_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[7]) << 8) +
            scsiDev.cdb[8];

        scsiDiskStartRead(lba, blocks);
    }
    else if (unlikely(command == 0xA8))
    {
        // READ(12)
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[6]) << 24) +
            (((uint32_t) scsiDev.cdb[7]) << 16) +
            (((uint32_t) scsiDev.cdb[8]) << 8) +
            scsiDev.cdb[9];

        scsiDiskStartRead(lba, blocks);
    }
    else if (unlikely(command == 0x88))
    {
        // READ(16)
        uint64_t lba =
            (((uint64_t) scsiDev.cdb[2]) << 56) +
            (((uint64_t) scsiDev.cdb[3]) << 48) +
            (((uint64_t) scsiDev.cdb[4]) << 40) +
            (((uint64_t) scsiDev.cdb[5]) << 32) +
            (((uint64_t) scsiDev.cdb[6]) << 24) +
            (((uint64_t) scsiDev.cdb[7]) << 16) +
            (((uint64_t) scsiDev.cdb[8]) << 8) +
            scsiDev.cdb[9];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[10]) << 24) +
            (((uint32_t) scsiDev.cdb[11]) << 16) +
            (((uint32_t) scsiDev.cdb[12]) << 8) +
            scsiDev.cdb[13];

        if (lba > UINT32_MAX)
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
            scsiDev.phase = STATUS;
        }
        else
        {
            scsiDiskStartRead((uint32_t)lba, blocks);
        }
    }
    else if (likely(command == 0x0A))
    {
        // WRITE(6)
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[1] & 0x1F) << 16) +
            (((uint32_t) scsiDev.cdb[2]) << 8) +
            scsiDev.cdb[3];
        uint32_t blocks = scsiDev.cdb[4];
        if (unlikely(blocks == 0)) blocks = 256;
        scsiDiskStartWrite(lba, blocks);
    }
    else if (likely(command == 0x2A))
    {
        // WRITE(10)
        // Ignore all cache control bits - we don't support a memory cache.

        uint32_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[7]) << 8) +
            scsiDev.cdb[8];

        scsiDiskStartWrite(lba, blocks);
    }
    else if (unlikely(command == 0xAA))
    {
        // WRITE(12)
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[6]) << 24) +
            (((uint32_t) scsiDev.cdb[7]) << 16) +
            (((uint32_t) scsiDev.cdb[8]) << 8) +
            scsiDev.cdb[9];

        scsiDiskStartWrite(lba, blocks);
    }
    else if (unlikely(command == 0x8A))
    {
        // WRITE(16)
        uint64_t lba =
            (((uint64_t) scsiDev.cdb[2]) << 56) +
            (((uint64_t) scsiDev.cdb[3]) << 48) +
            (((uint64_t) scsiDev.cdb[4]) << 40) +
            (((uint64_t) scsiDev.cdb[5]) << 32) +
            (((uint64_t) scsiDev.cdb[6]) << 24) +
            (((uint64_t) scsiDev.cdb[7]) << 16) +
            (((uint64_t) scsiDev.cdb[8]) << 8) +
            scsiDev.cdb[9];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[10]) << 24) +
            (((uint32_t) scsiDev.cdb[11]) << 16) +
            (((uint32_t) scsiDev.cdb[12]) << 8) +
            scsiDev.cdb[13];

        if (lba > UINT32_MAX)
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
            scsiDev.phase = STATUS;
        }
        else
        {
            scsiDiskStartWrite((uint32_t)lba, blocks);
        }
    }
    else if (unlikely(command == 0x2E || command == 0xAE || command == 0x8E))
    {
        // WRITE AND VERIFY
        uint64_t lba = 0;
        uint32_t blocks = 0;

        if (command == 0x2E)
        {
            lba =
                (((uint32_t) scsiDev.cdb[2]) << 24) +
                (((uint32_t) scsiDev.cdb[3]) << 16) +
                (((uint32_t) scsiDev.cdb[4]) << 8) +
                scsiDev.cdb[5];
            blocks =
                (((uint32_t) scsiDev.cdb[7]) << 8) +
                scsiDev.cdb[8];
        }
        else if (command == 0xAE)
        {
            lba =
                (((uint32_t) scsiDev.cdb[2]) << 24) +
                (((uint32_t) scsiDev.cdb[3]) << 16) +
                (((uint32_t) scsiDev.cdb[4]) << 8) +
                scsiDev.cdb[5];
            blocks =
                (((uint32_t) scsiDev.cdb[6]) << 24) +
                (((uint32_t) scsiDev.cdb[7]) << 16) +
                (((uint32_t) scsiDev.cdb[8]) << 8) +
                scsiDev.cdb[9];
        }
        else
        {
            lba =
                (((uint64_t) scsiDev.cdb[2]) << 56) +
                (((uint64_t) scsiDev.cdb[3]) << 48) +
                (((uint64_t) scsiDev.cdb[4]) << 40) +
                (((uint64_t) scsiDev.cdb[5]) << 32) +
                (((uint64_t) scsiDev.cdb[6]) << 24) +
                (((uint64_t) scsiDev.cdb[7]) << 16) +
                (((uint64_t) scsiDev.cdb[8]) << 8) +
                scsiDev.cdb[9];
            blocks =
                (((uint32_t) scsiDev.cdb[10]) << 24) +
                (((uint32_t) scsiDev.cdb[11]) << 16) +
                (((uint32_t) scsiDev.cdb[12]) << 8) +
                scsiDev.cdb[13];
        }

        if (lba > UINT32_MAX)
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE;
            scsiDev.phase = STATUS;
        }
        else
        {
            scsiDiskStartWriteAndVerify((uint32_t)lba, blocks);
        }
    }
    else if (unlikely(command == 0x04))
    {
        // FORMAT UNIT
        // We don't really do any formatting, but we need to read the correct
        // number of bytes in the DATA_OUT phase to make the SCSI host happy.

        int fmtData = (scsiDev.cdb[1] & 0x10) ? 1 : 0;
        if (fmtData)
        {
            // We need to read the parameter list, but we don't know how
            // big it is yet. Start with the header.
            scsiDev.dataLen = 4;
            scsiDev.phase = DATA_OUT;
            scsiDev.postDataOutHook = doFormatUnitHeader;
        }
        else
        {
            // No data to read, we're already finished!
        }
    }
    else if (unlikely(command == 0x25))
    {
        // READ CAPACITY
        doReadCapacity();
    }
    else if (unlikely(command == 0x9E))
    {
        // SERVICE ACTION IN(16)
        if ((scsiDev.cdb[1] & 0x1F) == 0x10)
        {
            // READ CAPACITY(16)
            doReadCapacity16();
        }
        else
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
            scsiDev.phase = STATUS;
        }
    }
    else if (unlikely(command == 0x0B))
    {
        // SEEK(6)
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[1] & 0x1F) << 16) +
            (((uint32_t) scsiDev.cdb[2]) << 8) +
            scsiDev.cdb[3];

        doSeek(lba);
    }

    else if (unlikely(command == 0x2B))
    {
        // SEEK(10)
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];

        doSeek(lba);
    }
    else if (unlikely(command == 0x36))
    {
        // LOCK UNLOCK CACHE
        // We don't have a cache to lock data into. do nothing.
    }
    else if (unlikely(command == 0x34))
    {
        // PRE-FETCH.
        // We don't have a cache to pre-fetch into. do nothing.
    }
    else if (unlikely(command == 0x1E))
    {
        // PREVENT ALLOW MEDIUM REMOVAL
        // Not much we can do to prevent the user removing the SD card.
        // do nothing.
    }
    else if (unlikely(command == 0x01))
    {
        // REZERO UNIT
        // Set the lun to a vendor-specific state. Ignore.
    }
    else if (unlikely(command == 0x35))
    {
        // SYNCHRONIZE CACHE
#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
        // The last SD card write of a command can still be in progress.
        // Complete it, and report it here if it fails. A failure found earlier
        // was already reported as a deferred error before this command ran.
        bool synced = SD.card()->syncDevice();
        bool failed = false;
        if (takeWriteBufferFailure())
        {
            if (g_wrbuf_owner.target_id == (scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS))
                failed = true;
            else
                setWriteBufferDeferredError(); // Written by another target, report it there
        }
        if (!synced || failed)
        {
            logmsg("SYNCHRONIZE CACHE failed: SD card sync ", synced ? "ok" : "failed",
                   failed ? ", buffered write lost" : "");
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = MEDIUM_ERROR;
            scsiDev.target->sense.asc = WRITE_ERROR_AUTO_REALLOCATION_FAILED;
            scsiDev.phase = STATUS;
        }
#else
        // We don't have a cache. do nothing.
#endif
    }
    else if (unlikely(command == 0x2F))
    {
        // VERIFY(10)
        uint64_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[7]) << 8) +
            scsiDev.cdb[8];

        scsiDiskHandleVerify(lba, blocks, (scsiDev.cdb[1] & 0x02) != 0);
    }
    else if (unlikely(command == 0xAF))
    {
        // VERIFY(12)
        uint64_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[6]) << 24) +
            (((uint32_t) scsiDev.cdb[7]) << 16) +
            (((uint32_t) scsiDev.cdb[8]) << 8) +
            scsiDev.cdb[9];

        scsiDiskHandleVerify(lba, blocks, (scsiDev.cdb[1] & 0x02) != 0);
    }
    else if (unlikely(command == 0x8F))
    {
        // VERIFY(16)
        uint64_t lba =
            (((uint64_t) scsiDev.cdb[2]) << 56) +
            (((uint64_t) scsiDev.cdb[3]) << 48) +
            (((uint64_t) scsiDev.cdb[4]) << 40) +
            (((uint64_t) scsiDev.cdb[5]) << 32) +
            (((uint64_t) scsiDev.cdb[6]) << 24) +
            (((uint64_t) scsiDev.cdb[7]) << 16) +
            (((uint64_t) scsiDev.cdb[8]) << 8) +
            scsiDev.cdb[9];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[10]) << 24) +
            (((uint32_t) scsiDev.cdb[11]) << 16) +
            (((uint32_t) scsiDev.cdb[12]) << 8) +
            scsiDev.cdb[13];

        scsiDiskHandleVerify(lba, blocks, (scsiDev.cdb[1] & 0x02) != 0);
    }
    else if (unlikely(command == 0x37))
    {
        // READ DEFECT DATA
        uint32_t allocLength = (((uint16_t)scsiDev.cdb[7]) << 8) |
            scsiDev.cdb[8];

        scsiDev.data[0] = 0;
        scsiDev.data[1] = scsiDev.cdb[2];
        scsiDev.data[2] = 0;
        scsiDev.data[3] = 0;
        scsiDev.dataLen = 4;

        if (scsiDev.dataLen > allocLength)
        {
            scsiDev.dataLen = allocLength;
        }

        scsiDev.phase = DATA_IN;
    }
    else if (!img.file.isWritable() || img.ejectFixedDiskWriteBlocked || jazWriteProtected(img))
    {
        // Special handling for ROM drive to make SCSI2SD code report it as read-only
        blockDev.state |= DISK_WP;
        commandHandled = scsiModeCommand();
        blockDev.state &= ~DISK_WP;
    }
#ifdef PLATFORM_AS400
    else if (likely(command == 0x41))
    {
         // Write Same(10)
        // PBdata, LBdata, RelAdr not implemented
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[7]) << 8) +
            scsiDev.cdb[8];
        scsiDiskWriteSame(lba, blocks);
    }
    else if (unlikely(command == 0x42) && scsiDiskUnmapAdvertised(0))
    {
        // UNMAP: the ranges the host no longer needs are released with the
        // SD card's erase. ANCHOR is not supported.
        uint32_t listLen = (((uint32_t) scsiDev.cdb[7]) << 8) + scsiDev.cdb[8];
        if (scsiDev.cdb[1] & 1)
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
            scsiDev.phase = STATUS;
        }
        else if (listLen == 0)
        {
            // Nothing to unmap.
        }
        else if (listLen < 8 || listLen > UNMAP_PARAM_MAX)
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = PARAMETER_LIST_LENGTH_ERROR;
            scsiDev.phase = STATUS;
        }
        else
        {
            scsiDev.dataLen = listLen;
            scsiDev.phase = DATA_OUT;
            scsiDev.postDataOutHook = doUnmapParameters;
        }
    }
    else if (likely(command == 0xEA) || likely(command == 0xE8))
    {
        // 0xEA = Skip Write(10), 0xE8 = Skip Read(10) (AS/400 vendor commands)
        uint32_t lba =
            (((uint32_t) scsiDev.cdb[2]) << 24) +
            (((uint32_t) scsiDev.cdb[3]) << 16) +
            (((uint32_t) scsiDev.cdb[4]) << 8) +
            scsiDev.cdb[5];
        uint32_t blocks =
            (((uint32_t) scsiDev.cdb[7]) << 8) +
            scsiDev.cdb[8];
        uint8_t mask_length = scsiDev.cdb[6];
        scsiDiskSkip(lba, blocks, mask_length, command);
    }
    else if (unlikely(command == 0x4D) 
        && scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_AS400 
        && scsiDev.target->cfg->deviceType == S2S_CFG_FIXED)
    {
        // LOG SENSE - required for AS/400 diagnostics
        uint8_t page_code = scsiDev.cdb[2] & 0x3F;

        if (page_code == 0x00)
        {
            memcpy(scsiDev.data, as400_log_sense_page_00, as400_log_sense_page_00_len);
            scsiDev.dataLen = as400_log_sense_page_00_len;
            scsiDev.phase = DATA_IN;
        }
        else if (page_code == 0x30)
        {
            // Device I/O statistics
            scsiDev.dataLen = as400_log_sense_page_30_page_length + 4;
            memset(scsiDev.data, 0, scsiDev.dataLen);
            scsiDev.data[0] = page_code;
            scsiDev.data[2] = as400_log_sense_page_30_page_length >> 8;
            scsiDev.data[3] = as400_log_sense_page_30_page_length & 0xFF;
            scsiDev.data[7] = as400_log_sense_page_30_page_list_length;
            scsiDev.data[52] = as400_read_ops >> 24;
            scsiDev.data[53] = (as400_read_ops >> 16) & 0xFF;
            scsiDev.data[54] = (as400_read_ops >> 8) & 0xFF;
            scsiDev.data[55] = as400_read_ops & 0xFF;
            scsiDev.data[56] = as400_write_ops >> 24;
            scsiDev.data[57] = (as400_write_ops >> 16) & 0xFF;
            scsiDev.data[58] = (as400_write_ops >> 8) & 0xFF;
            scsiDev.data[59] = as400_write_ops & 0xFF;
            scsiDev.phase = DATA_IN;
        }
        else if (page_code == 0x31)
        {
            // Device information with serial number
            uint8_t as400_serial[8];
            as400_get_serial_8(scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS, as400_serial);

            scsiDev.dataLen = as400_log_sense_page_31_page_length + 4;
            memset(scsiDev.data, 0, scsiDev.dataLen);
            scsiDev.data[0] = page_code;
            scsiDev.data[2] = as400_log_sense_page_31_page_length >> 8;
            scsiDev.data[3] = as400_log_sense_page_31_page_length & 0xFF;
            memcpy(&scsiDev.data[124], as400_serial, sizeof(as400_serial));
            scsiDev.phase = DATA_IN;
        }
        else
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
            scsiDev.phase = STATUS;
        }
    }
    else if (unlikely(command == 0x4D)
        && scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL)
    {
        // LOG SENSE page 0x02 (Write Error Counter) for tape. Unlike the
        // AS/400-specific disk pages above (0x30/0x31 embed AS/400 serial
        // and I/O-count data), this is a plain standard SCSI-2 page with no
        // vendor-specific content, and real AS/400 hosts query it during
        // routine tape operation regardless of whether this ID has the
        // AS/400 quirk configured at all -- confirmed on real hardware even
        // against a stock emulated tape drive with no AS/400-specific
        // identity set up. So, unlike the block above, not gated on
        // quirks == S2S_CFG_QUIRKS_AS400.
        uint8_t page_code = scsiDev.cdb[2] & 0x3F;

        if (page_code == 0x02)
        {
            // No real error-counter data is tracked, so report a valid,
            // empty parameter list (zero page length) rather than
            // fabricating counter values -- a technically valid LOG SENSE
            // response, just with nothing logged yet.
            scsiDev.data[0] = page_code;
            scsiDev.data[1] = 0; // reserved / subpage code
            scsiDev.data[2] = 0; // page length MSB
            scsiDev.data[3] = 0; // page length LSB -- no parameters
            scsiDev.dataLen = 4;
            scsiDev.phase = DATA_IN;
        }
        else
        {
            scsiDev.status = CHECK_CONDITION;
            scsiDev.target->sense.code = ILLEGAL_REQUEST;
            scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
            scsiDev.phase = STATUS;
        }
    }
#endif
    else
    {
        commandHandled = 0;
    }

    return commandHandled;
}

extern "C"
void scsiDiskPoll()
{
    if (scsiDev.phase == DATA_IN &&
        transfer.currentBlock != transfer.blocks)
    {
        diskDataIn();
     }
    else if (scsiDev.phase == DATA_OUT &&
        transfer.currentBlock != transfer.blocks)
    {
        if (g_disk_data_out.write_and_verify)
        {
            diskWriteVerifyDataOut();
        }
        else if (g_disk_data_out.verify)
        {
            diskVerifyDataOut();
        }
        else
        {
            diskDataOut();
        }
    }

    if (scsiDev.phase == STATUS && scsiDev.target)
    {
        // Check if the command is affected by drive geometry.
        // Affected commands are:
        // 0x1A MODE SENSE command of pages 0x03 (device format), 0x04 (disk geometry) or 0x3F (all pages)
        // 0x1C RECEIVE DIAGNOSTICS RESULTS
        uint8_t command = scsiDev.cdb[0];
        uint8_t pageCode = scsiDev.cdb[2] & 0x3F;
        if ((command == 0x1A && (pageCode == 0x03 || pageCode == 0x04 || pageCode == 0x3F)) ||
            command == 0x1C)
        {
            image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
            checkDiskGeometryDivisible(img);
        }

        // Check for Inquiry command to close CD-ROM tray on boot
        if (command == 0x12)
        {
            image_config_t &img = *(image_config_t*)scsiDev.target->cfg;
            if (img.reinsert_on_inquiry)
            {
                if (img.deviceType == S2S_CFG_OPTICAL) cdromCloseTray(img);
                else scsiDiskCloseTray(img);
            }
        }
    }
}

extern "C"
void scsiDiskReset()
{
    scsiDev.dataPtr = 0;
    scsiDev.savedDataPtr = 0;
    scsiDev.dataLen = 0;
    // transfer.lba = 0; // Needed in Request Sense to determine failure
    transfer.blocks = 0;
    transfer.currentBlock = 0;
    transfer.multiBlock = 0;
    g_disk_data_out.verify = false;
    g_disk_data_out.write_and_verify = false;

#ifdef PLATFORM_AS400
    // A bus reset arriving mid-Skip-Read/Skip-Write (routine during a
    // real AS/400 IPL) previously left skip_command armed across the
    // reset -- every other piece of in-flight transfer state above is
    // cleared here, but this wasn't. The next command after the reset
    // would then have the stale mask/skip_position applied to it by
    // scsiDiskCommand()'s opcode gate, which only checks the opcode
    // class, not whether the skip state is stale. skip_position/
    // skip_mask_length are set fresh by scsiDiskSkip() on the next real
    // Skip command, so clearing skip_command alone is sufficient to make
    // the rest of the state inert in the meantime.
    g_disk_transfer.skip_command = 0;
#endif

    scsiDiskPrefetchInvalidate();

#ifdef ENABLE_AUDIO_OUTPUT
    audio_stop(0xFF, true);
#endif
    for (int i = 0; i < S2S_MAX_TARGETS; ++i)
    {

        image_config_t &img = g_DiskImages[i];
        if (img.deviceType == S2S_CFG_SEQUENTIAL)
        {
            // rewind drive
            tapeRewind(img, i);
        }
        else  if (img.deviceType == S2S_CFG_OPTICAL &&
                  !g_scsi_settings.getDevice(i)->keepCurrentImageOnBusReset &&
                  !g_scsi_settings.getDevice(i)->manualMediaLoad)
        {
            // Reinsert any ejected CD-ROMs on BUS RESET and restart from first image
            cdromReinsertFirstImage(img);
        }
    }
}

extern "C"
void scsiDiskInit()
{
    scsiDiskReset();
}

///////////// These are so LoadImage works - There is a better way


// Eject CDROM tray if closed, close if open
// Switch image on ejection.
void cdromLoadImage(image_config_t &img, const char* next_filename)
{
    uint8_t target = img.scsiId & S2S_CFG_TARGET_ID_BITS;
#if ENABLE_AUDIO_OUTPUT
    // terminate audio playback if active on this target (MMC-1 Annex C)
    audio_stop(target);
#endif
    if (!img.ejected)
    {
        blink_cancel();
        blinkStatus(g_scsi_settings.getDevice(target)->ejectBlinkTimes, g_scsi_settings.getDevice(target)->ejectBlinkPeriod);
        dbgmsg("------ CDROM open tray on ID ", (int)target);
        img.ejected = true;
        img.cdrom_events = 3; // Media removal
        switchNextImage(img, next_filename); // Switch media for next time
    }
    else
    {
        cdromCloseTray(img);
    }
}

#if defined(CONTROL_BOARD)
// Eject and switch image
static void genericLoadImage(image_config_t &img, const char* next_filename)
{
    uint8_t target = img.scsiId & S2S_CFG_TARGET_ID_BITS;
    if (!img.ejected)
    {
        blink_cancel();
        blinkStatus(g_scsi_settings.getDevice(target)->ejectBlinkTimes, g_scsi_settings.getDevice(target)->ejectBlinkPeriod);;
        dbgmsg("------ Device open tray on ID ", (int)target);
        img.ejected = true;
        switchNextImage(img, next_filename); // Switch media for next time
    }
    else
    {
        scsiDiskCloseTray(img);
    }
}
#endif

#if defined(CONTROL_BOARD)
static void loadImageToggleEject(uint8_t id, const char* next_filename)
{
    image_config_t &img = g_DiskImages[id];
    if (img.deviceType == S2S_CFG_OPTICAL)
    {
        // found = true;
        logmsg("Eject SCSI ID ", (int)id, " pressed, passing to CD drive SCSI", (int)id);
        cdromLoadImage(img, next_filename);
    }
    else if (img.deviceType == S2S_CFG_ZIP100 
            || S2S_CFG_IS_JAZ(img.deviceType)
            || img.deviceType == S2S_CFG_REMOVABLE 
            || img.deviceType == S2S_CFG_FLOPPY_14MB 
            || img.deviceType == S2S_CFG_MO
            || img.deviceType == S2S_CFG_SEQUENTIAL)
    {
        // found = true;
        logmsg("Eject SCSI ID ", (int)id, " pressed, passing to SCSI device", (int)id);
        genericLoadImage(img, next_filename);
    }
}
#endif


// TODO This forces a swap, the logic should use the deffered pattern
extern "C" void setPendingImageLoad(uint8_t id, const char* next_filename)
{
#if defined(CONTROL_BOARD)
    strcpy(g_filenameToLoad, next_filename);

    g_pendingLoadIndex = id;
#endif
}

extern "C" void loadImage()
{
#if defined(CONTROL_BOARD)
   loadImageToggleEject(g_pendingLoadIndex, g_filenameToLoad); // first will eject
   loadImageToggleEject(g_pendingLoadIndex, g_filenameToLoad); // second will close

   g_pendingLoadComplete = g_pendingLoadIndex;
   g_pendingLoadIndex = -1;
#endif
}
