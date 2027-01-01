/*
 *  ZuluSCSI™
 *  Copyright (c) 2022-2025 Rabbit Hole Computing™
 *
 * This project is based on BlueSCSI:
 *
 *  BlueSCSI
 *  Copyright (c) 2021  Eric Helgeson, Androda
 *
 * This work incorporates work by following
 *  Copyright (c) 2023 joshua stein <jcs@jcs.org>
 *  Copyright (c) 2023 zigzagjoe
 *
 *  This file is free software: you may copy, redistribute and/or modify it
 *  under the terms of the GNU General Public License as published by the
 *  Free Software Foundation, either version 2 of the License, or (at your
 *  option) any later version.
 *
 *  This file is distributed in the hope that it will be useful, but
 *  WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see https://github.com/erichelgeson/bluescsi.
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *     Copyright (c) 2019 komatsu
 *
 *     Permission to use, copy, modify, and/or distribute this software
 *     for any purpose with or without fee is hereby granted, provided
 *     that the above copyright notice and this permission notice appear
 *     in all copies.
 *
 *     THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL
 *     WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED
 *     WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
 *     AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR
 *     CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS
 *     OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT,
 *     NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 *     CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <SdFat.h>
#include <minIni.h>
#include <minIni_cache.h>
#include <string.h>
#include <strings.h>
#include <memory>
#include <new>
#include <ctype.h>
#include <zip_parser.h>
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_log_trace.h"
#include "ZuluSCSI_settings.h"
#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_sd_zero.h"
#include "ZuluSCSI_sd_scrub.h"
#include "ZuluSCSI_sca_hw_config.h"
#include "ZuluSCSI_initiator.h"
#include "ZuluSCSI_msc_initiator.h"
#include "ZuluSCSI_msc.h"
#include "ZuluSCSI_blink.h"
#include "ZuluSCSI_buffer_control.h"
#include "ZuluSCSI_audio.h"
#include "ZuluSCSI_iotrace.h"
#include "ROMDrive.h"
#include "custom_vendor_inquiry.h"
#include "zpdb_profiles.h"
#include "custom_profiles.h"
#include "vhd_support.h"
#ifdef ZULUCONTROL_FIRMWARE
#include <ZuluSCSI_WebUI.h>
#endif

#include "ui.h"

SdFs SD;
FsFile g_logfile;
bool g_rawdrive_active;
bool g_romdrive_active;
bool g_sdcard_present;
bool g_rebooting = false;
bool g_log_to_sd = true;
#ifndef SD_SPEED_CLASS_WARN_BELOW
#define SD_SPEED_CLASS_WARN_BELOW 10
#endif



/**************/
/* Log saving */
/**************/

void save_logfile(bool always = false)
{
#ifdef ZULUSCSI_HARDWARE_CONFIG
  // Disable logging to the SD card when in direct mode
  if (g_hw_config.is_active())
    return;
#endif

  if (!g_log_to_sd || g_log_lock)
    return;
  
  static uint32_t prev_log_pos = 0;
  static uint32_t prev_log_len = 0;
  static uint32_t prev_log_save = 0;
  uint32_t loglen = log_get_buffer_len();

  if (loglen != prev_log_len && g_sdcard_present)
  {
    // When debug is off, save log at most every LOG_SAVE_INTERVAL_MS
    // When debug is on, save after every SCSI command.
    if (always || g_log_debug || (LOG_SAVE_INTERVAL_MS > 0 && (uint32_t)(millis() - prev_log_save) > LOG_SAVE_INTERVAL_MS))
    {
      g_logfile.write(log_get_buffer(&prev_log_pos));
      g_logfile.flush();

      prev_log_len = loglen;
      prev_log_save = millis();
    }
  }
}

void init_logfile()
{
#ifdef ZULUSCSI_HARDWARE_CONFIG
  // Disable logging to the SD card when in direct mode
  if (g_hw_config.is_active())
    return;
#endif

  if (g_rawdrive_active)
  {
    // The host can write to the card's file system, so ZuluSCSI must not:
    // the host and ZuluSCSI each keep their own copy of the directory and
    // allocation data, and whoever writes second overwrites the other's
    // changes (lost files, clusters shared between files, log text in the
    // config file). A log file that was opened before the images were known
    // is closed here.
    if (g_log_to_sd)
    {
      logmsg("The host has raw access to the SD card's file system, no further log messages will be written to ", LOGFILE);
      save_logfile(true);
      g_log_to_sd = false;
    }
    g_logfile.close();
    return;
  }

  static bool first_open_after_boot = true;

  if (first_open_after_boot)
  {
    // Rotate file to LOGFILEPREV
    if (g_scsi_settings.getSystem()->logRotate == 1 || g_scsi_settings.getSystem()->logRotate == 2)
    {
      FsFile prev_log_file = SD.open(LOGFILE, O_RDONLY);
      if (prev_log_file.isOpen())
      {
        if (SD.exists(LOGFILEPREV))
        {
          SD.remove(LOGFILEPREV);
        }
        prev_log_file.rename(LOGFILEPREV);
        prev_log_file.close();
      }
    }

    // Copy LOGFILEPREV to a numbered file in the LOGFILEDIR directory
    if (g_scsi_settings.getSystem()->logRotate == 2)
    {
      // Attempt to open or create the log rotation directory
      FsFile prev_log_file = SD.open(LOGFILEPREV, O_RDONLY);
      if (prev_log_file.isOpen())
      {
        FsFile log_dir = SD.open(LOGFILEDIR, O_RDWR);
        if (!log_dir.isOpen())
        {
          if (!SD.mkdir(LOGFILEDIR))
          {
            logmsg("Log rotation could not create directory ", LOGFILEDIR,
                   ", sdErrorCode: ", (int)SD.sdErrorCode());
          }
          log_dir = SD.open(LOGFILEDIR);
        }

        if (log_dir.isOpen() && log_dir.isDir())
        {
          char filename[32] = {0};
          for (uint32_t i = 0; i <= 1000; i++)
          {
              if(i >= 1000)
              {
                logmsg("Rotation maximum reached, please delete files in the ", LOGFILEDIR, " directory");
                break;
              }
              else
              {
                  // format file as LOGFILEROTATE(nnn).txt
                  snprintf(filename, sizeof(filename), "%s(%03lu).txt", LOGFILEROTATE, i);
                  if (log_dir.exists(filename))
                    continue;

                  // Create and copy the file
                  FsFile destination;
                  if (destination.open(&log_dir, filename, O_CREAT | O_WRONLY))
                  {
                    // Write a copy of the LOGFILEPREV in the LOGFILEDIR directory
                    while(true)
                    {
                      int bytes_read = prev_log_file.read(scsiDev.data, sizeof(scsiDev.data));
                      if (bytes_read < 0)
                      {
                        logmsg("Log rotation error reading ", LOGFILEPREV, " to buffer");
                        break;
                      }
                      if (bytes_read > 0)
                      {
                        size_t bytes_written = destination.write((void*)scsiDev.data, bytes_read);
                        if (bytes_written != bytes_read)
                        {
                          logmsg("Log rotation error writing ", LOGFILEPREV, " to ", filename);
                          break;
                        }
                      }
                      if (bytes_read != sizeof(scsiDev.data))
                      {
                        break;
                      }
                    }
                    destination.close();
                    break;
                  }
                  else
                  {
                      logmsg("Log rotation could not create ", filename, " in ", LOGFILEDIR);
                      break;
                  }
              }
            }
        }
        else
        {
          logmsg("Log rotation could not open ", LOGFILEDIR, " as a directory");
        }
        log_dir.close();
      }
      prev_log_file.close();
    }
  }

  bool truncate = first_open_after_boot;
  int flags = O_WRONLY | O_CREAT | (truncate ? O_TRUNC : O_APPEND);
  g_logfile = SD.open(LOGFILE, flags);
  if (!g_logfile.isOpen())
  {
    logmsg("Failed to open log file: ", SD.sdErrorCode());
  }

  bool temp_log_to_sd = ini_getbool("SCSI", "LogToSDCard", 1, CONFIGFILE);
  if (!temp_log_to_sd)
  {
    logmsg("=========================================================");
    logmsg(" WARNING: LogToSDCard is disabled, no further log messages");
    logmsg(" will be written to the SD card", LOGFILE);
    logmsg("==========================================================");
  }

  iotrace_load_setting();
  iotrace_init();

  if (!g_log_to_sd && temp_log_to_sd)
  {
    logmsg("==========================================================");
    logmsg(" LogToSDCard is has been reenabled, log messages will");
    logmsg(" be written to the SD card ", LOGFILE);
    logmsg("==========================================================");
  }

  // Must be set before the forced save_logfile() below, not after --
  // otherwise this boot's first (forced) flush always writes regardless
  // of LogToSDCard, since save_logfile() gates purely on g_log_to_sd's
  // current value. Confirmed on real hardware: log entries appeared on
  // the SD card even with LogToSDCard=0, then stopped -- exactly this
  // one forced flush leaking through before the flag took effect.
  g_log_to_sd = temp_log_to_sd;

  save_logfile(true);

  first_open_after_boot = false;
}

void print_sd_info()
{
  uint64_t size = (uint64_t)SD.vol()->clusterCount() * SD.vol()->bytesPerCluster();
  logmsg("SD card detected, FAT", (int)SD.vol()->fatType(),
          " volume size: ", (int)(size / 1024 / 1024), " MB");

  cid_t sd_cid;

  if(SD.card()->readCID(&sd_cid))
  {
    logmsg("SD MID: ", (uint8_t)sd_cid.mid, ", OID: ", (uint8_t)sd_cid.oid[0], " ", (uint8_t)sd_cid.oid[1]);

    char sdname[6] = {sd_cid.pnm[0], sd_cid.pnm[1], sd_cid.pnm[2], sd_cid.pnm[3], sd_cid.pnm[4], 0};
    logmsg("SD Name: ", sdname);
    logmsg("SD Date: ", (int)sd_cid.mdtMonth(), "/", sd_cid.mdtYear());
    logmsg("SD Serial: ", sd_cid.psn());
  }

  sds_t sds = {0};
  if (SD.card()->readSDS(&sds))
  {
    if (sds.speedClass() < SD_SPEED_CLASS_WARN_BELOW)
    {
      logmsg("-- WARNING: Your SD Card Speed Class is ", (int)sds.speedClass(), ". Class ", (int) SD_SPEED_CLASS_WARN_BELOW," or better is recommended for best performance.");
    }

    // AU_SIZE is this card's preferred erase/write alignment -- a hint
    // for partitioning tools, not a requirement (see
    // ZuluSCSI_partition_table.cpp's alignment check, which only warns,
    // never blocks, on partitions that don't follow it).
    uint32_t auSizeKB = sds.auSizeKB();
    if (auSizeKB > 0)
    {
      uint32_t auSizeSectors = (auSizeKB * 1024) / 512; // SD cards use a fixed 512-byte sector size
      logmsg("SD preferred alignment: ", (int)auSizeSectors, " sectors (", (int)(auSizeKB * 1024), " bytes)");
    }
  }

}

/*********************************/
/* Harddisk image file handling  */
/*********************************/

static bool parseCreateCommand(const char *cmd_filename, uint64_t &size, char imgname[MAX_FILE_PATH + 1])
{
  if (strncasecmp(cmd_filename, CREATEFILE, strlen(CREATEFILE)) != 0)
  {
    return false;
  }

  const char *p = cmd_filename + strlen(CREATEFILE);

  // Skip separator if any
  while (isspace(*p) || *p == '-' || *p == '_')
  {
    p++;
  }

  char *unit = nullptr;
  size = strtoull(p, &unit, 10);

  if (size <= 0 || unit <= p)
  {
    logmsg("---- Could not parse size in filename '", cmd_filename, "'");
    return false;
  }

  // Parse k/M/G unit
  char unitchar = tolower(*unit);
  if (unitchar == 'b')
  {
    // value in bytes, leave size unchanged
    p = unit + 1;
  }
  else if (unitchar == 'k')
  {
    size *= 1024;
    p = unit + 1;
  }
  else if (unitchar == 'm')
  {
    size *= 1024 * 1024;
    p = unit + 1;
  }
  else if (unitchar == 'g')
  {
    size *= 1024 * 1024 * 1024;
    p = unit + 1;
  }
  else if (unitchar == 'x')
  {
    p = unit + 1;
    uint64_t sector_size = strtoull(p, &unit, 10);
    if (sector_size <= 0 || unit <= p)
    {
      logmsg("---- Could not parse sector size in filename '", cmd_filename, "'");
      return false;
    }
    size *= sector_size;
    p = unit;
  }
  else
  {
    size *= 1024 * 1024;
    p = unit;
  }

  // Skip i and B if part of unit
  if (tolower(*p) == 'i') p++;
  if (tolower(*p) == 'b') p++;

  // Skip separator if any
  while (isspace(*p) || *p == '-' || *p == '_')
  {
    p++;
  }

  // Copy target filename to new buffer
  strncpy(imgname, p, MAX_FILE_PATH);
  imgname[MAX_FILE_PATH] = '\0';
  int namelen = strlen(imgname);

  // Strip possible .txt.txt extension or single .txt extension, and add .bin if no extension
  for (uint8_t i = 0; i < 2; i++)
  {
    if (namelen >= 4 && strncasecmp(imgname + namelen - 4, ".txt", 4) == 0)
    {
      namelen -= 4;
      imgname[namelen] = '\0';
    }
  }

  // Add .bin if no extension
  if (!strchr(imgname, '.') && namelen < MAX_FILE_PATH - 4)
  {
    namelen += 4;
    strcat(imgname, ".bin");
  }
  
  if (!scsiDiskFilenameValid(imgname, true))
  {
    logmsg("---- Create command filename '", cmd_filename, "' creates an invalid filename '", imgname, "'");
    logmsg("---- Renaming ", cmd_filename, " to \"-Failed-", cmd_filename, "\"");
    strncpy(imgname, "-Failed-", MAX_FILE_PATH);
    if (strlen(cmd_filename) < MAX_FILE_PATH - sizeof("-Failed-"))
    {
      strcat(imgname, cmd_filename);
    }
    else
    {
      logmsg("---- Create command filename '", cmd_filename, "' is too long to rename to \"-Failed-", cmd_filename, "\"");
      return false;
    }

    if (SD.exists(imgname))
    {
      SD.remove(imgname);
    }
    if (!SD.rename(cmd_filename, imgname))
    {
      logmsg("---- Failed to rename \"", cmd_filename, "\" to \"", imgname, "\"");
      return false;
    }
  }

  return true;
}

bool createImageFile(char *imgname, uint64_t size)
{
  int namelen = strlen(imgname);

  // Check if file exists
  if (namelen <= 5 || SD.exists(imgname))
  {
    logmsg("---- Image file already exists, skipping '", imgname, "'");
    return false;
  }

  // Create file, try to preallocate contiguous sectors

  bool is_vhd_image = false;
  uint64_t footer_size = 0;
  // Check for vhd extention and add footer
  if (namelen >= 4 && strncasecmp(imgname + namelen - 4, ".vhd", 4) == 0)
  {
    is_vhd_image = true;
    footer_size = VHD_FOOTER_SIZE;
  }

  uint32_t fat_type = SD.fatType();
  switch (fat_type)
  {
      break;
    case FAT_TYPE_FAT32:
      if (size > 0xFFFFFFFF)
      {
        logmsg("---- Requested image size ", (int)(size / (1024 * 1024)), " MB is too large for FAT32 volume - maximum is 4GB");
        return false;
      }
      break;
    case FAT_TYPE_EXFAT:
      //exFat supports very large files, so no need to check size here
      break;
    default:
      logmsg("---- FAT type not FAT32 or exFAT, not limiting file size, but be aware of limitation of FAT12 and FAT16 are under 4GB");
  }

  uint64_t free_space = (uint64_t)SD.freeClusterCount() * SD.bytesPerCluster();
  if (size + footer_size > free_space)
  {
    logmsg("---- Requested image size ", (int)((size + footer_size) / (1024 * 1024)) ," MB is too large, free space is ", (int)(free_space / (1024 * 1024)), " MB");
    return false;
  }
  LED_ON();
  FsFile file = SD.open(imgname, O_WRONLY | O_CREAT);
  bool is_preallocated = false;
  if (file.preAllocate(size + footer_size))
  {
    // Only exFAT knows a valid data length, so that the clusters that were
    // just allocated read as zeros without writing them. On FAT12/16/32
    // setValidLength() only compares the length with the file size and always
    // succeeds, but the clusters keep whatever data the card had there before
    // (e.g. the remains of a deleted image), so they must be zeroed below.
    if (fat_type == FAT_TYPE_EXFAT && file.setValidLength(size + footer_size))
    {
      is_preallocated = true;
    }
  }
  else
  {
    logmsg("---- Preallocation didn't find contiguous set of clusters, continuing anyway");
  }

  uint32_t start = millis();
  if (!is_preallocated)
  {
    int blocks = size/sizeof(scsiDev.data);
    UICreateInit(blocks, sizeof(scsiDev.data), imgname);

    // Write zeros to fill the file
    memset(scsiDev.data, 0, sizeof(scsiDev.data));
    uint64_t remain = size;

    int block = 0;
    bool writing_serial_out = false;
    char serial_string[128];
    char *string_marker = serial_string;
    uint32_t seconds = 0;
    uint32_t serial_time = 0;
    while (remain > 0)
    {
      uint32_t time_start = millis();

      if (millis() & 128) { LED_ON(); } else { LED_OFF(); }
      platform_reset_watchdog();

      size_t to_write = sizeof(scsiDev.data);
      if (to_write > remain) to_write = remain;
      if (file.write(scsiDev.data, to_write) != to_write)
      {
        logmsg("---- File writing to '", imgname, "' failed with ", (int)remain, " bytes remaining");
        file.close();
        LED_OFF();
        return false;
      }

      remain -= to_write;
      uint32_t time = (uint32_t)(millis() - start);
      // Create a new string to overwrite the previous line every second
      if(platform_serial_connected() && (time / 1000) > seconds)
      {
        int kb_per_s = (size - remain) / time;
        // "\x1b[2K" is a control charater to clear the current line
        snprintf(serial_string, sizeof(serial_string),"\r\x1b[2KWrote %lu MB with %lu MB remaining at %d kB/s\r", (uint32_t)((size - remain) / 1048576), (uint32_t)(remain / 1048576), kb_per_s);
        string_marker = serial_string;
        writing_serial_out = true;
        seconds++;
      }

      // Attempt write to the serial port every 1/4 second
      if(writing_serial_out && (time / 250) > serial_time)
      {
        uint32_t len = strlen(string_marker);
        uint32_t wrote = 0;
        if (len > 0)
        {
          wrote = platform_write_to_serial((uint8_t*) string_marker, len);
          string_marker += wrote;
        }
        if (strlen(string_marker) == 0)
        {
          writing_serial_out = false;
        }
        serial_time++;
      }

      UICreateProgress(millis() - time_start, block);
      block++;
    }
    UICreateProgress(0, block);
  }
  bool vhd_success = false;
  if (is_vhd_image)
  {

    dbgmsg("---- Adding VHD footer");
    int8_t id = scsiParseId(imgname[2]);
    if (id >= 0)
    {
      uint32_t block_size = getBlockSize(imgname, id);
      vhd_build_fixed_footer(scsiDev.data, size,
                            size / block_size, 0,
                            id);
      if (file.write(scsiDev.data, VHD_FOOTER_SIZE) == VHD_FOOTER_SIZE)
      {
        vhd_success = true;
      }
    }
  }

  uint32_t time = millis() - start;
  int kb_per_s = size / time;
  if (!is_vhd_image || vhd_success)
  {
    if (is_vhd_image && vhd_success)
    {
      logmsg("---- Image saved as VHD format");
    }
    if (is_preallocated)
      logmsg("---- Image creation successful via exFAT image preallocation, skipped zeroing out data");
    else
      logmsg("---- Image creation successful, write speed ", kb_per_s, " kB/s");
  }
  else
  {
    logmsg("---- Failed to write VHD footer");
    if (file.truncate(size))
    {
      if (is_preallocated)
        logmsg("---- Successfully recovered raw image without vhd footer via exFAT image preallocation");
      else
        logmsg("---- Successfully recovered raw image without vhd footer, write speed was ", kb_per_s, " kB/s");
      /*
       * Replace the last three bytes of the image name with 'raw'.
       * Yes, this assumes the string is at least 3 bytes long -and-
       * its a DOS style file extension.  We really should be checking
       * things here and handling overly short image names.
       *
       * Using strncpy() annoys the compiler because it really wants
       * to copy the NUL pointer at the end.
       */
      memcpy(imgname + namelen - 3, "raw", 3);
      if (file.rename(imgname))
      {
        logmsg("---- Renamed image to \"", imgname, "\" to indicated the image is raw and doesn't contain a VHD footer");
      }
      else
      {
        logmsg("---- Warning: Unable to rename image \"", imgname, "\" to .raw, operation failed.");
      }
    }
  }
  file.close();
  LED_OFF();
  return true;
}

// When a file is called e.g. "Create_1024M_HD40.txt",
// create image file with specified size.
// Returns true if image file creation succeeded.
//
// Parsing rules:
// - Filename must start with "Create", case-insensitive
// - Separator can be either underscore, dash or space
// - Size must start with a number. Unit of k, kb, m, mb, g, gb is supported,
//   case-insensitive, with 1024 as the base. If no unit, assume MB.
// - If target filename does not have extension (just .txt), use ".bin"
// - Images with the prefix JZ (Iomega Jaz) always get
//   the size of a Jaz disk (1GB for a requested size up to 1536 MB, else 2GB), are always created as fixed
//   ".vhd" images, and get a serial number of their own in the VHD footer (never in the data of the disk)
bool createImage(const char *cmd_filename, char imgname[MAX_FILE_PATH + 1])
{
  uint64_t size;

  // Parse the command filename
  if (!parseCreateCommand(cmd_filename, size, imgname))
  {
    return false;
  }

  // Iomega Jaz disks have a fixed size
  bool is_jaz = (tolower(imgname[0]) == 'j' && tolower(imgname[1]) == 'z');
  uint64_t jaz_size = (size <= JAZ_1GB_DISK_MAX_SIZE) ? JAZ1GB_DISK_SIZE : JAZ2GB_DISK_SIZE;
  if (is_jaz && size != jaz_size)
  {
    // The sizes are logged in KiB, 2 GiB and more do not fit into an int in bytes
    logmsg("---- Jaz images have a fixed size, creating ", (int)(jaz_size / 1024),
           " KiB instead of ", (int)(size / 1024), " KiB");
    size = jaz_size;
  }

  if (is_jaz)
  {
    // Jaz images are always created in the fixed VHD format, the serial number and the
    // protection are kept in its footer and not in the data of the disk
    int len = strlen(imgname);
    if (!(len >= 4 && strncasecmp(imgname + len - 4, ".vhd", 4) == 0))
    {
      char *dot = strrchr(imgname, '.');
      int base = dot ? (int)(dot - imgname) : len;
      if (base + 4 <= MAX_FILE_PATH)
      {
        strcpy(imgname + base, ".vhd");
        logmsg("---- Jaz images are created in the VHD format, using the name '", imgname, "'");
      }
    }
  }

  // Create the actual image file
  if (!createImageFile(imgname, size))
  {
    return false;
  }

  if (is_jaz)
  {
    // A Jaz disk in the VHD format gets its own serial number in the footer
    char serial[19];
    if (scsiDiskJazCreateSerial(imgname, serial))
    {
      logmsg("---- Jaz disk serial number ", serial);
    }
    else
    {
      logmsg("---- Failed to write the serial number of the Jaz disk '", imgname, "'");
    }
  }

  // Remove the command file after successful creation
  logmsg("---- Image creation successful, removing '", cmd_filename, "'");
  SD.remove(cmd_filename);
  return true;
}

#ifdef PLATFORM_AS400
struct name_buffers_t
{
  char imgdir[MAX_FILE_PATH];
  char profileName[64];
  char imageName[sizeof(name_buffers_t::profileName) + 9];
  char fullname[MAX_FILE_PATH * 2 + 2];
};
#ifdef DYNAMIC_SCSI_ID
static void configDynamicScsiId();

// Does the image directory already carry something that claims the dynamic
// SCSI ID? `prefix` is "HDn".
//
// The pass below runs before findHDDImages(), so it cannot lean on
// s2s_getConfigById() the way autoCreateAS400ProfileImages() does -- nothing
// has scanned the card yet. It has to look for itself, and it matches on the
// prefix rather than the exact name: the LUN digit is optional in an image
// name, so "HDn.hda" and "HDn - my disk.hda" claim the ID just as much as
// "HDn0.hda" does, and an exact check would walk straight past them and write
// a second image for the same target.
//
// Directories count too, on their name alone: a directory is how a target is
// handed a set of images to cycle through, so creating an image beside one
// would claim the same ID twice. Worth knowing that the scan itself only
// adopts a directory named exactly HDn, or one named by an ImgDir= key -- a
// suffixed name like "HDn - dynamic dir" is taken here as the user having
// spoken for the ID, but the firmware will not serve images out of it. That
// case is logged rather than passed over quietly, since an ID that ends up
// with no image at all is otherwise a puzzle to track down.
__attribute__((noinline))
static bool as400DynamicIdIsClaimed(const char *imgdir, const char *prefix)
{
  FsFile dir;
  if (!dir.open(imgdir))
  {
    return false;
  }

  FsFile file;
  char name[MAX_FILE_PATH + 1];
  size_t prefixlen = strlen(prefix);
  bool claimed = false;

  while (!claimed && file.openNext(&dir, O_READ))
  {
    if (file.getName(name, MAX_FILE_PATH + 1)
        && strncasecmp(name, prefix, prefixlen) == 0)
    {
      if (file.isDir())
      {
        logmsg("-- The directory '", name, "' already claims the dynamic SCSI ID, not "
               "auto-creating an AS/400 image for it");
        claimed = true;
      }
      else if (scsiDiskFilenameValid(name, true))
      {
        claimed = true;
      }
    }
    file.close();
  }

  dir.close();
  return claimed;
}

// Create the dynamic target's AS/400 image before anything asks the backplane
// which SCSI ID this board is.
//
// Neither half of the job needs the ID: the file is named HDn0.hda, with the
// dynamic 'n' standing in for it, and the size comes from the profile's own
// captured capacity. Resolving the ID does need the backplane -- an SCA board
// that is not mated polls for it indefinitely, by design, so that a half-
// seated connector is reported rather than the board silently booting on the
// wrong ID. Creating the image first means a card can be prepared on a board
// sitting on the bench: power it up with the profile configured, let it write
// the image, then move the card or the board to the backplane.
//
// Called from reinitSCSI(), ahead of both places that can resolve the ID: the
// 'n'-prefixed directory check there, and findHDDImages()'s scan, which polls
// as soon as it meets any 'n'-prefixed image file -- a CDn or TPn image
// belonging to some other device would otherwise block this one from ever
// being written.
__attribute__((noinline))
static void autoCreateDynamicAS400Image()
{
  // On the heap, not the stack: core 0's stack is a couple of kB, this frame
  // stays live while the calls it makes descend into createImageFile() and
  // SdFat, and MAX_FILE_PATH is 260 on a control-board build, which makes
  // these buffers close to a kilobyte between them. Static storage would
  // solve it too but would hold that kilobyte for the life of the firmware to
  // serve a pass that runs once per config load. nothrow placement rather
  // than a plain new: a throw here means abort, and there is nothing worth
  // aborting a boot over -- a null pointer lets the pass say what happened
  // and leave the rest of the boot alone. The () value-initializes, and the
  // unique_ptr releases the block however this function returns, of which
  // there are several ways.

  std::unique_ptr<name_buffers_t> buf(new (std::nothrow) name_buffers_t());
  if (!buf)
  {
    logmsg("-- Could not allocate ", (int)sizeof(name_buffers_t),
           " bytes to auto-create the dynamic SCSI ID's AS/400 image, skipping it");
    return;
  }

  ini_gets(DYNAMIC_SCSI_INI_SECTION, "AS400_DiskProfile", "", buf->profileName,
           sizeof(buf->profileName), CONFIGFILE);
  if (buf->profileName[0] == '\0')
    return;

  if (!zuluscsi_is_sca())
  {
    // Reported by autoCreateAS400ProfileImages() below, which is where the
    // rest of the dynamic-ID handling lives -- no need to say it twice.
    return;
  }

  ini_gets("SCSI", "Dir", "/", buf->imgdir, sizeof(buf->imgdir), CONFIGFILE);

  char prefix[8];
  snprintf(prefix, sizeof(prefix), "HD%c", DYNAMIC_SCSI_ID_CHAR);
  if (as400DynamicIdIsClaimed(buf->imgdir, prefix))
    return; // written on an earlier boot, or a directory claims the ID

  uint32_t blockSize = 0;
  uint64_t sectors = 0;
  if (!zpdbReadCapacityByName(buf->profileName, &blockSize, &sectors)
      || blockSize == 0 || sectors == 0)
  {
    logmsg("-- [" DYNAMIC_SCSI_INI_SECTION "] AS400_DiskProfile '", buf->profileName,
           "' has no usable BlockSize/Sectors, cannot auto-create an image for the "
           "dynamic SCSI ID");
    return;
  }

  // AlignUnalignedAccesses decides whether the file needs gapped-layout
  // padding on top of sectors*blockSize (see ZuluSCSI_gap_layout.h), and
  // getting it wrong here under-allocates the image. The usual resolution is
  // [SCSIn] > [SCSI<X>] > [SCSI] > off, but this pass runs before the ID is
  // known, so the ID's own section cannot be consulted -- a card configured
  // through [SCSIn] is slot-portable by definition, so a slot-specific
  // [SCSI<X>] setting would contradict that anyway. Logged below so a card
  // that was set up that way is diagnosable from the boot log.
  char alignName[16];
  ini_gets(DYNAMIC_SCSI_INI_SECTION, "AlignUnalignedAccesses", "", alignName,
           sizeof(alignName), CONFIGFILE);
  if (alignName[0] == '\0')
  {
    ini_gets("SCSI", "AlignUnalignedAccesses", "", alignName, sizeof(alignName), CONFIGFILE);
  }
  zuluscsi_align_unaligned_t alignMode = ALIGN_UNALIGNED_OFF;
  if (alignName[0] != '\0')
  {
    alignMode = ZuluSCSISettings::stringToAlignUnalignedAccesses(alignName);
  }
  alignMode = gapLayoutResolveAuto(alignMode, blockSize);

  snprintf(buf->imageName, sizeof(buf->imageName), "HD%c0-%s.hda", DYNAMIC_SCSI_ID_CHAR, buf->profileName);

  memset(buf->fullname, 0, sizeof(buf->fullname));
  strncpy(buf->fullname, buf->imgdir, MAX_FILE_PATH);
  if (buf->fullname[strlen(buf->fullname) - 1] != '/') strcat(buf->fullname, "/");
  strcat(buf->fullname, buf->imageName);

  uint64_t size = gapLayoutPhysicalSize(alignMode, blockSize, (uint32_t)sectors);
  logmsg("-- No image found for the dynamic SCSI ID, auto-creating ",
         (int)(size / (1024 * 1024)), " MB as '", buf->imageName, "' per AS400_DiskProfile '",
         buf->profileName, "' in [" DYNAMIC_SCSI_INI_SECTION "]",
         alignMode != ALIGN_UNALIGNED_OFF ? " (includes AlignUnalignedAccesses padding)" : "");

  if (!createImageFile(buf->fullname, size))
  {
    logmsg("---- Failed to auto-create ", buf->fullname);
    return;
  }

  logmsg("---- ", buf->fullname, " is ready; the SCSI ID it answers to is read from the "
         "SCA backplane at boot");
}
#endif // DYNAMIC_SCSI_ID

// Config-driven auto-creation of correctly-sized AS/400 disk images.
// findHDDImages()'s main scan below is entirely file-driven -- it only
// learns about a SCSI ID once a matching image file already exists on the
// card, and only then consults that ID's [SCSI<X>] config. This pass runs
// after that scan and catches the opposite case: a SCSI ID names an
// AS400_DiskProfile but has no backing image yet. The profile itself
// already carries the drive's real captured capacity (BlockSize/Sectors,
// see custom_vendor_inquiry.cpp), so the image can be created at the exact
// right size instead of requiring a hand-crafted Create*.txt file.
//
// The dynamic SCSI ID is covered too: a profile named in [SCSIn] belongs to
// whichever ID the SCA backplane hands out at boot, and the image created for
// it keeps the 'n' in place of the ID (HDn0.hda) -- the spelling the main scan
// resolves back to the dynamic ID -- so the card stays portable between
// backplane slots instead of carrying an image named for the slot it happened
// to be in when the image was made.
static bool autoCreateAS400ProfileImages()
{
  bool foundImage = false;

  // Create name buffers on the heap to avoid filling the stack.
  std::unique_ptr<name_buffers_t> buf(new (std::nothrow) name_buffers_t());
  if (!buf)
  {
    logmsg("-- Could not allocate ", (int)sizeof(name_buffers_t),
           " bytes to auto-create AS/400 image(s), skipping it");
    return false;
  }
  ini_gets("SCSI", "Dir", "/", buf->imgdir, sizeof(buf->imgdir), CONFIGFILE);

#ifdef DYNAMIC_SCSI_ID
  // [SCSIn] is not any one ID's section, so the per-ID loop below never sees
  // it. Resolve the ID it stands for up front, and only when it actually
  // carries a profile: the main scan resolves the dynamic ID lazily, the first
  // time it meets an 'n'-prefixed image file, and in this path there is no such
  // file yet -- that is the whole point of the pass.
  int8_t dynamic_id = -1;
  char dynamicProfile[64];
  ini_gets(DYNAMIC_SCSI_INI_SECTION, "AS400_DiskProfile", "", dynamicProfile,
           sizeof(dynamicProfile), CONFIGFILE);
  if (dynamicProfile[0] != '\0')
  {
    if (zuluscsi_is_sca())
    {
      if (scsiDiskGetDynamicId() < 0)
      {
        configDynamicScsiId();
      }
      dynamic_id = scsiDiskGetDynamicId();
      if (dynamic_id < 0)
      {
        logmsg("---- [" DYNAMIC_SCSI_INI_SECTION "] sets AS400_DiskProfile '", dynamicProfile,
               "' but the query for the dynamic SCSI ID failed, cannot auto-create image");
      }
    }
    else
    {
      logmsg("---- Ignoring AS400_DiskProfile in [" DYNAMIC_SCSI_INI_SECTION "]: this board does"
             " not support dynamic SCSI IDs, use a [SCSI<X>] section with a fixed ID instead");
    }
  }
#endif // DYNAMIC_SCSI_ID

  for (int id = 0; id < S2S_MAX_TARGETS; id++)
  {
    if (s2s_getConfigById(id))
      continue; // the scan below already found a real image for this ID

    if (scsiDiskImageWasConfigured(id))
    {
      // A real image (IMG0=/RAW:/PART:n/directory-scan result) WAS found
      // and an open WAS attempted for this ID -- it just failed (wrong
      // block size, partition too small, corrupt file, etc.). Auto-
      // creating an unrelated new file here would silently paper over
      // that failure instead of leaving the device disabled the way the
      // failed open already (correctly) intended -- confirmed as a real
      // bug via a real screenlog: a PART:n rejected for an incompatible
      // block size fell through to here and tried to auto-create a
      // multi-hundred-MB file on a card too small to hold it.
      continue;
    }

    char section[SCSI_INI_SECTION_SIZE];
    scsiGetIniSection(id, section, sizeof(section));
    ini_gets(section, "AS400_DiskProfile", "", buf->profileName, sizeof(buf->profileName), CONFIGFILE);

    bool is_dynamic = false;
#ifdef DYNAMIC_SCSI_ID
    if (dynamic_id >= 0 && id == (int)dynamic_id)
    {
      // [SCSIn] wins over this ID's own [SCSI<X>] section, the same precedence
      // applyDynamicSectionOverrides() gives the ordinary device settings and
      // readAS400Key() (custom_vendor_inquiry.cpp) gives the AS400_* keys.
      is_dynamic = true;
      strncpy(buf->profileName, dynamicProfile, sizeof(buf->profileName) - 1);
      buf->profileName[sizeof(buf->profileName) - 1] = '\0';
    }
#endif // DYNAMIC_SCSI_ID

    if (buf->profileName[0] == '\0')
      continue;

    g_scsi_settings.initDevice(id, S2S_CFG_FIXED);
#ifdef DYNAMIC_SCSI_ID
    if (is_dynamic)
    {
      // Pick up [SCSIn]'s BlockSize / AlignUnalignedAccesses / etc. before the
      // image is sized from them below.
      g_scsi_settings.applyDynamicSectionOverrides(id);
    }
#endif // DYNAMIC_SCSI_ID
    if (g_scsi_settings.getDevice(id)->blockSize == 0)
    {
      g_scsi_settings.getDevice(id)->blockSize = DEFAULT_BLOCKSIZE;
    }
    parseCustomInquiryData(id, S2S_CFG_FIXED);

    uint32_t blockSize = 0, sectors = 0;
    if (!getAS400ProfileCapacity(id, &blockSize, &sectors) || blockSize == 0 || sectors == 0)
    {
      logmsg("---- SCSI ID ", id, ": AS400_DiskProfile '", buf->profileName,
             "' has no usable BlockSize/Sectors, cannot auto-create image");
      continue;
    }

    memset(buf->fullname, '\0', sizeof(buf->fullname));
    strncpy(buf->fullname, buf->imgdir, MAX_FILE_PATH);
    if (buf->fullname[strlen(buf->fullname) - 1] != '/') strcat(buf->fullname, "/");
    char idchar = is_dynamic ? DYNAMIC_SCSI_ID_CHAR : scsiEncodeID(id);
    snprintf(buf->imageName, sizeof(buf->imageName), "HD%c0-%s.hda", idchar, buf->profileName);
    strcat(buf->fullname, buf->imageName);

    // Account for AlignUnalignedAccesses: a gapped-layout image needs more
    // physical SD card space than its logical sectors*blockSize (see
    // ZuluSCSI_gap_layout.h) -- passing that logical size to
    // createImageFile() here would silently under-allocate the file.
    zuluscsi_align_unaligned_t alignMode = gapLayoutResolveAuto(
        (zuluscsi_align_unaligned_t)g_scsi_settings.getDevice(id)->alignUnalignedAccesses, blockSize);
    uint64_t size = gapLayoutPhysicalSize(alignMode, blockSize, sectors);
    logmsg("---- No image found for SCSI ID ", id, ", auto-creating ",
           (int)(size / (1024 * 1024)), " MB as '", buf->imageName, "' per AS400_DiskProfile '",
           buf->profileName, "' in [", is_dynamic ? DYNAMIC_SCSI_INI_SECTION : section, "]",
           alignMode != ALIGN_UNALIGNED_OFF ? " (includes AlignUnalignedAccesses padding)" : "");

    if (!createImageFile(buf->imageName, size))
    {
      logmsg("---- Failed to auto-create image for SCSI ID ", id);
      continue;
    }

    if (scsiDiskOpenHDDImage(id, buf->fullname, 0, blockSize, S2S_CFG_FIXED, true))
    {
      foundImage = true;
    }
    else
    {
      logmsg("---- Failed to open auto-created image for SCSI ID ", id);
    }
  }

  return foundImage;
}
#endif

static bool mountSDCard();
static void spin_for_reboot(bool rebooting);

#ifdef DYNAMIC_SCSI_ID
// set the Dynamic SCSI ID
static void configDynamicScsiId()
{
  
  int8_t id_override = ini_getl("SCSI", "DynamicScsiId", -1, CONFIGFILE);
  if (id_override >= 0)
  {
    logmsg("Dynamic SCSI ID overridden by 'DynamicScsiId = ", (int) id_override,"' in ", CONFIGFILE);
    scsiDiskSetDynamicId(id_override);
  }
  else
  {
    // This is nearly like the main loop as it could loop indefinitely
    // It allows for menu reset and saving the log file to the SD so the user can figure
    // out if they are hanging due to a bad SCA connection
    bool first_loop = true;
    uint32_t check_sd_start = millis();
    FsFile file_check;
    file_check = SD.open("/", O_RDONLY);
    if (SD.card() && SD.sdErrorCode() == 0 && file_check.isOpen())
        file_check.close();
    else
      g_sdcard_present = mountSDCard();
    
    init_logfile();

    bool sca_hw_works = false;
    do {
      sca_hw_works = zuluscsi_sca_hw_update();

      if (first_loop && sca_hw_works && !zuluscsi_sca_hw_valid())
      {
        logmsg("SCA connector reported not mated (check the SCA connection) - will poll indefinitely until SCA is properly seated.");
        logmsg("To override set 'DynamicScsiId = <0 - ",S2S_MAX_TARGETS - 1,">' in ", CONFIGFILE, " or do not use 'n' for image SCSI ID");
      }
      first_loop = false;

      // psuedo main loop - for logging, to trap resets and SD card removal/inserts
      // rebooting into SD card reader doesn't work, but standard reboot does
      if ((uint32_t)(millis() - check_sd_start) > 3000)
      {
        file_check = SD.open("/", O_RDONLY);
        if (SD.card() && SD.sdErrorCode() == 0 && file_check.isOpen())
        {
          file_check.close();
        }
        else
        {
          g_sdcard_present = mountSDCard();
          init_logfile();
        }
        check_sd_start = millis();
      }

      platform_reset_watchdog();
      platform_poll();
      save_logfile();
      // if the SD card has been removed and this setting changed to a valid ID
      id_override = ini_getl("SCSI", "DynamicScsiId", -1, CONFIGFILE);
      if (id_override >= 0 && id_override < S2S_MAX_TARGETS)
      {
        scsiDiskSetDynamicId(id_override);
        break;
      }
      spin_for_reboot(g_rebooting);
    } while (sca_hw_works && !zuluscsi_sca_hw_valid());

    if (id_override < 0 && sca_hw_works)
      scsiDiskSetDynamicId(zuluscsi_sca_hw_scsi_id());
  }
}
#endif

// Iterate over the root path in the SD card looking for candidate image files.
bool findHDDImages()
{
#ifdef ZULUSCSI_HARDWARE_CONFIG
  if (g_hw_config.is_active())
  {
    return false;
  }
#endif // ZULUSCSI_HARDWARE_CONFIG
  char imgdir[MAX_FILE_PATH];
  ini_gets("SCSI", "Dir", "/", imgdir, sizeof(imgdir), CONFIGFILE);
  int dirindex = 0;
  

  logmsg("Finding images in directory ", imgdir, ":");

  FsFile root;
  root.open(imgdir);
  if (!root.isOpen())
  {
    logmsg("Could not open directory: ", imgdir);
  }

  FsFile file;
  bool imageReady;
  bool foundImage = false;
  int usedDefaultId = 0;
  uint8_t removable_count = 0;
  uint8_t eject_btn_set = 0;
  uint8_t last_removable_device = 255;

  // Custom-inquiry state is reset once per full config-load pass in
  // readSCSIDeviceConfig() (which runs right before this function, see
  // reinitSCSI()), not here -- scsiDiskLoadConfig() also calls
  // parseCustomInquiryData() for SCSI IDs whose image lives in a per-ID
  // default subdirectory (TP0/, HD0/, etc.) rather than being found by this
  // function's own root-directory scan below, and a reset here would wipe
  // out that data.

  while (1)
  {
    if (!file.openNext(&root, O_READ))
    {
      // Check for additional directories with ini keys Dir1..Dir9
      while (dirindex < 10)
      {
        dirindex++;
        char key[5] = "Dir0";
        key[3] += dirindex;
        if (ini_gets("SCSI", key, "", imgdir, sizeof(imgdir), CONFIGFILE) != 0)
        {
          break;
        }
      }

      if (imgdir[0] != '\0')
      {
        logmsg("Finding images in additional directory Dir", (int)dirindex, " = \"", imgdir, "\":");
        root.open(imgdir);
        if (!root.isOpen())
        {
          logmsg("-- Could not open directory: ", imgdir);
        }
        continue;
      }
      else
      {
        break;
      }
    }

    char name[MAX_FILE_PATH+1];
    if(!file.isDir() || scsiDiskFolderContainsCueSheet(&file) || scsiDiskFolderIsTapeFolder(&file))
    {
      file.getName(name, MAX_FILE_PATH+1);
      file.close();

      // Special filename for clearing any previously programmed ROM drive
      if(strcasecmp(name, "CLEAR_ROM") == 0)
      {
        logmsg("-- Special filename: '", name, "'");
        romDriveClear();
        continue;
      }

      // Special filename for creating new empty image files
      if (strncasecmp(name, CREATEFILE, strlen(CREATEFILE)) == 0)
      {
        logmsg("-- Special filename: '", name, "'");
        char imgname[MAX_FILE_PATH+1];
        if (createImage(name, imgname))
        {
          // Created new image file, use its name instead of the name of the command file
          strncpy(name, imgname, MAX_FILE_PATH);
          name[MAX_FILE_PATH] = '\0';
        }
      }
      bool use_prefix = false;
      bool is_hd = (tolower(name[0]) == 'h' && tolower(name[1]) == 'd');
      bool is_cd = (tolower(name[0]) == 'c' && tolower(name[1]) == 'd');
      bool is_fd = (tolower(name[0]) == 'f' && tolower(name[1]) == 'd');
      bool is_mo = (tolower(name[0]) == 'm' && tolower(name[1]) == 'o');
      bool is_re = (tolower(name[0]) == 'r' && tolower(name[1]) == 'e');
      bool is_tp = (tolower(name[0]) == 't' && tolower(name[1]) == 'p');
      bool is_zp = (tolower(name[0]) == 'z' && tolower(name[1]) == 'p');
      bool is_jz = (tolower(name[0]) == 'j' && tolower(name[1]) == 'z');
#ifdef ZULUSCSI_NETWORK
      bool is_ne = (tolower(name[0]) == 'n' && tolower(name[1]) == 'e');
      bool is_am = (tolower(name[0]) == 'a' && tolower(name[1]) == 'm');
#endif // ZULUSCSI_NETWORK
#ifdef ENABLE_AUDIO_STREAM
      bool is_sn = (tolower(name[0]) == 's' && tolower(name[1]) == 'n');
#endif // ENABLE_AUDIO_STREAM

      if (is_hd || is_cd || is_fd || is_mo || is_re || is_tp || is_zp || is_jz
#ifdef ZULUSCSI_NETWORK
        || is_ne || is_am
#endif // ZULUSCSI_NETWORK
#ifdef ENABLE_AUDIO_STREAM
        || is_sn
#endif // ENABLE_AUDIO_STREAM
      )
      {
        // Check if the image should be loaded to microcontroller flash ROM drive
        bool is_romdrive = false;
        const char *extension = strrchr(name, '.');
        if (extension && strcasecmp(extension, ".rom") == 0)
        {
          is_romdrive = true;
        }

        // skip file if the name indicates it is not a valid image container
        if (!is_romdrive && !scsiDiskFilenameValid(name)) continue;

        // Defaults for Hard Disks
        int id  = 1; // 0 and 3 are common in Macs for physical HD and CD, so avoid them.
        int lun = 0;

        // Parse SCSI device ID
        int file_name_length = strlen(name);

        if(file_name_length > 2) { // HD[N]
#ifdef DYNAMIC_SCSI_ID
          // The dynamic ID character 'n' maps to the run time acquired SCSI ID.
          if (tolower(name[HDIMG_ID_POS]) == DYNAMIC_SCSI_ID_CHAR)
          {
             if (zuluscsi_is_sca())
             {
              // Lazily resolve the SCA SCSI ID the first time an 'n'-prefixed
              // image is found, so the expander is only queried when needed.
              if (scsiDiskGetDynamicId() < 0)
              {
                configDynamicScsiId();
              }

              int8_t dyn_id = scsiDiskGetDynamicId();
              if (dyn_id >= 0)
              {
                id = dyn_id;
                use_prefix = true;
              }
              else
              {
                logmsg("-- Ignoring \"", name, "\": uses dynamic ID char 'n' but query for ID failed");
                continue;
              }
            }
            else
            {
              logmsg("-- Ignoring \"", name, "\": this board does not support dynamic SCSI IDs, set 'n' to a valid SCSI ID");
              continue;
            }
          }
          else
#else // !DYNAMIC_SCSI_ID
          if (tolower(name[HDIMG_ID_POS]) == DYNAMIC_SCSI_ID_CHAR)
          {
            logmsg("-- Ignoring \"", name, "\": this board does not support dynamic SCSI IDs, set 'n' to a valid SCSI ID");
            continue;
          }
#endif // DYNAMIC_SCSI_ID
          {
            int tmp_id = scsiParseId(name[HDIMG_ID_POS]);
            if (tmp_id >= S2S_MAX_TARGETS)
            {
              logmsg("The file, ", name, " with SCSI ID: ", tmp_id, " is larger than allowed on the SCSI bus, skipping file");
              continue;
            }

            if(tmp_id > -1 && tmp_id < S2S_MAX_TARGETS)
            {
              id = tmp_id; // If valid id, set it, else use default
              use_prefix = true;
            }
            else
            {
              id = usedDefaultId++;
            }
          }
        }

        // Parse SCSI LUN number
        if(file_name_length > 3) { // HD0[N]
          int tmp_lun = name[HDIMG_LUN_POS] - '0';

          if(tmp_lun > -1 && tmp_lun < NUM_SCSILUN) {
            lun = tmp_lun; // If valid id, set it, else use default
          }
        }

        // Add the directory name to get the full file path
        char fullname[MAX_FILE_PATH * 2 + 2] = {0};
        strncpy(fullname, imgdir, MAX_FILE_PATH);
        if (fullname[strlen(fullname) - 1] != '/') strcat(fullname, "/");
        strcat(fullname, name);

        // Check whether this SCSI ID has been configured yet
        if (s2s_getConfigById(id))
        {
          logmsg("-- Ignoring ", fullname, ", SCSI ID ", id, " is already in use!");
          continue;
        }

#ifdef ZULUSCSI_NETWORK
        if ((is_ne || is_am) && !platform_network_supported())
        {
          logmsg("-- Ignoring ", fullname, ", networking is not supported on this hardware");
          continue;
        }
#endif // ZULUSCSI_NETWORK
        // Type mapping based on filename.
        // If type is FIXED, the type can still be overridden in .ini file.
        S2S_CFG_TYPE type = S2S_CFG_FIXED;
        if (is_cd) type = S2S_CFG_OPTICAL;
        if (is_fd) type = S2S_CFG_FLOPPY_14MB;
        if (is_mo) type = S2S_CFG_MO;
#ifdef ZULUSCSI_NETWORK
        if (is_ne) type = S2S_CFG_NETWORK;
        if (is_am) type = S2S_CFG_AMIGAWIFI;
#endif // ZULUSCSI_NETWORK
        if (is_re) type = S2S_CFG_REMOVABLE;
        if (is_tp) type = S2S_CFG_SEQUENTIAL;
        if (is_zp) type = S2S_CFG_ZIP100;
        if (is_jz) type = S2S_CFG_JAZ;
#ifdef ENABLE_AUDIO_STREAM
        if (is_sn) type = S2S_CFG_AUDIO;
#endif // ENABLE_AUDIO_STREAM

        g_scsi_settings.initDevice(id, type);
#ifdef DYNAMIC_SCSI_ID
        // For the dynamic target, [SCSIn] settings override [SCSI<X>] settings.
        if (id == (int)scsiDiskGetDynamicId())
            g_scsi_settings.applyDynamicSectionOverrides(id);
#endif
        // set the default block size now that we know the device type
        if (g_scsi_settings.getDevice(id)->blockSize == 0)
        {
          g_scsi_settings.getDevice(id)->blockSize = is_cd ?  DEFAULT_BLOCKSIZE_OPTICAL : DEFAULT_BLOCKSIZE;
        }
        int blk = getBlockSize(name, id);
        parseCustomInquiryData(id, type);

        scsiDiskGetImageConfig(id).tapeDensity = g_scsi_settings.getDevice(id)->tapeDensity;
        scsiDiskGetImageConfig(id).tapeBufferedMode = g_scsi_settings.getDevice(id)->tapeBufferedMode;

        // Open the image file
#ifdef PLATFORM_AS400
        if (id < S2S_MAX_TARGETS && isAS400ProfileMissing(id))
        {
          logmsg("-- Not opening ", fullname, " for id:", id, ", its AS400_DiskProfile was not found");
          continue;
        }
#endif
        if (id < S2S_MAX_TARGETS && is_romdrive)
        {
          logmsg("-- Loading ROM drive from ", fullname, " for id:", id);
          imageReady = scsiDiskProgramRomDrive(fullname, id, blk, type);
          if (imageReady)
          {
            foundImage = true;
          }
        }
        else if(id < S2S_MAX_TARGETS && lun < NUM_SCSILUN) {
          logmsg("-- Opening ", fullname, " for id:", id, " lun:", lun);

          imageReady = scsiDiskOpenHDDImage(id, fullname, lun, blk, type, use_prefix);
          if(imageReady)
          {
            foundImage = true;
          }
          else
          {
            logmsg("---- Failed to load image");
            continue;
          }
        } else {
          logmsg("-- Invalid lun or id for image ", fullname);
          continue;
        }
      }
    }
  }

  if(usedDefaultId > 0) {
    logmsg("Some images did not specify a SCSI ID. Last file will be used at ID ", usedDefaultId);
  }

#ifdef PLATFORM_AS400
  if (autoCreateAS400ProfileImages())
  {
    foundImage = true;
  }
#endif

  root.close();

  g_romdrive_active = scsiDiskActivateRomDrive();

  uint8_t max_bus_width_setting = g_scsi_settings.getSystem()->maxBusWidth;
  uint8_t current_bus_width = 8 << max_bus_width_setting; 
  if (max_bus_width_setting < PLATFORM_MAX_BUS_WIDTH)
  {
    logmsg("Max bus width set to ", (int)max_bus_width_setting, " (", (int)current_bus_width," bits), but device is capable of ", (int)8 << PLATFORM_MAX_BUS_WIDTH," bits.");
    logmsg("Host may ignore devices with SCSI IDs above ", (int)current_bus_width - 1, " and data transfers will only use ", (int)current_bus_width, " bits" );
  }

  // Print SCSI drive map
  for (int i = 0; i < S2S_MAX_TARGETS; i++)
  {
    const S2S_TargetCfg* cfg = s2s_getConfigByIndex(i);

    if (cfg && (cfg->scsiId & S2S_CFG_TARGET_ENABLED))
    {
      int capacity_kB = ((uint64_t)cfg->scsiSectors * cfg->bytesPerSector) / 1024;

      if (cfg->deviceType == S2S_CFG_NETWORK || cfg->deviceType == S2S_CFG_AMIGAWIFI)
      {
        logmsg("SCSI ID: ", (int)(cfg->scsiId & S2S_CFG_TARGET_ID_BITS),
              ", Type: ", (int)cfg->deviceType,
              ", Quirks: ", (int)cfg->quirks);
      }
      else
      {
        logmsg("SCSI ID: ", (int)(cfg->scsiId & S2S_CFG_TARGET_ID_BITS),
              ", Type: ", (int)cfg->deviceType,
              ", Quirks: ", (int)cfg->quirks,
              ", BlockSize: ", (int)cfg->bytesPerSector,
              ", Sectors: ", (int) cfg->scsiSectors,
              ", Size: ", capacity_kB, "kB",
              scsiDiskTypeIsRemovable((S2S_CFG_TYPE)cfg->deviceType) ? ", Removable" : ""
              );
       }
    }
  }
  // count the removable drives and drive with eject enabled
  for (uint8_t id = 0; id < S2S_MAX_TARGETS; id++)
  {
    const S2S_TargetCfg* cfg = s2s_getConfigByIndex(id);
    if (cfg  && (cfg->scsiId & S2S_CFG_TARGET_ENABLED ))
    {
       if (scsiDiskTypeIsRemovable((S2S_CFG_TYPE)cfg->deviceType))
        {
          removable_count++;
          last_removable_device = id;
          if (getEjectButton(id) != 0)
          {
            eject_btn_set++;
          }
        }
    }
  }

  if (removable_count == 1)
  {
    // If there is a removable device
    if (eject_btn_set == 1)
      logmsg("Eject button ", (int) getEjectButton(last_removable_device), " set to device with SCSI ID: ", (int)last_removable_device);
    else if (eject_btn_set == 0 && !platform_phy_eject_button())
    {
      logmsg("Found 1 removable device, to set an eject button see EjectButton in the '", CONFIGFILE,"', or the http://zuluscsi.com/manual");
    }
  }
  else if (removable_count > 1)
  {

    if (removable_count >= eject_btn_set && eject_btn_set > 0)
    {
      if (eject_btn_set == removable_count)
        logmsg("Eject set on all removable devices:");
      else
        logmsg("Eject set on the following SCSI IDs:");

      for (uint8_t id = 0; id < S2S_MAX_TARGETS; id++)
      {
        if( getEjectButton(id) != 0)
        {
          logmsg("-- SCSI ID: ", (int)id, " type: ", (int) s2s_getConfigById(id)->deviceType, " button: ", getEjectButton(id));
        }
      }
    }
    else
    {
      if (platform_phy_eject_button())
        logmsg("Other removable devices found, to set an eject button for different SCSI IDs see EjectButton in the '", CONFIGFILE,"', or the http://zuluscsi.com/manual");
      else
        logmsg("Multiple removable devices, to set an eject button see EjectButton in the '", CONFIGFILE,"', or the http://zuluscsi.com/manual");
    }
  }
  return foundImage;
}

/************************/
/* Config file loading  */
/************************/

void readSCSIDeviceConfig()
{
  s2s_configInit(&scsiDev.boardCfg);

  // Reset custom-inquiry state once for this whole config-load pass, not per
  // ID -- scsiDiskLoadConfig() below and findHDDImages() (called right after
  // this function, see reinitSCSI()) both call parseCustomInquiryData() once
  // per SCSI ID they discover an image for, and either one's own reset would
  // wipe out custom data the other already set for a different ID.
  resetCustomInquiryData();

  for (int i = 0; i < S2S_MAX_TARGETS; i++)
  {
    scsiDiskLoadConfig(i);
  }
}

/*********************************/
/* Main SCSI handling loop       */
/*********************************/

// Report how much of the settings cache the config file uses, and warn if it
// was too large to cache and has to be read from the SD card on every access.
// Called from reinitSCSI() rather than from the reload in mountSDCard(), so
// that the debug message is also shown when Debug is enabled in the config
// file itself instead of by the DIP switch.
static void logIniCacheUsage()
{
  uint32_t capacity = get_ini_cache_capacity();

  if (is_ini_cached())
  {
    dbgmsg("Original ", CONFIGFILE, " is ", (int)get_ini_file_length()," bytes, takes up ", (int)get_ini_cache_length(),
           " bytes in cache out of ", (int)capacity, " bytes after being processed");
  }
  else if (get_ini_file_length() > 0)
  {
    logmsg("WARNING: '", CONFIGFILE, "' stripped of comments does not fit in the ", (int)capacity,
           " byte settings cache and will be read from the SD card instead");
    dbgmsg("'", CONFIGFILE, "' is ", (int)get_ini_file_length(),
           " bytes and overflows the ", (int)capacity, " byte settings cache");
  }
}

// Write out the cached copy of the config file when DumpCachedSettings is set
static void dumpIniCache()
{
  if (!g_scsi_settings.getSystem()->dumpCachedSettings)
  {
    return;
  }

  if (dump_ini_cache(CONFIGFILECACHED))
  {
    logmsg("DumpCachedSettings: wrote ", (int)get_ini_cache_length(),
           " bytes of cached settings to '", CONFIGFILECACHED, "'");
  }
  else if (!is_ini_cached())
  {
    logmsg("WARNING: DumpCachedSettings is set but '", CONFIGFILE,
           "' is not cached, nothing to write to '", CONFIGFILECACHED, "'");
  }
  else
  {
    logmsg("WARNING: DumpCachedSettings failed to write '", CONFIGFILECACHED,
           "', SD error code: ", (int)SD.sdErrorCode());
  }
}

static bool mountSDCard()
{
  // Prepare for mounting new SD card by closing all old files.
  // When switching between FAT and exFAT cards the pointers
  // are invalidated and accessing old files results in crash.
  invalidate_ini_cache();
  scsiResetIniSectionWarnings();
  g_logfile.close();
  scsiDiskCloseSDCardImages();

  // Check for the common case, FAT filesystem as first partition
  if (platform_sd_card_init())
  {
#if defined(HAS_SDIO_CLASS) && HAS_SDIO_CLASS
    int speed = ((SdioCard*)SD.card())->kHzSdClk();
    if (speed > 0)
    {
      logmsg("SD card communication speed: ",
        (int)((speed + 500) / 1000), " MHz, ",
        (int)((speed + 1000) / 2000), " MB/s");
    }
#endif

    reload_ini_cache(CONFIGFILE);
    return true;
  }

  // Do we have any kind of card?
  if (!SD.card() || SD.sdErrorCode() != 0)
    return false;

  // Try to mount the whole card as FAT (without partition table)
  if (static_cast<FsVolume*>(&SD)->begin(SD.card(), true, 0))
    return true;

  // Failed to mount FAT filesystem, but card can still be accessed as raw image
  return true;
}

#ifdef RECLOCKING_SUPPORTED
// Mount the SD card again after the system clock changed. Some cards do not
// respond to commands for a while after the clock change (seen: up to about
// 1.1 s on a Blaster), so keep retrying for a time before giving up and
// leaving it to the main loop's card detection.
static bool mountSDCardAfterReclock()
{
  const uint32_t retry_time_ms = 2000;
  const uint32_t max_retry_delay_ms = 400;
  uint32_t retry_delay_ms = 50;
  uint32_t start = millis();

  for (int attempt = 1; ; attempt++)
  {
    if (mountSDCard())
    {
      if (attempt > 1)
      {
        logmsg("SD card mounted after reclock on attempt ", attempt, ", ",
               (int)(millis() - start), " ms after the first try");
      }
      return true;
    }

    uint32_t elapsed = millis() - start;
    if (attempt == 1)
    {
      logmsg("SD card not responding after reclock, error ", SD.sdErrorCode(),
             " data ", (uint32_t)SD.sdErrorData(), ", retrying for up to ", (int)retry_time_ms, " ms");
    }

    if (elapsed >= retry_time_ms)
    {
      logmsg("ERROR: SD card mount after reclock failed after ", attempt, " attempts in ",
             (int)elapsed, " ms, last error ", SD.sdErrorCode(), " data ", (uint32_t)SD.sdErrorData());
      return false;
    }

    platform_reset_watchdog();
    delay(retry_delay_ms);
    retry_delay_ms *= 2;
    if (retry_delay_ms > max_retry_delay_ms) retry_delay_ms = max_retry_delay_ms;
  }
}
#endif

// `power_on_with_sd` is true only for the power-on call, made once the card
// has mounted and before the SCSI bus has been served. It is what lends
// scsiDev.data to zpdbProfilesInit() so it can ingest /zulu_profiles. The
// ROM-drive call and the hot-insert call in the main loop pass false: by then
// that buffer is the host's, and the flash store they open is unaffected.
static void reinitSCSI(bool power_on_with_sd)
{
#if defined(ZULUSCSI_HARDWARE_CONFIG)
  if (!g_hw_config.is_active())
  {
    g_log_debug = ini_getbool("SCSI", "Debug", g_log_debug, CONFIGFILE);
  }
#else
  g_log_debug = ini_getbool("SCSI", "Debug", g_log_debug, CONFIGFILE);
#endif

  if (g_log_debug)
  {
      logmsg("===========================================================");
      logmsg(" Debug logging has been enabled. This will severely impact ");
      logmsg(" performance and is not recommended for normal use.        ");
      logmsg("===========================================================");
  }

  logIniCacheUsage();
  dumpIniCache();

#ifdef PLATFORM_HAS_INITIATOR_MODE
  if (platform_is_initiator_mode_enabled())
  {
    // Initialize scsiDev to zero values even though it is not used
    scsiInit();

    // Initializer initiator mode state machine
    scsiInitiatorInit();

    blinkStatus(BLINK_STATUS_OK);

    return;
  }
#endif

  if (ini_getbool("SCSI", "sniffer", 0, CONFIGFILE))
  {
    SD.remove(SNIFFERFILE);

#ifdef PLATFORM_HAS_SNIFFER
    platform_init_sniffer();
#else
    logmsg("-- Platform does not support SCSI bus sniffer, ignoring config file setting");
#endif
  }

  // Ingest any profile .ini files the card carries into the flash profile
  // store, then open it. Runs before any target configuration is read, since
  // AS400_DiskProfile= bindings resolve against the store.
  // The profile store keeps no buffer of its own, so lend it the SCSI command
  // buffer for the length of the call -- on this path nothing has been served
  // yet, and the scsiInit() further down re-initialises it afterwards anyway.
  // createImageFile() borrows the same buffer a little later in this same
  // function; the two uses are sequential, never overlapping.
  static_assert(sizeof(scsiDev.data) >= ZPDB_REBUILD_SCRATCH_SIZE,
                "scsiDev.data is too small to lend the ZPDB rebuild its scratch");
  zpdbProfilesInit(power_on_with_sd ? scsiDev.data : nullptr,
                   power_on_with_sd ? sizeof(scsiDev.data) : 0);

  scsiDiskResetImages();
#if defined(ZULUSCSI_HARDWARE_CONFIG)
  if (g_hw_config.is_active())
  {
    bool success;
    uint8_t scsiId = g_hw_config.scsi_id();
    g_scsi_settings.initDevice(scsiId, g_hw_config.device_type());

    logmsg("Direct/Raw mode enabled, using hardware switches for configuration");
    logmsg("-- SCSI ID set via DIP switch to ", (int) g_hw_config.scsi_id());
    char raw_filename[32];
    uint32_t start =  g_scsi_settings.getDevice(scsiId)->sectorSDBegin;
    uint32_t end = g_scsi_settings.getDevice(scsiId)->sectorSDEnd;

    if (start == end && end == 0)
    {
      strcpy(raw_filename, "RAW:0:0xFFFFFFFF");
    }
    else
    {
      snprintf(raw_filename, sizeof(raw_filename), "RAW:0x%lX:0x%lX",
        (unsigned long int) start, (unsigned long int) end);
    }

    success = scsiDiskOpenHDDImage(scsiId, raw_filename, 0,
                                   g_hw_config.blocksize(), g_hw_config.device_type());
    if (success)
    {
      if (g_scsi_settings.getDevicePreset(scsiId) != DEV_PRESET_NONE)
      {
        logmsg("---- Using device preset: ", g_scsi_settings.getDevicePresetName(scsiId));
      }
    }
    blinkStatus(BLINK_DIRECT_MODE);
  }
  else
#endif // ZULUSCSI_HARDWARE_CONFIG
  {
#if defined(PLATFORM_AS400) && defined(DYNAMIC_SCSI_ID)
    // Write the dynamic target's image while the ID is still unknown, so a
    // card can be prepared on a board that is not plugged into a backplane.
    autoCreateDynamicAS400Image();
#endif
#ifdef DYNAMIC_SCSI_ID
    // Lazily resolve the SCA SCSI ID the first time 'n'-prefixed directories
    // are found, so the expander is only queried when needed. A [SCSIn]
    // section that names an image on its own (Partition = n, IMG0, ImgDir)
    // has to resolve it here too: that target has no 'n'-named file or
    // directory anywhere on the card, so nothing else would ever trigger the
    // lookup and readSCSIDeviceConfig() below would skip the section.
    if (scsiDiskGetDynamicId() < 0 && zuluscsi_is_sca()
        && (scsiDiskHasDynamicDirs() || scsiDiskHasDynamicIniImage()))
    {
      configDynamicScsiId();
    }
    else if (scsiDiskGetDynamicId() < 0 && !zuluscsi_is_sca() && scsiDiskHasDynamicIniImage())
    {
      // Same situation as the 'n'-named image files in findHDDImages(), but
      // nothing later in the boot would mention the ignored section at all.
      logmsg("-- Ignoring [" DYNAMIC_SCSI_INI_SECTION "]: this board does not support dynamic SCSI IDs,"
             " use a [SCSI<ID>] section instead");
    }
#endif
    readSCSIDeviceConfig();
    findHDDImages();

    // Error if there are 0 image files
    if (!scsiDiskCheckAnyImagesConfigured())
    {
  #ifdef RAW_FALLBACK_ENABLE
      // An image that was configured but failed to open leaves its target
      // disabled (see image_config_t::image_config_attempted). Exposing the
      // whole card instead would hand its file system to the host because
      // of a configuration error.
      bool imageConfigured = false;
      for (int id = 0; id < S2S_MAX_TARGETS; id++)
      {
        if (scsiDiskImageWasConfigured(id))
        {
          imageConfigured = true;
        }
      }

      if (imageConfigured)
      {
        logmsg("No configured image could be opened, RAW fallback not enabled");
      }
      else
      {
        logmsg("No images found, enabling RAW fallback partition");
        g_scsi_settings.initDevice(RAW_FALLBACK_SCSI_ID, S2S_CFG_FIXED);
        scsiDiskOpenHDDImage(RAW_FALLBACK_SCSI_ID, "RAW:0:0xFFFFFFFF", 0,
                            RAW_FALLBACK_BLOCKSIZE);
      }
  #else
      logmsg("No valid image files found!");
  #endif // RAW_FALLBACK_ENABLE
      blinkStatus(BLINK_ERROR_NO_IMAGES);
    }
  }

  // Known once all images are open; read by init_logfile() and the crash
  // log saving, which must not write to a file system the host can change.
  g_rawdrive_active = scsiDiskExposesCardFileSystem();

  scsiPhyReset();
  scsiDiskInit();
  scsiInit();

#ifdef ZULUSCSI_NETWORK

  if (scsiDiskCheckAnyNetworkDevicesConfigured() && platform_network_supported())
  {
    if (platform_network_init(scsiDev.boardCfg.wifiMACAddress))
    {
      if (scsiDev.boardCfg.wifiSSID[0] != '\0')
      {
        platform_network_wifi_join(scsiDev.boardCfg.wifiSSID, scsiDev.boardCfg.wifiPassword, false);
      }
      else
      {
        logmsg("Wi-Fi device enabled, but no WiFi SSID specified.");
        logmsg("Please define \"WiFiSSID\" in the config file: ", CONFIGFILE, " under the heading \"[SCSI]\"");
      }
    }
    else
    {
      logmsg("A network SCSI device has been configured but cannot connect to the RM2 WiFi module");
    }
  }
  else
  {
    if (platform_network_supported() && scsiDev.boardCfg.wifiSSID[0] != '\0')
    {
      logmsg("Wi-Fi SSID specified as \"", scsiDev.boardCfg.wifiSSID, "\", but no SCSI ID assigned to a network device");
      logmsg("Please create an empty file \"NEx.img\", where x is the SCSI ID of the network device, on the SD card");
    }
    platform_network_deinit();
  }
#endif // ZULUSCSI_NETWORK

  scsiReinitComplete();
}

// Alert user that update bin file not used
static void check_for_unused_update_files()
{
  FsFile root = SD.open("/");
  FsFile file;
  char filename[MAX_FILE_PATH + 1];
  bool bin_files_found = false;
  while (file.openNext(&root, O_RDONLY))
  {
    if (!file.isDir())
    {
      size_t filename_len = file.getName(filename, sizeof(filename));
      if (strncasecmp(filename, "zuluscsi", sizeof("zuluscsi") - 1) == 0 &&
          strncasecmp(filename + filename_len - 4, ".bin", 4) == 0)
      {
        if (strncasecmp(filename, FIRMWARE_NAME_PREFIX, sizeof(FIRMWARE_NAME_PREFIX) - 1) == 0)
        {
          if (file.isReadOnly())
          {
              logmsg("The firmware file ", filename, " is read-only, the ZuluSCSI will continue to update every power cycle with this SD card inserted");
          }
          else
          {
              logmsg("Found firmware file ", filename, " on the SD card, to update this ZuluSCSI with the file please power cycle the board");
          }
        }
        else
        {
          bin_files_found = true;
          logmsg("Firmware update file \"", filename, "\" does not contain the board model string \"", FIRMWARE_NAME_PREFIX, "\"");
        }
      }
    }
  }
  if (bin_files_found)
  {
    logmsg("Please use the ", FIRMWARE_PREFIX ,"*.zip firmware bundle, or the proper .bin or .uf2 file to update the firmware.");
    logmsg("See http://zuluscsi.com/manual for more information");
  }
}

// CRC32 nibble table, PKZIP polynomial
static const uint32_t g_crc32_nibbles[16] = {
  0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC,
  0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
  0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
  0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C
};

__attribute__((optimize("Os")))
static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
  for (size_t i = 0; i < len; i++)
  {
    crc ^= data[i];
    crc = (crc >> 4) ^ g_crc32_nibbles[crc & 0x0F];
    crc = (crc >> 4) ^ g_crc32_nibbles[crc & 0x0F];
  }
  return crc;
}

// Checks the extracted image against the size and CRC32 from the zip header.
// Takes an already open file to keep firmware_update()'s stack frame down.
__attribute__((optimize("Os"), noinline))
static bool verify_extracted_firmware(FsFile &check, uint32_t expected_size,
                                      uint32_t expected_crc, uint8_t *buf, size_t bufsize)
{
  if (check.fileSize() != expected_size)
  {
    logmsg("Extracted firmware is ", (int)check.fileSize(), " bytes on the card");
    logmsg("Firmware package says ", (int)expected_size, " bytes");
    return false;
  }

  uint32_t crc = 0xFFFFFFFF;
  uint32_t total = 0;
  int bytes_read;
  while ((bytes_read = check.read(buf, bufsize)) > 0)
  {
    crc = crc32_update(crc, buf, bytes_read);
    total += bytes_read;
  }
  crc ^= 0xFFFFFFFF;

  if (total != expected_size)
  {
    logmsg("Could only read back ", (int)total, " bytes of the extracted firmware");
    return false;
  }

  if (crc != expected_crc)
  {
    logmsg("Firmware CRC on the card: ", crc);
    logmsg("Firmware CRC in the package: ", expected_crc);
    return false;
  }

  return true;
}

// Update firmware by unzipping the firmware package
static void firmware_update()
{
  const char firmware_prefix[] = FIRMWARE_PREFIX;
  FsFile root = SD.open("/");
  FsFile file;
  char name[MAX_FILE_PATH + 1];
  while (1)
  {
    if (!file.openNext(&root, O_RDONLY))
    {
      file.close();
      root.close();
      return;
    }
    if (file.isDir())
      continue;

    file.getName(name, sizeof(name));
    if (strlen(name) + 1 < sizeof(firmware_prefix))
      continue;
    if ( strncasecmp(firmware_prefix, name, sizeof(firmware_prefix) -1) == 0)
    {
      break;
    }
  }

  logmsg("Found firmware package ", name);
  // example fixed length at the end of the filename
  const uint32_t postfix_filename_length = sizeof("_2025-02-21_e4be9ed.bin") - 1;
  const uint32_t target_filename_length = sizeof(FIRMWARE_NAME_PREFIX) - 1 + postfix_filename_length;
  zipparser::Parser parser = zipparser::Parser(FIRMWARE_NAME_PREFIX, sizeof(FIRMWARE_NAME_PREFIX) - 1, target_filename_length);
  uint8_t buf[512];
  int32_t parsed_length;
  int bytes_read = 0;
  while ((bytes_read = file.read(buf, sizeof(buf))) > 0)
  {
    parsed_length = parser.Parse(buf, bytes_read);
    // bytes_read, not sizeof(buf): a short read would break both seeks below
    if (parsed_length == bytes_read)
       continue;
    if (parsed_length >= 0)
    {
      if (!parser.FoundMatch())
      {
        parser.Reset();
        file.seekSet(file.position() - (bytes_read - parsed_length) + parser.GetCompressedSize());
      }
      else
      {
        // seek to start of data in matching file
        file.seekSet(file.position() - (bytes_read - parsed_length));
        break;
      }
    }
    if (parsed_length < 0)
    {
      logmsg("Filename character length of ", (int)target_filename_length , " with a prefix of ", FIRMWARE_NAME_PREFIX, " not found in ", name);
      file.close();
      root.close();
      return;
    }
  }

  
  if (parser.FoundMatch())
  {

    logmsg("Unzipping matching firmware with prefix: ", FIRMWARE_NAME_PREFIX);
    FsFile target_firmware;
    char firmware_name[64] = {0};
    memcpy(firmware_name, FIRMWARE_NAME_PREFIX, sizeof(FIRMWARE_NAME_PREFIX) - 1);
    memcpy(firmware_name + sizeof(FIRMWARE_NAME_PREFIX) - 1, ".bin", sizeof(".bin"));

    const uint32_t expected_size = parser.GetCompressedSize();
    const uint32_t expected_crc = parser.GetCrc();
    bool extracted = false;

    if (!target_firmware.open(&root, firmware_name, O_BINARY | O_WRONLY | O_CREAT | O_TRUNC))
    {
      logmsg("Could not create the firmware image on the SD card");
    }
    else
    {
      uint32_t position = 0;
      bool write_ok = true;
      while (position < expected_size && (bytes_read = file.read(buf, sizeof(buf))) > 0)
      {
        if ((uint32_t)bytes_read > expected_size - position)
          bytes_read = expected_size - position;

        if (target_firmware.write(buf, bytes_read) != (size_t)bytes_read)
        {
          logmsg("SD card write failed at offset ", (int)position, " while extracting firmware");
          write_ok = false;
          break;
        }
        position += bytes_read;
      }

      if (write_ok && target_firmware.getWriteError())
      {
        logmsg("SD card reported a write error while extracting firmware");
        write_ok = false;
      }
      target_firmware.close();

      if (write_ok && position != expected_size)
      {
        logmsg("Firmware package ended early at byte ", (int)position, ", it is truncated");
        write_ok = false;
      }

      if (write_ok)
      {
        // A write that never reached the card looks fine from the write side
        if (!target_firmware.open(&root, firmware_name, O_BINARY | O_RDONLY))
        {
          logmsg("Could not reopen the extracted firmware to verify it");
        }
        else
        {
          extracted = verify_extracted_firmware(target_firmware, expected_size,
                                                expected_crc, buf, sizeof(buf));
          target_firmware.close();
        }
      }
    }

    file.close();

    if (extracted)
    {
      // Drop the package only once the image verifies, so a bad
      // extraction can still be retried
      root.remove(name);
      root.close();
      logmsg("Update extracted from package, rebooting MCU");
      platform_flush_usb_log();
      g_rebooting = true;
    }
    else
    {
      root.remove(firmware_name);
      logmsg("Firmware update failed, keeping the package - power cycle to retry");
      root.close();
    }
    return;
  }
  file.close();
  root.close();
}

// Checks if SD card is still present
static bool poll_sd_card()
{
#ifdef SD_USE_SDIO
  return SD.card()->status() != 0 && SD.card()->errorCode() == 0;
#else
  uint32_t ocr;
  return SD.card()->readOCR(&ocr);
#endif
}

// Forward declaration for kiosk restore function
static void kiosk_restore_images();

static void init_eject_button()
{
  if (platform_phy_eject_button() &&  !g_scsi_settings.isEjectButtonSet())
  {
    for (uint8_t i = 0; i < S2S_MAX_TARGETS; i++)
    {
      S2S_CFG_TYPE dev_type = (S2S_CFG_TYPE)scsiDev.targets[i].cfg->deviceType;
      if (dev_type == S2S_CFG_OPTICAL
          ||dev_type == S2S_CFG_ZIP100
          || S2S_CFG_IS_JAZ(dev_type)
          || dev_type == S2S_CFG_REMOVABLE
          || dev_type == S2S_CFG_FLOPPY_14MB
          || dev_type == S2S_CFG_MO
          || dev_type == S2S_CFG_SEQUENTIAL
      )
      {
          setEjectButton(i, platform_phy_eject_button());
          logmsg("Setting hardware eject button ", (int)platform_phy_eject_button(), " to the first ejectable device on SCSI ID ", (int)i);
          break;
      }
    }
  }
}

extern uint32_t g_i2c_bus_speed;
// Set by zuluscsi_setup_sd_card() when ControlBoardEEPROMProgramming = 1 with a good
// ZULUCONTROLBOARDEEPROM*.ini file. SCSI isn't started, and zuluscsi_setup() runs
// control_board_programming_loop() after USB MSC mode.
static bool g_control_board_programming = false;

// SCSI has been started, programming can't replace it until the next boot
static bool g_scsi_started = false;

// The ZuluSCSI only programs control boards. SCSI isn't started, so the bus is never serviced.
// Doesn't return, setting ControlBoardEEPROMProgramming = 0 and rebooting goes back to normal.
static void control_board_programming_loop()
{
  init_logfile();
  logmsg("Control board programming mode, SCSI is off until ControlBoardEEPROMProgramming = 0. "
         "Connect the control boards one at a time.");
  while (true)
  {
    platform_reset_watchdog();
    platform_poll();
    controlBoardEEPROMPoll();
    save_logfile();

    if (g_rebooting)
    {
      save_logfile(true);
      g_logfile.close();
      SD.card()->syncDevice();
      platform_reset_mcu(1000);
      while (true)
      {
        platform_poll();
        platform_reset_watchdog();
      }
    }
  }
}

// Place all the setup code that requires the SD card to be initialized here
// Which is pretty much everything after platform_init and and platform_late_init
static void zuluscsi_setup_sd_card(bool wait_for_card = true)
{
  g_sdcard_present = mountSDCard();

  if(!g_sdcard_present)
  {
    if (SD.sdErrorCode() == platform_no_sd_card_on_init_error_code())
    {
  #ifdef PLATFORM_HAS_INITIATOR_MODE
      if (platform_is_initiator_mode_enabled())
      {
        logmsg("No SD card detected, imaging to SD card not possible");
      }
      else
  #endif
      {
        logmsg("No SD card detected, please check SD card slot to make sure it is in correctly");
      }

      // if booting and no card found, we want to init the display here as it usually gets initiated
      // from reading the config
      initUIPostSDInit(false);
    }
    dbgmsg("SD card init failed, sdErrorCode: ", (int)SD.sdErrorCode(),
           " sdErrorData: ", (int)SD.sdErrorData());

    if (romDriveCheckPresent())
    {
      g_scsi_started = true;
      reinitSCSI(false); // no card was present, so there is nothing to ingest
      if (g_romdrive_active)
      {
        if (g_displayEnabled)
        {
          sdCardStateChanged(g_sdcard_present, g_romdrive_active);
        }
        logmsg("Enabled ROM drive without SD card");
        return;
      }
    }

    do
    {
      blinkStatus(BLINK_ERROR_NO_SD_CARD);

      if (g_displayEnabled)
      {
        uint32_t input_wait_start = millis();
        while ((uint32_t)(millis() - input_wait_start) < 500)
        {
          controlLoop();
        }
      }

      platform_reset_watchdog();
      g_sdcard_present = mountSDCard();

    } while (!g_sdcard_present && wait_for_card && !g_rebooting);
    blink_cancel();
    LED_OFF();

    if (g_sdcard_present)
    {
      logmsg("SD card init succeeded after retry");
    }
    else
    {
      logmsg("Continuing without SD card");
    }
  }
  if (g_displayEnabled)
  {
    sdCardStateChanged(g_sdcard_present, g_romdrive_active);
  }
  check_for_unused_update_files();
  firmware_update();



  if (g_sdcard_present)
  {
    if (SD.clusterCount() == 0)
    {
      logmsg("SD card without filesystem!");
    }

    print_sd_info();

#ifdef PLATFORM_AS400
    splitCustomProfileDefinitions();
#endif

    char presetName[32];
    ini_gets("SCSI", "System", "", presetName, sizeof(presetName), CONFIGFILE);
    scsi_system_settings_t *cfg = g_scsi_settings.initSystem(presetName, true);

    // Read again when USB MSC mode exits, so changes made over USB take effect
    if (g_scsi_started)
    {
      if (cfg->controlBoardEEPROMProgramming)
      {
        logmsg("ControlBoardEEPROMProgramming takes effect when the ZuluSCSI reboots, SCSI has already started");
      }
      g_control_board_programming = false;
    }
    else
    {
      g_control_board_programming = controlBoardEEPROMInit();
    }
    if (g_control_board_programming)
    {
      return; // zuluscsi_setup() runs the programming loop after USB MSC mode
    }

    initUIPostSDInit(true);

    #ifdef RECLOCKING_SUPPORTED
    zuluscsi_speed_grade_t speed_grade = (zuluscsi_speed_grade_t) g_scsi_settings.getSystem()->speedGrade;
    if (speed_grade != zuluscsi_speed_grade_t::SPEED_GRADE_DEFAULT)
    { 
      logmsg("Speed grade set to ", g_scsi_settings.getSpeedGradeString(), " reclocking system");

      // Finish any SD card transfer before the clock changes. A read left open
      // for prefetch, or a write the card is still programming, must not be cut
      // off by the reclock, or the card can fail to respond to reinitialization.
      // The log file is closed here, while the card still works, rather than
      // after the reclock in mountSDCard().
      g_logfile.close();
      if (g_sdcard_present && SD.card() && !SD.card()->syncDevice())
      {
        logmsg("Finishing SD card transfers before reclocking failed, error ", SD.sdErrorCode(),
               " data ", (uint32_t)SD.sdErrorData());
      }

      if (platform_reclock(speed_grade))
      {
        logmsg("======== Reinitializing ZuluSCSI after reclock ========");
        g_sdcard_present = mountSDCardAfterReclock();
      }
    }
    else
    {
#ifndef ENABLE_AUDIO_OUTPUT // if audio is enabled, skip message because reclocking occurred earlier
      logmsg("Speed grade set to Default, skipping reclocking");
#endif
    }
#endif

    int boot_delay_ms = cfg->initPreDelay;
    if (boot_delay_ms > 0)
    {
      logmsg("Pre SCSI init boot delay in millis: ", boot_delay_ms);
      delay(boot_delay_ms);
    }
    platform_post_sd_card_init();

    // IOTrace must be enabled before kiosk_restore_images()/reinitSCSI()
    // open any images, not just later inside init_logfile() below --
    // otherwise every IOTRACE_REC_IMAGEOPEN record from the initial boot-time
    // image open (the only one most sessions ever get -- see
    // ImageBackingStore::_internal_open()) is silently dropped, because
    // iotrace_*() calls are no-ops until iotrace_enabled_ref() is set.
    // Confirmed 2026-09-13: two full real captures with zero IMAGEOPEN
    // records each. iotrace_init() is idempotent per boot (see its own
    // first_call_this_boot guard), so the later call inside init_logfile()
    // is a harmless no-op once this one has already run.
    iotrace_load_setting();
    iotrace_init();

#ifdef PLATFORM_HAS_INITIATOR_MODE
    if (!platform_is_initiator_mode_enabled())
#endif
      kiosk_restore_images();

    init_logfile();
    g_scsi_started = true;
    reinitSCSI(true); // power-on with a card: the one place profiles are ingested

    boot_delay_ms = cfg->initPostDelay;
    if (boot_delay_ms > 0)
    {
      logmsg("Post SCSI init boot delay in millis: ", boot_delay_ms);
      delay(boot_delay_ms);
    }

  }

  if (g_sdcard_present)
  {
    init_logfile();
    if (ini_getbool("SCSI", "DisableStatusLED", false, CONFIGFILE))
    {
      platform_disable_led();
    }
  }
#ifdef PLATFORM_HAS_INITIATOR_MODE
  if (!platform_is_initiator_mode_enabled())
#endif
  {
    init_eject_button();
  }
#ifdef ZULUCONTROL_FIRMWARE
  zuluWebUINotifySDCardReady();
#endif
  blinkStatus(BLINK_STATUS_OK);
}

extern "C" void zuluscsi_setup(void)
{
  platform_init();
  platform_late_init();

  // An .ini file too large to cache is rescanned from the SD card for every
  // setting that is read, which can take longer than the watchdog allows.
  set_ini_keep_alive_callback(&platform_reset_watchdog);

  bool is_initiator = false;
#ifdef PLATFORM_HAS_INITIATOR_MODE
  is_initiator = platform_is_initiator_mode_enabled();
#endif

  zuluscsi_setup_sd_card(!is_initiator);

#ifdef PLATFORM_MASS_STORAGE
  static bool check_mass_storage = true;
  if ((check_mass_storage || (platform_rebooted_into_mass_storage() != MASS_STORAGE_MODE_NONE)) && !is_initiator && g_sdcard_present)
  {
    if (g_scsi_settings.getSystem()->enableUSBMassStorage
       || g_scsi_settings.getSystem()->usbMassStoragePresentImages
       || platform_rebooted_into_mass_storage() != MASS_STORAGE_MODE_NONE
    )
    {
      check_mass_storage = false;

      // perform checks to see if a computer is attached and return true if we should enter MSC mode.
      if (platform_sense_msc())
      {
        zuluscsi_msc_loop();
        logmsg("Re-processing filenames and zuluscsi.ini config parameters");
        zuluscsi_setup_sd_card();
      }
    }
  }
#endif

  if (g_control_board_programming)
  {
    control_board_programming_loop(); // doesn't return
  }

  

  logmsg("Clock set to: ", (int) platform_sys_clock_in_hz(), "Hz");
#if ZULUSCSI_RESERVED_SRAM_LEN > 0
    dbgmsg("Shared buffer has ", (int) reserve_buffer_left(), " bytes left out of ", (int) ZULUSCSI_RESERVED_SRAM_LEN, " bytes total");
#endif
#if defined(STARTUPSOUND) && defined(ENABLE_AUDIO_OUTPUT)
  if (g_sdcard_present && SD.exists(STARTUPSOUND))
  {
    if (g_scsi_settings.getSystem()->enableCDAudio)
    {
      logmsg("Playing " STARTUPSOUND);
      audio_play_wav(STARTUPSOUND);
    }
  }
#endif
#ifdef ZULUCONTROL_FIRMWARE
  if (g_sdcard_present && g_i2c_claimed)
  {
    FsFile root = SD.open("/", O_RDONLY);
    FsFile file;
    char *filename = new char[MAX_FILE_PATH+1];
    while (file.openNext(&root))
    {
      file.getName(filename, MAX_FILE_PATH+1);
      const char *extension = strrchr(filename, '.');
      if (extension && strncasecmp(extension, ".uf2", 4) == 0 && strncasecmp(filename, ZULUCONTROL_UF2_PREFIX, sizeof(ZULUCONTROL_UF2_PREFIX) - 1) == 0)
      {
        file.close();
        logmsg("ZuluControl-firmware UF2, \"", filename, "\", found on SD card, attempting to upgrade firmware");
        zuluWebUIUpgradeFirmware(filename);
        break;
      }
    }
    delete[] filename;
    filename = nullptr;
    file.close();
    root.close();

    zuluWebUIInit();
  }
#endif

#ifdef PLATFORM_AS400
  if (g_sdcard_present)
  {
    // Settings SdTrim and SdScrub; measures the card's erase if either is on
    sdTrimStart();
  }
#endif

  logmsg("Firmware initialization complete!");
}

void control_disk_swap()
{
#if defined(CONTROL_BOARD)
  if (g_pendingLoadIndex != -1)
  {
    loadImage();
  }
#endif
}

static void spin_for_reboot(bool rebooting)
{
  if (rebooting)
  {
    while (!scsiIsWriteFinished(NULL) || !scsiIsReadFinished(NULL))
    {
      platform_reset_watchdog();
    }
    scsiDiskCloseSDCardImages();
    save_logfile();
    g_logfile.close();
    SD.card()->syncDevice();
    platform_reset_mcu(1000);
    while(1)
    {
      platform_poll();
      blink_poll();
      platform_reset_watchdog();
    }
  }
}

extern "C" void zuluscsi_main_loop(void)
{
    // While timer for reboot is going, attempt to close SD images
  spin_for_reboot(g_rebooting);

  static uint32_t sd_card_check_time = 0;
  static uint32_t last_request_time = 0;

  // IOTrace Layer C: five sub-calls are timed directly (platform_poll(),
  // scsiPoll(), scsiDiskPoll(), save_logfile(), and the SD hotplug check/
  // remount block) -- save_logfile() and the SD maintenance block were
  // added 2026-09-13 after a first real capture showed the OTHER bucket
  // (everything not individually timed) at 34.7% with zero attribution;
  // both do their own SD-card I/O, the plausible reason to split them out.
  // Everything else still left in one iteration (control_disk_swap,
  // blink_poll, controlLoop, etc.) is attributed to IOTRACE_BUCKET_OTHER
  // by subtraction against the whole iteration's own span, rather than
  // wrapping every remaining call individually -- this is temporary
  // falsework, not code meant to stay, so cheaper/lower-risk wins unless a
  // capture shows a specific remaining call is worth breaking out too. No-ops
  // entirely when IOTrace= is off (see ZuluSCSI_iotrace.h) or outside
  // PLATFORM_AS400.
  uint64_t iotrace_iter_start = iotrace_now_us();
  uint32_t iotrace_platform_poll_us = 0;
  uint32_t iotrace_scsi_poll_us = 0;
  uint32_t iotrace_disk_compute_us = 0;
  uint32_t iotrace_save_logfile_us = 0;
  uint32_t iotrace_sd_maintenance_us = 0;

  bool is_initiator = false;
#ifdef PLATFORM_HAS_INITIATOR_MODE
  is_initiator = platform_is_initiator_mode_enabled();
#endif

  platform_reset_watchdog();
  uint64_t iotrace_t0 = iotrace_now_us();
  platform_poll();
  iotrace_platform_poll_us = (uint32_t)(iotrace_now_us() - iotrace_t0);
  iotrace_loop_account(IOTRACE_BUCKET_PLATFORM_POLL, iotrace_platform_poll_us);

  if (!is_initiator)
    diskEjectButtonUpdate(scsiDev.phase == BUS_FREE);
  blink_poll();

  if (g_displayEnabled && scsiDev.phase == BUS_FREE)
  {
    control_disk_swap();
    controlLoop();
  }

#ifdef ZULUSCSI_NETWORK
  platform_network_poll();
#endif // ZULUSCSI_NETWORK

#ifdef PLATFORM_HAS_INITIATOR_MODE
  if (is_initiator)
  {
    scsiInitiatorMainLoop();
    save_logfile();
  }
  else
#endif
  {
    iotrace_t0 = iotrace_now_us();
    scsiPoll();
    iotrace_scsi_poll_us = (uint32_t)(iotrace_now_us() - iotrace_t0);
    iotrace_loop_account(IOTRACE_BUCKET_SCSI_POLL, iotrace_scsi_poll_us);

    iotrace_t0 = iotrace_now_us();
    scsiDiskPoll();
    iotrace_disk_compute_us = (uint32_t)(iotrace_now_us() - iotrace_t0);
    iotrace_loop_account(IOTRACE_BUCKET_DISK_COMPUTE, iotrace_disk_compute_us);

#ifdef PLATFORM_AS400
    sdScrubPoll();
#endif

    scsiLogPhaseChange(scsiDev.phase);

    // Save log periodically during status phase if there are new messages.
    // In debug mode, also save every 2 seconds if no SCSI requests come in.
    // SD card writing takes a while, during which the code can't handle new
    // SCSI requests, so normally we only want to save during a phase where
    // the host is waiting for us. But for debugging issues where no requests
    // come through or a request hangs, it's useful to force saving of log.
    if (scsiDev.phase == STATUS || (g_log_debug && (uint32_t)(millis() - last_request_time) > 2000))
    {
      iotrace_t0 = iotrace_now_us();
      save_logfile();
      iotrace_save_logfile_us = (uint32_t)(iotrace_now_us() - iotrace_t0);
      iotrace_loop_account(IOTRACE_BUCKET_SAVE_LOGFILE, iotrace_save_logfile_us);
      last_request_time = millis();
    }
  }

  iotrace_t0 = iotrace_now_us();
  if (g_sdcard_present)
  {
    // Check SD card status for hotplug
    if (scsiDev.phase == BUS_FREE
      && (uint32_t)(millis() - sd_card_check_time) > SDCARD_POLL_INTERVAL)
    {
      sd_card_check_time = millis();
      if (!poll_sd_card())
      {
        if (!poll_sd_card())
        {
          g_sdcard_present = false;
          logmsg("SD card removed, trying to reinit");
#ifdef ZULUCONTROL_FIRMWARE
          zuluWebUINotifySDCardRemoved();
#endif
          if (g_displayEnabled)
          {
            sdCardStateChanged(g_sdcard_present, g_romdrive_active);
          }
        }
      }
    }
  }

  if (!g_sdcard_present && !g_msc_initiator)
  { 
    // Try to remount SD card only when the bus is free as a ROM drive maybe
    // in the middle of a transfer
    if (scsiDev.phase == BUS_FREE
      && (uint32_t)(millis() - sd_card_check_time) > SDCARD_POLL_INSERT_INTERVAL)
    {
      g_sdcard_present = mountSDCard();
      sd_card_check_time = millis();
    }

    if (g_sdcard_present)
    {
      blink_cancel();
      LED_OFF();
      logmsg("SD card reinit succeeded");
      sdEraseGateReset(); // a different card may erase differently
      sdScrubReset();
      print_sd_info();
      if (g_displayEnabled)
      {
        sdCardStateChanged(g_sdcard_present, g_romdrive_active);
      }
      reinitSCSI(false); // card inserted while running -- scsiDev.data is in use
      init_logfile();
      init_eject_button();
      blinkStatus(BLINK_STATUS_OK);
#ifdef ZULUCONTROL_FIRMWARE
      zuluWebUINotifySDCardReady();
#endif
    }
    else if (!g_romdrive_active)
    {
      blinkStatus(BLINK_ERROR_NO_SD_CARD);
    }
  }
  iotrace_sd_maintenance_us = (uint32_t)(iotrace_now_us() - iotrace_t0);
  iotrace_loop_account(IOTRACE_BUCKET_SD_MAINTENANCE, iotrace_sd_maintenance_us);

  // IOTrace Layer C: OTHER = whatever's left of this iteration's total
  // span once the five explicitly-timed buckets (captured above into the
  // iotrace_*_us locals) are subtracted out -- see the comment at the top
  // of this function. DMA_WAIT isn't part of this subtraction: it's
  // accounted separately, as a sub-component of iotrace_disk_compute_us's
  // own span (inside scsiDiskPoll()'s own call chain), not additional time
  // on top of this iteration's total. iotrace_loop_account()/
  // iotrace_loop_tick() are no-ops when IOTrace= is off.
  {
    uint32_t iotrace_iter_us = (uint32_t)(iotrace_now_us() - iotrace_iter_start);
    uint32_t iotrace_accounted_us = iotrace_platform_poll_us + iotrace_scsi_poll_us +
                                     iotrace_disk_compute_us + iotrace_save_logfile_us +
                                     iotrace_sd_maintenance_us;
    iotrace_loop_account(IOTRACE_BUCKET_OTHER, iotrace_iter_us > iotrace_accounted_us ?
                          iotrace_iter_us - iotrace_accounted_us : 0);
    iotrace_loop_tick();
  }
}

// Kiosk mode: Read data with proper error handling (sometimes SD card read fails with timeout on large buffers)
// It also handles resetting the seek position in case of read errors
static size_t kiosk_read(FsFile& file, uint64_t current_pos, uint8_t* buffer, size_t to_read)
{
  size_t total_read = 0;
  int err_count = 0;
  size_t max_read = to_read; // maximum read size, whole block before retrying
  
  while (total_read < to_read)
  {
    size_t read_requested = to_read - total_read;
    read_requested = std::min(max_read, read_requested);

    int bytes_read_int = file.read(buffer + total_read, read_requested);
    
    if (bytes_read_int==-1)
    {
      file.seekSet(current_pos + total_read); // This should not be necessary, but it seems that there is a issue in the SD library that causes the file position to not be set correctly after a read failure in a multi-bloc read.

      bytes_read_int = 0; // Normalize error to 0
    }

    if (bytes_read_int!=read_requested)
    {
      logmsg("Kiosk restore: ERROR - Read failed - retrying" );
      delay(100);
      max_read = 512;
      if (err_count++ >= 10)
      {
        logmsg("Kiosk restore: ERROR - Too many read failures, giving up");
        break;
      }
    }
   
    total_read += bytes_read_int;
  }
  
  if (err_count > 0)
    logmsg("Kiosk restore: Read completed with ", err_count, " errors");

  return total_read;
}

// Kiosk mode: Restore image files from .ori backups for museum installations
static void kiosk_restore_images()
{
  int devCount = 0;

  FsFile root = SD.open("/");
  if (!root)
  {
    logmsg("Kiosk restore: Failed to open root directory");
    return;
  }

  FsFile originalTotal;
  char ori_name[MAX_FILE_PATH + 1];
  char tgt_name[MAX_FILE_PATH + 1];
  int restored_count = 0;

  // Scan for .ori files
  int totalOriFound = 0;

  while (originalTotal.openNext(&root, O_RDONLY))
  {
    if (originalTotal.isFile() && originalTotal.getName(ori_name, sizeof(ori_name)))
    {
      // Check if this is a .ori file
      size_t len = strlen(ori_name);
      if (len > 4 && strcasecmp(ori_name + len - 4, ".ori") == 0)
      {
        totalOriFound++;
      }
    }
  }

  FsFile original;

  root = SD.open("/");
  // Scan for .ori files
  while (original.openNext(&root, O_RDONLY))
  {
    if (original.isFile() && original.getName(ori_name, sizeof(ori_name)))
    {
      // Check if this is a .ori file
      size_t len = strlen(ori_name);
      if (len > 4 && strcasecmp(ori_name + len - 4, ".ori") == 0)
      {
        // Generate target filename by removing .ori extension
        strncpy(tgt_name, ori_name, len - 4); // Remove .ori
        tgt_name[len - 4] = '\0';

        // Get .ori file size
        uint64_t ori_size = original.size();
        logmsg("Kiosk restore: Found ", ori_name, " (", (int)(ori_size >> 20), " MB)");

        bool target_valid = false;

        // Check if target file already exists with correct size
        uint64_t target_size = 0;
        FsFile target = SD.open(tgt_name, O_RDONLY);
        if (target.isOpen())
        {
          target_size = target.size();
          target.close();

          if (target_size == ori_size)
          {
            target_valid = true;
          }
          else
          {
            SD.remove(tgt_name); // Will recreate with the correct size
          }
        }

        // Create target file if it doesn't exist or size mismatch
        // (with the hope it could be created as contiguous)
        if (!target_valid)
        {
          logmsg("Kiosk restore: Creating target file ", tgt_name, " with size ", (int)(ori_size >> 20), " MB");
          target = SD.open(tgt_name, O_WRONLY | O_CREAT | O_TRUNC);
          if (target.isOpen())
          {
            if (target.preAllocate(ori_size))
            {
              logmsg("Kiosk restore: Successfully preallocated ", tgt_name);
            }
            else
            {
              logmsg("Kiosk restore: Warning - Could not preallocate ", tgt_name, ", continuing anyway");
            }
            target.close();
          }
          else
          {
            logmsg("Kiosk restore: ERROR - Failed to create target file ", tgt_name);
            original.close();
            continue;
          }
        }

        // Copy .ori to image file
        logmsg("Kiosk restore: Copying ", ori_name, " to ", tgt_name, "...");
        uint32_t copy_start_time = millis();

        target = SD.open(tgt_name, O_WRONLY);
        if (!target.isOpen())
        {
          logmsg("Kiosk restore: ERROR - Failed to create ", tgt_name);
          original.close();
          continue;
        }

        // Use the shared SCSI buffer for copying
        size_t BUFFER_SIZE = sizeof(scsiDev.data);
        uint8_t *buffer = scsiDev.data;

        uint64_t bytes_copied = 0;
        uint32_t last_progress_mb = 0;
        bool copy_success = true;

        UIKioskCopyInit(devCount+1, totalOriFound, ori_size/BUFFER_SIZE, BUFFER_SIZE, tgt_name);

        original.rewind();
        uint32_t block = 0;
        uint32_t block_time = 0;
        uint32_t ui_update_start = millis();
        while (bytes_copied < ori_size && copy_success)
        {
          uint32_t time_start = millis();

          size_t to_read = ori_size - bytes_copied;
          to_read = to_read > BUFFER_SIZE ? BUFFER_SIZE : to_read;

          size_t bytes_read = kiosk_read(original, bytes_copied, buffer, to_read);
          
          if (bytes_read != to_read)
          {
            logmsg("Kiosk restore: ERROR - Read failed at offset ", (int)bytes_copied, " (", (int)to_read, " bytes requested, ", (int)bytes_read, " bytes read)");
            copy_success = false;
            break;
          }

          size_t bytes_written = target.write(buffer, bytes_read);
          if (bytes_written != bytes_read)
          {
            logmsg("Kiosk restore: ERROR - Write failed at offset ", (int)bytes_copied, " (", (int)bytes_read, " bytes requested, ", (int)bytes_written, " bytes written)");
            copy_success = false;
            break;
          }

          bytes_copied += bytes_read;

          // Progress indicator every 10MB with LED state toggle
          uint32_t progress_mb = (uint32_t)(bytes_copied >> 20);
          if (progress_mb >= last_progress_mb + 10)
          {
            logmsg("Kiosk restore: Progress ", (int)progress_mb, " MB / ", (int)(ori_size >> 20), " MB");
            last_progress_mb = progress_mb;
          }

          // Set LED based on current state with pattern [ON, OFF, ON, OFF, OFF]
          int led_state = progress_mb % 5;
          platform_write_led(led_state == 0 || led_state == 2);
          block_time += (uint32_t)(millis() - time_start);
          if ((uint32_t)(millis() - ui_update_start) > 250)
          {
            UIKioskCopyProgress(block_time, block);
            ui_update_start  = millis();
            block_time = 0;

          }
          block++;
        }
        
        devCount++;

        target.close();
        LED_OFF();

        uint32_t copy_time_ms = millis() - copy_start_time;
        int copy_speed_kbps = copy_time_ms > 0 ? (int)((ori_size / 1024) / (copy_time_ms / 1000.0)) : 0;

        if (copy_success && bytes_copied == ori_size)
        {
          logmsg("Kiosk restore: Successfully restored ", tgt_name, " (", (int)(ori_size >> 20), " MB) in ", (int)copy_time_ms, " ms, ", copy_speed_kbps, " kB/s");
          restored_count++;
        }
        else
        {
          logmsg("Kiosk restore: ERROR - Failed to restore ", tgt_name, " after ", (int)copy_time_ms, " ms");
        }
      }
    }
    original.close();
  }
  root.close();

  if (restored_count > 0)
  {
    logmsg("Kiosk restore: Completed - restored ", restored_count, " disk image(s)");
  }
}
