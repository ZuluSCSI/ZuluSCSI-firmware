/**
 * ZuluSCSI™ - Copyright (c) 2023-2026 Rabbit Hole Computing™
 * Copyright (c) 2023-2026 Eric Helgeson <eric@bluescsi.com>
 * 
 * This file is licensed under the GPL version 3 or any later version.  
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


#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_audio.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_settings.h"
#include <ZuluSCSI_platform_config.h>
#include "ZuluSCSI_platform.h"
#include <strings.h>
#include <stdio.h>
#include <inttypes.h>
#include <minIni.h>
#include <minIni_cache.h>

#include "ui.h"

// SCSI system and device settings
ZuluSCSISettings g_scsi_settings;

const char *systemPresetName[] = {"", "Mac", "MacPlus", "MPC3000", "MegaSTE", "X68000", "X68000-SCSI","X68000-SASI", "DOS", "NeXT", "PC-9801-55",
#ifdef PLATFORM_AS400
    "AS400", "AS400_BS520", "AS400_BS522", "AS400_CISC", "AS400_PPC",
#endif
};
const char *devicePresetName[] = {"", "ST32430N", 
#ifdef PLATFORM_AS400
    "AS400_BS520", "AS400_BS522", "AS400_CISC", "AS400_PPC",
#endif
};

// must be in the same order as zuluscsi_speed_grade_t in ZuluSCSI_settings.h
const char * const speed_grade_strings[] =
{
    "Default",
    "TurboMax",
    "Custom",
    "AudioSPDIF",
    "AudioI2S",
    "A",
    "B",
    "C",
    "WifiRM2",
    "Base203MHz",
    "Base155MHz",
    "Test_0",
    "Test_1",
    "Test_2",
    "Test_3",
    "Test_4",
    "Test_5",
    "Test_6",
    "Test_7",
    "Test_8",
    "Test_9",
    "Base254MHz"
};

// must be in the same order as zuluscsi_wifi_security_t in ZuluSCSI_settings.h
const char * const wifi_security_strings[] =
{
    "WPA2",
    "WPA2AES",
    "WPA3",
    "WPA3WPA2"
};

// must be in the same order as zuluscsi_control_board_display_size_t in ZuluSCSI_settings.h
const char * const control_board_display_size_strings[] =
{
    "128x64",
    "128x32",
    "128x32on64"
};

// must be in the same order as zuluscsi_control_board_interface_t in ZuluSCSI_settings.h
const char * const control_board_interface_strings[] =
{
    "Default",
    "SimpleDisplay"
};

#ifdef PLATFORM_AS400
// must be in the same order as zuluscsi_align_unaligned_t in ZuluSCSI_gap_layout.h
const char * const align_unaligned_strings[] =
{
    "Off",
    "CISC",
    "PPC",
    "Auto"
};
#endif

// Helper function for case-insensitive string compare
static bool strequals(const char *a, const char *b)
{
    return strcasecmp(a, b) == 0;
}

// Verify format conformance to SCSI spec:
// - Empty bytes filled with 0x20 (space)
// - Only values 0x20 to 0x7E
// - Left alignment for vendor/product/revision, right alignment for serial.
static void formatDriveInfoField(char *field, int fieldsize, bool align_right)
{
    if (align_right)
    {
        // Right align and trim spaces on either side
        int dst = fieldsize - 1;
        for (int src = fieldsize - 1; src >= 0; src--)
        {
            char c = field[src];
            if (c < 0x20 || c > 0x7E) c = 0x20;
            if (c != 0x20 || dst != fieldsize - 1)
            {
                field[dst--] = c;
            }
        }
        while (dst >= 0)
        {
            field[dst--] = 0x20;
        }
    }
    else
    {
        // Left align, preserve spaces in case config tries to manually right-align
        int dst = 0;
        for (int src = 0; src < fieldsize; src++)
        {
            char c = field[src];
            if (c < 0x20 || c > 0x7E) c = 0x20;
            field[dst++] = c;
        }
        while (dst < fieldsize)
        {
            field[dst++] = 0x20;
        }
    }
}

const char **ZuluSCSISettings::deviceInitST32430N(uint8_t scsiId)
{
    static const char *st32430n[4] = {"SEAGATE", devicePresetName[DEV_PRESET_ST32430N], PLATFORM_REVISION, ""};
    m_dev[scsiId].deviceType = S2S_CFG_FIXED;
    m_dev[scsiId].sectorSDBegin = 0;
    m_dev[scsiId].sectorSDEnd = 4397055; // 2147MB into bytes and divide 512 - 1
    m_devPreset[scsiId] = DEV_PRESET_ST32430N;
    return st32430n;
}

#ifdef PLATFORM_AS400
void ZuluSCSISettings::deviceInitAS400(uint8_t scsiId)
{
        m_sys.quirks |= S2S_CFG_QUIRKS_AS400;
        m_sys.enableUnitAttention = true;
}
#endif

scsi_device_preset_t ZuluSCSISettings::getDevicePresetFromString(const char *presetName)
{
    for (int i = 0; i < (int)(sizeof(devicePresetName) / sizeof(devicePresetName[0])); i++)
    {
        if (strequals(presetName, devicePresetName[i]))
        {
            return (scsi_device_preset_t)i;
        }
    }
    return DEV_PRESET_UNKNOWN;
}

// Acts just like ini_getbool but logs the setting if enabled is true
static long log_ini_getbool(const char *Section, const char *Key, int DefValue, const char *Filename, bool enabled, void (*custom_message)(const char *Key, int value) = nullptr)
{
    if (enabled)
    {
        if (ini_haskey(Section, Key, Filename))
        {
            int value = ini_getbool(Section, Key, DefValue, Filename);
            if (custom_message)
            {
                custom_message(Key, value);
            }
            else
            {
                logmsg("---- ", Key, " = ", value == 0 ? "No": "Yes");
            }
            return value;
        }
        else
        {
            return DefValue;
        }
    }
    return ini_getbool(Section, Key, DefValue, Filename);
}

// Acts just like ini_getl but logs the setting if enabled is true
static long log_ini_getl(const char *Section, const char *Key, long DefValue, const char *Filename, bool enabled, void (*custom_message)(const char *Key, long value) = nullptr)
{
    if (enabled)
    {
        if (ini_haskey(Section, Key, Filename))
        {
            long value = ini_getl(Section, Key, DefValue, Filename);
            if (custom_message)
            {
                custom_message(Key, value);
            }
            else
            {
                logmsg("---- ", Key, " = ", (int) value);
            }
            return value;
        }
        else
        {
            return DefValue;
        }
    }
    return ini_getl(Section, Key, DefValue, Filename);
}

void log_getl_device_type(const char *Key, long value)
{
    logmsg("---- ", Key, " = ", (int) value, ": ",
          value == 0 ? "Fixed"
        : value == 1 ? "Removable"
        : value == 2 ? "Optical"
        : value == 3 ? "Floppy"
        : value == 4 ? "Mag-optical"
        : value == 5 ? "Tape"
        : value == 6 ? "Network"
        : value == 7 ? "Zip100"
        : value == 10 ? "Jaz"
        : value == 8 ? "AmigaWiFi"
        : value == 9 ? "Audio"
        : "Unknown"
    );
}

void log_getl_8bit_hex(const char *Key, long value)
{
    logmsg("---- ", Key, " = ", (uint8_t) value);
}

void log_getl_8bit_hex_with_negative(const char *Key, long value)
{
    if (value < 0)
    {
        logmsg("---- ", Key, " = ", (int) value);
    }
    else
    {
        logmsg("---- ", Key, " = ", (uint8_t) value);
    }
}

void log_getl_16bit_hex(const char *Key, long value)
{
    logmsg("---- ", Key, " = ", (uint16_t) value);
}

void log_getl_quirks(const char *Key, long value)
{
    if (value == 0)
    {
        logmsg("---- ", Key, " = ", (int) value, ": Standard");
    }
    else
    {
        logmsg("---- ", Key, " = ", (int) value, ": "
            , (value & 0x01) ? " 1-Apple"       : ""
            , (value & 0x02) ? " 2-OMTI "       : ""
            , (value & 0x04) ? " 4-Xebec "      : ""
            , (value & 0x08) ? " 8-VMS "        : ""
            , (value & 0x10) ? " 16-X68000 "    : ""
            , (value & 0x20) ? " 32-EWSD "      : ""
            , (value & 0x40) ? " 64-AS400 "     : ""
        );
    }
}

void log_getl_initiator_img_handling(const char *Key, long value)
{
    logmsg("---- ", Key, " = ", (int) value, ": ",
           value == 0 ? "Skip"
         : value == 1 ? "Increment"
         : value == 2 ? "Overwrite"
         : "invalid"
         );
}

void log_getl_bus_width(const char *Key, long value)
{
        logmsg("---- ", Key, " = ", (int) value, ": ",
           value == 0 ? "8-bit"
         : value == 1 ? "16-bit"
         : "invalid"
         );
}


void log_getl_log_rotate(const char *Key, long value)
{
        logmsg("---- ", Key, " = ", (int) value, ": ",
           value == 0 ? "Log rotation disabled"
         : value == 1 ? "Rotate log to zululog_prev.txt"
         : value == 2 ? "Save all rotations in /zuluscsi_log/"
         : "invalid"
         );
}


// Acts just like ini_gets but logs the setting if enabled is true
static int log_ini_gets(const char *Section, const char *Key, const char *DefValue, char *Buffer, int BufferSize, const char *Filename, bool enabled, void (*custom_message)(const char *Key, char *buffer, int BufferSize) = nullptr)
{
    if (enabled)
    {
        if (ini_haskey(Section, Key, Filename))
        {
            int len = ini_gets(Section, Key, DefValue, Buffer, BufferSize, Filename);
            if (custom_message)
            {
                custom_message(Key, Buffer, BufferSize);
            }
            else
            {
                logmsg("---- ", Key, " = ", Buffer);
            }
            return len;
        }
        else
        {
            strncpy(Buffer, DefValue, BufferSize);
            return std::min<int>(BufferSize, strlen(DefValue));
        }
    }
    return ini_gets(Section, Key, DefValue, Buffer, BufferSize, Filename);
}

void log_gets_password(const char *Key, char *buffer, int BufferSize)
{
    logmsg("---- ", Key, (BufferSize > 1 && buffer && buffer[0] != '\0' ) ? " is set" : " is empty");
}

void ZuluSCSISettings::setDefaultDriveInfo(uint8_t scsiId, const char *presetName, S2S_CFG_TYPE type, bool log_settings)
{
    char section[SCSI_INI_SECTION_SIZE];
    scsiGetIniSection(scsiId, section, sizeof(section));

    scsi_device_settings_t &cfgDev = m_dev[scsiId];
    scsi_device_settings_t &cfgDefault = m_dev[SCSI_SETTINGS_SYS_IDX];

    static const char * const driveinfo_fixed[4]     = DRIVEINFO_FIXED;
    static const char * const driveinfo_removable[4] = DRIVEINFO_REMOVABLE;
    static const char * const driveinfo_optical[4]   = DRIVEINFO_OPTICAL;
    static const char * const driveinfo_floppy[4]    = DRIVEINFO_FLOPPY;
    static const char * const driveinfo_magopt[4]    = DRIVEINFO_MAGOPT;
    static const char * const driveinfo_network[4]   = DRIVEINFO_NETWORK;
    static const char * const driveinfo_tape[4]      = DRIVEINFO_TAPE;
    static const char * const driveinfo_amigawifi[4] = DRIVEINFO_AMIGAWIFI;
    static const char * const driveinfo_audio[4]     = DRIVEINFO_AUDIO;

    static const char * const apl_driveinfo_fixed[4]     = APPLE_DRIVEINFO_FIXED;
    static const char * const apl_driveinfo_removable[4] = APPLE_DRIVEINFO_REMOVABLE;
    static const char * const apl_driveinfo_optical[4]   = APPLE_DRIVEINFO_OPTICAL;
    static const char * const apl_driveinfo_floppy[4]    = APPLE_DRIVEINFO_FLOPPY;
    static const char * const apl_driveinfo_magopt[4]    = APPLE_DRIVEINFO_MAGOPT;
    static const char * const apl_driveinfo_network[4]   = APPLE_DRIVEINFO_NETWORK;
    static const char * const apl_driveinfo_tape[4]      = APPLE_DRIVEINFO_TAPE;

#ifdef PLATFORM_AS400
    static const char * const as400_driveinfo_dgvs09u_fixed[4] = AS400_DRIVEINFO_DGVS09U_FIXED;
    static const char * const as400_driveinfo_optical[4] = AS400_DRIVEINFO_OPTICAL;
#endif

    static const char * const iomega_driveinfo_removeable[4] = IOMEGA_DRIVEINFO_ZIP100;
    static const char * const iomega_driveinfo_jaz1gb[4]     = IOMEGA_DRIVEINFO_JAZ1GB;
    static const char * const iomega_driveinfo_jaz2gb[4]     = IOMEGA_DRIVEINFO_JAZ2GB;
    
    const char * const * driveinfo = NULL;
    scsi_system_settings_t& cfgSys = m_sys;

    m_devPreset[scsiId] = getDevicePresetFromString(presetName);

#ifdef ZULUSCSI_HARDWARE_CONFIG
    if (g_hw_config.is_active() && g_hw_config.device_preset() ==  DEV_PRESET_NONE)
    {
        // empty preset, use default
        m_devPreset[scsiId] = DEV_PRESET_NONE;
    }
    else if (g_hw_config.is_active() && g_hw_config.device_preset() ==  DEV_PRESET_ST32430N)
    {
        m_devPreset[scsiId] = DEV_PRESET_ST32430N;
    }
#endif //ZULUSCSI_HARDWARE_CONFIG

#ifdef PLATFORM_AS400
    if (type == S2S_CFG_FIXED && m_devPreset[scsiId] == DEV_PRESET_NONE)
    {
        switch (m_sysPreset)
        {
            case SYS_PRESET_AS400:
            // For the AS400 preset, we want to set the device preset to the block size 520
                [[fallthrough]];
            case SYS_PRESET_AS400_BS520: [[fallthrough]];
            case SYS_PRESET_AS400_CISC:
                m_devPreset[scsiId] = DEV_PRESET_AS400_CISC;
                break;
            case SYS_PRESET_AS400_BS522: [[fallthrough]];
            case SYS_PRESET_AS400_PPC:
                m_devPreset[scsiId] = DEV_PRESET_AS400_PPC;
                break;
            default:
                break;  
        }
    }
#endif  

    cfgDev.deviceType = type;
    cfgDev.deviceType = log_ini_getl(section, "Type", cfgDev.deviceType, CONFIGFILE, log_settings, &log_getl_device_type);

    switch (m_devPreset[scsiId])
    {
        case DEV_PRESET_NONE:
            // empty preset, use default
            break;
        case DEV_PRESET_ST32430N:
            driveinfo = deviceInitST32430N(scsiId);
            break;
#ifdef PLATFORM_AS400
        case DEV_PRESET_AS400_BS520: [[fallthrough]];
        case DEV_PRESET_AS400_CISC:
            deviceInitAS400(scsiId);
            // blockSize/driveinfo below are disk-shaped defaults (520-byte
            // CISC sectors, the DGVS09U disk identity strings) -- only
            // meaningful for S2S_CFG_FIXED. A tape ID with this same
            // Device= preset gets its own identity from
            // loadAS400TapeDefaults() (custom_vendor_inquiry.cpp) instead;
            // imposing a disk block size on it here would be wrong.
            if (type == S2S_CFG_FIXED)
            {
                cfgDev.blockSize = 520;
                driveinfo = as400_driveinfo_dgvs09u_fixed;
            }
            else
            {
                // driveinfo must never stay NULL here: it's dereferenced
                // unconditionally below (driveinfo[0][0] etc.) regardless of
                // preset -- that fallback only runs when m_devPreset is still
                // DEV_PRESET_NONE, which it no longer is once this case
                // matches. The real tape identity overwrites these strings
                // via loadAS400TapeDefaults(), so the exact fallback content
                // doesn't matter -- it just has to be non-null.
                driveinfo = driveinfo_tape;
            }
            break;
        case DEV_PRESET_AS400_BS522: [[fallthrough]];
        case DEV_PRESET_AS400_PPC:
            deviceInitAS400(scsiId);
            if (type == S2S_CFG_FIXED)
            {
                cfgDev.blockSize = 522;
                driveinfo = as400_driveinfo_dgvs09u_fixed;
            }
            else
            {
                // Same reasoning as the CISC case above: driveinfo must not
                // stay NULL for a tape ID here.
                driveinfo = driveinfo_tape;
            }
            break;
#endif
        default:
            m_devPreset[scsiId] = DEV_PRESET_NONE;
            logmsg("---- Unknown Device preset name ", presetName, ", using default settings");
            break;
    }

    if (m_devPreset[scsiId] == DEV_PRESET_NONE)
    {
        if (cfgSys.quirks == S2S_CFG_QUIRKS_APPLE)
        {
            // Use default drive IDs that are recognized by Apple machines
            switch (cfgDev.deviceType)
            {
                case S2S_CFG_FIXED:         driveinfo = apl_driveinfo_fixed; break;
                case S2S_CFG_REMOVABLE:     driveinfo = apl_driveinfo_removable; break;
                case S2S_CFG_OPTICAL:       driveinfo = apl_driveinfo_optical; break;
                case S2S_CFG_FLOPPY_14MB:   driveinfo = apl_driveinfo_floppy; break;
                case S2S_CFG_MO:            driveinfo = apl_driveinfo_magopt; break;
                case S2S_CFG_NETWORK:       driveinfo = apl_driveinfo_network; break;
                case S2S_CFG_SEQUENTIAL:    driveinfo = apl_driveinfo_tape; break;
                case S2S_CFG_ZIP100:        driveinfo = iomega_driveinfo_removeable; break;
                case S2S_CFG_JAZ:        driveinfo = scsiDiskJazModelFor(scsiId) == 1 ? iomega_driveinfo_jaz1gb : iomega_driveinfo_jaz2gb; break;
                case S2S_CFG_AMIGAWIFI:     driveinfo = driveinfo_amigawifi; break;
                case S2S_CFG_AUDIO:         driveinfo = driveinfo_audio; break;
                default:                    driveinfo = apl_driveinfo_fixed; break;
            }
        }
        else
        {
            // Generic IDs
            switch (cfgDev.deviceType)
            {
                case S2S_CFG_FIXED:         driveinfo = driveinfo_fixed; break;
                case S2S_CFG_REMOVABLE:     driveinfo = driveinfo_removable; break;
                case S2S_CFG_OPTICAL:       driveinfo = driveinfo_optical; break;
                case S2S_CFG_FLOPPY_14MB:   driveinfo = driveinfo_floppy; break;
                case S2S_CFG_MO:            driveinfo = driveinfo_magopt; break;
                case S2S_CFG_NETWORK:       driveinfo = driveinfo_network; break;
                case S2S_CFG_AMIGAWIFI:     driveinfo = driveinfo_amigawifi; break;
                case S2S_CFG_AUDIO:         driveinfo = driveinfo_audio; break;
                case S2S_CFG_SEQUENTIAL:    driveinfo = driveinfo_tape; break;
                case S2S_CFG_ZIP100:        driveinfo = iomega_driveinfo_removeable; break;
                case S2S_CFG_JAZ:        driveinfo = scsiDiskJazModelFor(scsiId) == 1 ? iomega_driveinfo_jaz1gb : iomega_driveinfo_jaz2gb; break;
                default:                    driveinfo = driveinfo_fixed; break;
            }
        }

        #ifdef PLATFORM_AS400
        if ((cfgSys.quirks & S2S_CFG_QUIRKS_AS400) && type == S2S_CFG_OPTICAL)
        {
            driveinfo = as400_driveinfo_optical;
        }
        #endif
    }

    // If the scsi string has not been set system wide use default scsi string
    // and do not set Network scsi strings to system wide ini settings
    if ((!cfgDefault.vendor[0] || type == S2S_CFG_NETWORK) && driveinfo[0][0])
        strncpy(cfgDev.vendor, driveinfo[0], sizeof(cfgDev.vendor));
    if ((!cfgDefault.prodId[0] || type == S2S_CFG_NETWORK) && driveinfo[1][0])
        strncpy(cfgDev.prodId, driveinfo[1], sizeof(cfgDev.prodId));
    if ((!cfgDefault.revision[0] || type == S2S_CFG_NETWORK) && driveinfo[2][0])
        strncpy(cfgDev.revision, driveinfo[2], sizeof(cfgDev.revision));
    if (!cfgDefault.serial[0] && driveinfo[3][0])
        strncpy(cfgDev.serial, driveinfo[3], sizeof(cfgDev.serial));
}

// Read device settings
static void readIniSCSIDeviceSetting(scsi_device_settings_t &cfg, const char *section, bool log_settings = false)
{
    char tmp[32];
     log_ini_gets(section, "Vendor", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    if (tmp[0])
    {
        memset(cfg.vendor, 0, sizeof(cfg.vendor));
        strncpy(cfg.vendor, tmp, sizeof(cfg.vendor));
    }
    memset(tmp, 0, sizeof(tmp));

     log_ini_gets(section, "Product", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    if (tmp[0])
    {
        memset(cfg.prodId, 0, sizeof(cfg.prodId));
        strncpy(cfg.prodId, tmp, sizeof(cfg.prodId));

    }
    memset(tmp, 0, sizeof(tmp));

     log_ini_gets(section, "Version", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    if (tmp[0])
    {
        memset(cfg.revision, 0, sizeof(cfg.revision));
        strncpy(cfg.revision, tmp, sizeof(cfg.revision));
    }
    memset(tmp, 0, sizeof(tmp));

     log_ini_gets(section, "Serial", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    if (tmp[0])
    {
        memset(cfg.serial, 0, sizeof(cfg.serial));
        strncpy(cfg.serial, tmp, sizeof(cfg.serial));
    }

    cfg.deviceTypeModifier = log_ini_getl(section, "TypeModifier", cfg.deviceTypeModifier, CONFIGFILE, log_settings);
    cfg.sectorsPerTrack =  log_ini_getl(section, "SectorsPerTrack", cfg.sectorsPerTrack, CONFIGFILE, log_settings);
    cfg.headsPerCylinder =  log_ini_getl(section, "HeadsPerCylinder", cfg.headsPerCylinder, CONFIGFILE, log_settings);
    cfg.prefetchBytes =  log_ini_getl(section, "PrefetchBytes", cfg.prefetchBytes, CONFIGFILE, log_settings);
    cfg.ejectButton =  log_ini_getl(section, "EjectButton", cfg.ejectButton, CONFIGFILE, log_settings);
    cfg.ejectBlinkTimes =  log_ini_getl(section, "EjectBlinkTimes", cfg.ejectBlinkTimes, CONFIGFILE, log_settings);
    cfg.ejectBlinkPeriod =  log_ini_getl(section, "EjectBlinkPeriod", cfg.ejectBlinkPeriod, CONFIGFILE, log_settings);
    cfg.ejectFixedDiskEnable =  log_ini_getl(section, "EnableEjectFixedDisk", cfg.ejectFixedDiskEnable, CONFIGFILE, log_settings);
    cfg.ejectFixedDiskReadOnly =  log_ini_getl(section, "EjectFixedDiskReadOnly", cfg.ejectFixedDiskReadOnly, CONFIGFILE, log_settings);
    cfg.ejectFixedDiskDelay =  log_ini_getl(section, "EjectFixedDiskDelay", cfg.ejectFixedDiskDelay, CONFIGFILE, log_settings);

    cfg.vol =  log_ini_getl(section, "CDAVolume", cfg.vol, CONFIGFILE, log_settings) & 0xFF;

    cfg.nameFromImage =  log_ini_getbool(section, "NameFromImage", cfg.nameFromImage, CONFIGFILE, log_settings);
    cfg.rightAlignStrings =  log_ini_getbool(section, "RightAlignStrings", cfg.rightAlignStrings , CONFIGFILE, log_settings);
    // ReinsertDisable and ManualMediaLoad are read first: they change the defaults of the
    // reinsert settings below, which can then still be enabled explicitly
    // (except under ManualMediaLoad, which is enforced after all settings are read).
    cfg.reinsertDisable = log_ini_getbool(section, "ReinsertDisable", cfg.reinsertDisable, CONFIGFILE, log_settings);
    cfg.manualMediaLoad = log_ini_getbool(section, "ManualMediaLoad", cfg.manualMediaLoad, CONFIGFILE, log_settings);
    if (cfg.manualMediaLoad)
    {
        cfg.reinsertDisable = true;
        cfg.autoAdvanceImage = false;
    }
    if (cfg.reinsertDisable)
    {
        cfg.reinsertOnInquiry = false;
        cfg.reinsertAfterEject = false;
    }
    cfg.reinsertOnInquiry =  log_ini_getbool(section, "ReinsertCDOnInquiry", cfg.reinsertOnInquiry, CONFIGFILE, log_settings);
    cfg.reinsertAfterEject =  log_ini_getbool(section, "ReinsertAfterEject", cfg.reinsertAfterEject, CONFIGFILE, log_settings);
    cfg.autoAdvanceImage = log_ini_getbool(section, "AutoAdvanceImage", cfg.autoAdvanceImage, CONFIGFILE, log_settings);
    cfg.reinsertImmediately =  log_ini_getbool(section, "ReinsertImmediately", cfg.reinsertImmediately, CONFIGFILE, log_settings);
    cfg.ejectOnStop =  log_ini_getbool(section, "EjectOnStop", cfg.ejectOnStop, CONFIGFILE, log_settings);
    cfg.tapeImageLoop = log_ini_getbool(section, "TapeImageLoop", cfg.tapeImageLoop, CONFIGFILE, log_settings);
    cfg.activityLed = log_ini_getl(section, "ActivityLED", cfg.activityLed, CONFIGFILE, log_settings);
    cfg.keepCurrentImageOnBusReset =  log_ini_getbool(section, "KeepCurrentImageOnBusReset", cfg.keepCurrentImageOnBusReset, CONFIGFILE, log_settings);
    cfg.disableMacSanityCheck =  log_ini_getbool(section, "DisableMacSanityCheck", cfg.disableMacSanityCheck, CONFIGFILE, log_settings);

    if (cfg.manualMediaLoad && (cfg.reinsertOnInquiry || cfg.reinsertAfterEject || cfg.autoAdvanceImage))
    {
        logmsg("---- ManualMediaLoad is set in [", section, "]: ignoring ReinsertCDOnInquiry, ReinsertAfterEject and AutoAdvanceImage");
        cfg.reinsertOnInquiry = false;
        cfg.reinsertAfterEject = false;
        cfg.autoAdvanceImage = false;
    }

    cfg.sectorSDBegin =  log_ini_getl(section, "SectorSDBegin", cfg.sectorSDBegin, CONFIGFILE, log_settings);
    cfg.sectorSDEnd =  log_ini_getl(section, "SectorSDEnd", cfg.sectorSDEnd, CONFIGFILE, log_settings);

    cfg.vendorExtensions =  log_ini_getl(section, "VendorExtensions", cfg.vendorExtensions, CONFIGFILE, log_settings);

    cfg.blockSize = log_ini_getl(section, "BlockSize", cfg.blockSize, CONFIGFILE, log_settings);
    cfg.mediumType = log_ini_getl(section, "MediumType", cfg.mediumType, CONFIGFILE, log_settings, &log_getl_8bit_hex_with_negative);
    cfg.tapeLengthMB = log_ini_getl(section, "TapeLengthMB", cfg.tapeLengthMB, CONFIGFILE, log_settings);
    cfg.tapeDensity = log_ini_getl(section, "TapeDensity", cfg.tapeDensity, CONFIGFILE, log_settings, &log_getl_8bit_hex);
    cfg.tapeBufferedMode = log_ini_getl(section, "TapeBufferedMode", cfg.tapeBufferedMode, CONFIGFILE, log_settings, &log_getl_8bit_hex);

    // E11 and SIMH .tap images have the same record headers/trailers, but
    // only SIMH pads odd-length data records. Choose explicitly per target;
    // never infer framing from the .tap extension or silently alter media.
    if (ini_haskey(section, "TapeImageFormat", CONFIGFILE))
    {
        log_ini_gets(section, "TapeImageFormat", "SIMH", tmp, sizeof(tmp), CONFIGFILE, log_settings);
        if (strcasecmp(tmp, "E11") == 0)
            cfg.tapeImageFormat = 1;
        else if (strcasecmp(tmp, "SIMH") == 0)
            cfg.tapeImageFormat = 0;
        else
            logmsg("---- WARNING: unknown TapeImageFormat '", tmp, "' in [", section,
                   "]; use SIMH or E11 (keeping current setting)");
    }

#ifdef PLATFORM_AS400
    // An explicit TDC3600 opt-in does not change other AS400_CISC tape IDs.
    if (ini_haskey(section, "AS400_TapeModel", CONFIGFILE))
    {
        log_ini_gets(section, "AS400_TapeModel", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
        if (strcasecmp(tmp, "TDC3600") == 0)
            cfg.as400TapeModel = 1;
        else if (strcasecmp(tmp, "IBM4100") == 0)
            cfg.as400TapeModel = 0;
        else
            logmsg("---- WARNING: unknown AS400_TapeModel '", tmp,
                   "'; expected IBM4100 or TDC3600 (using existing setting)");
    }
    log_ini_gets(section, "AlignUnalignedAccesses", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    if (tmp[0])
    {
        cfg.alignUnalignedAccesses = ZuluSCSISettings::stringToAlignUnalignedAccesses(tmp);
    }
#endif

#if ENABLE_COW
    cfg.cowBitmapSize =  log_ini_getl(section, "CowBitmapSize", cfg.cowBitmapSize, CONFIGFILE, log_settings);
    cfg.cowButton =  log_ini_getl(section, "CowButton", cfg.cowButton, CONFIGFILE, log_settings);
    cfg.cowButtonInvert =  log_ini_getl(section, "CowButtonInvert", cfg.cowButtonInvert, CONFIGFILE, log_settings);
#endif

}

scsi_system_settings_t *ZuluSCSISettings::initSystem(const char *presetName, bool disable_logging)
{
    scsi_system_settings_t &cfgSys = m_sys;
    scsi_device_settings_t &cfgDev = m_dev[SCSI_SETTINGS_SYS_IDX];
    // This is a hack to figure out if apple quirks is on via a dip switch
    S2S_TargetCfg img;
    bool log_settings = false;
    if (!disable_logging)
    {
        log_settings = ini_getbool("SCSI", "LogIniSettings", true, CONFIGFILE);
        if (log_settings)
        {
            logmsg("-- [SCSI] settings in ", CONFIGFILE, ":");
            if (presetName && presetName[0])
            {
                logmsg("---- System = ", presetName);
            }
        }
    }

    img.quirks = S2S_CFG_QUIRKS_NONE;
    #ifdef PLATFORM_CONFIG_HOOK
            PLATFORM_CONFIG_HOOK(&img);
    #endif

    // Default settings for host compatibility 
    cfgSys.quirks = img.quirks;
    cfgSys.selectionDelay = 255;
    cfgSys.maxSyncSpeed = PLATFORM_DEFAULT_SCSI_SPEED_SETTING;
    cfgSys.initPreDelay = 0;
    cfgSys.initPostDelay = 0;
    cfgSys.phyMode = 0;

    cfgSys.enableUnitAttention = false;
    cfgSys.enableSCSI2 = true;
    cfgSys.enableSelLatch = false;
    cfgSys.mapLunsToIDs = false;
    cfgSys.enableParity = true;
    cfgSys.controlBoardDisable = false;
    cfgSys.controlBoardCache = false;
    cfgSys.controlBoardReverseRotary = false;
    cfgSys.controlBoardFlipDisplay = false;
    cfgSys.controlBoardDimDisplay = false;
    cfgSys.controlBoardScreenSaverTimeSec = 300; // 5 mins
    cfgSys.controlBoardScreenSaverStyle = 1; // Blank screen. No load.
    cfgSys.controlBoardDisplaySize = CONTROL_BOARD_DISPLAY_128X64;
    cfgSys.controlBoardTextScrollRate = 3;
    cfgSys.controlBoardInterface = CONTROL_BOARD_INTERFACE_DEFAULT;
    cfgSys.controlBoardCacheAlphabetical = true;
    cfgSys.controlBoardEEPROMProgramming = false;
    cfgSys.controlBoardDisplaySizeSet = false;
    cfgSys.controlBoardFlipDisplaySet = false;
    cfgSys.useFATAllocSize = false;
#ifdef ZULUSCSI_MCU_RP20XX
    cfgSys.enableCDAudio = false;
#else
    cfgSys.enableCDAudio = true;
#endif
    cfgSys.maxVolume = 100;
    cfgSys.enableUSBMassStorage = false;
    cfgSys.usbMassStorageWaitPeriod = 1000;
    cfgSys.usbMassStoragePresentImages = false;
    cfgSys.invertStatusLed = false;

    cfgSys.speedGrade = zuluscsi_speed_grade_t::SPEED_GRADE_DEFAULT;

#ifdef PLATFORM_MAX_BUS_WIDTH
    cfgSys.maxBusWidth = PLATFORM_MAX_BUS_WIDTH;
#else
    cfgSys.maxBusWidth = 0;
#endif

    cfgSys.logRotate = 1;

    cfgSys.initiatorParity = true;

    cfgSys.wifi_keep_alive_s = WIFI_KEEPALIVE_INTERVAL;

    cfgSys.dumpCachedSettings = false;

    cfgSys.printProfiles = false;

#ifdef ENABLE_COW
    cfgSys.cowBufferSize = DEFAULT_COW_BUFFER_SIZE;
#endif

    cfgSys.legacySerialNumber = false;

// setting set for all or specific devices
    cfgDev.deviceType = S2S_CFG_NOT_SET;
    cfgDev.deviceTypeModifier = 0;
    cfgDev.sectorsPerTrack = 0;
    cfgDev.headsPerCylinder = 0;
    cfgDev.prefetchBytes = PREFETCH_BUFFER_SIZE;
    cfgDev.ejectButton = 0;
    cfgDev.ejectBlinkTimes = 20;
    cfgDev.ejectBlinkPeriod = 50;
    cfgDev.ejectFixedDiskEnable = false;
    cfgDev.ejectFixedDiskDelay = 0;
    cfgDev.ejectFixedDiskReadOnly = false;
    cfgDev.vol = DEFAULT_VOLUME_LEVEL;
    
    cfgDev.nameFromImage = false;
    cfgDev.rightAlignStrings = false;
    cfgDev.reinsertOnInquiry = true;
    cfgDev.reinsertAfterEject = true;
    cfgDev.reinsertImmediately = false;
    cfgDev.ejectOnStop = false;
    cfgDev.keepCurrentImageOnBusReset = false;
    cfgDev.disableMacSanityCheck = false;

    cfgDev.sectorSDBegin = 0;
    cfgDev.sectorSDEnd = 0;

    cfgDev.vendorExtensions = 0;

    cfgDev.blockSize = 0;

#if ENABLE_COW
    cfgDev.cowBitmapSize = DEFAULT_COW_BUFFER_SIZE;
    cfgDev.cowButton = 0;
    cfgDev.cowButtonInvert = false;
#endif

    cfgDev.mediumType = -1;
    cfgDev.tapeLengthMB = 0; // Default tape length in MB is unlimited
    cfgDev.tapeDensity = 0x10; // Default density: QIC-150
    cfgDev.tapeBufferedMode = 0x00; // Write Good status only after all data has been written to tape
    cfgDev.tapeImageFormat = 0; // Default: conventional SIMH .tap (even-length padding)
    cfgDev.tapeImageLoop = true; // Default: preserve legacy IMG wraparound
    cfgDev.as400TapeModel = 0; // Default AS400_CISC tape: IBM 4100
    cfgDev.activityLed = -1; // Default: activity LED off for network devices only
    cfgDev.reinsertDisable = false;
    cfgDev.autoAdvanceImage = true; // Default: eject switches to the next image
    cfgDev.manualMediaLoad = false;


    // System-specific defaults

    if (strequals(systemPresetName[SYS_PRESET_NONE], presetName))
    {
        // Preset name is empty, use default configuration
        m_sysPreset = SYS_PRESET_NONE;
    }
    else if (strequals(systemPresetName[SYS_PRESET_MAC], presetName))
    {
        m_sysPreset = SYS_PRESET_MAC;
        cfgSys.quirks = S2S_CFG_QUIRKS_APPLE;
    }
    else if (strequals(systemPresetName[SYS_PRESET_MACPLUS], presetName))
    {
        m_sysPreset = SYS_PRESET_MACPLUS;
        cfgSys.quirks = S2S_CFG_QUIRKS_APPLE;
        cfgSys.enableSelLatch = true;
        cfgSys.enableSCSI2 = false;
        cfgSys.selectionDelay = 0;
    }
    else if (strequals(systemPresetName[SYS_PRESET_MPC3000], presetName))
    {
        m_sysPreset = SYS_PRESET_MPC3000;
        cfgSys.initPreDelay = 700;
    }
    else if (strequals(systemPresetName[SYS_PRESET_MEGASTE], presetName))
    {
        m_sysPreset = SYS_PRESET_MEGASTE;
        cfgSys.quirks = S2S_CFG_QUIRKS_NONE;
        cfgSys.mapLunsToIDs = true;
        cfgSys.enableParity = false;
    }
    else if (strequals(systemPresetName[SYS_PRESET_X68000], presetName)
            || strequals(systemPresetName[SYS_PRESET_X68000_SCSI], presetName))
    {
        m_sysPreset = SYS_PRESET_X68000_SCSI;
        cfgSys.selectionDelay = 0;
        cfgSys.quirks = S2S_CFG_QUIRKS_X68000;
        cfgSys.enableSCSI2 = false;
        cfgSys.maxSyncSpeed = 5;
    }

    else if (strequals(systemPresetName[SYS_PRESET_X68000_SASI], presetName))
    {
        m_sysPreset = SYS_PRESET_X68000_SASI;
        cfgSys.selectionDelay = 0;
        cfgSys.quirks = S2S_CFG_QUIRKS_X68000;
        cfgSys.enableSCSI2 = false;
        cfgSys.enableParity = false;
        cfgSys.maxSyncSpeed = 5;
    }
    else if (strequals(systemPresetName[SYS_PRESET_PC_9801_55], presetName))
    {
        m_sysPreset = SYS_PRESET_PC_9801_55;
        cfgSys.quirks = S2S_CFG_QUIRKS_PC98_55;
        cfgSys.enableSCSI2 = false;
        cfgDev.sectorsPerTrack = 25;
        cfgDev.headsPerCylinder = 8;
    }
    else if (strequals(systemPresetName[SYS_PRESET_DOS], presetName))
    {
        m_sysPreset = SYS_PRESET_DOS;
        cfgSys.enableUnitAttention = true;
        cfgDev.reinsertImmediately = true;
        cfgDev.keepCurrentImageOnBusReset = true;
    }
    else if (strequals(systemPresetName[SYS_PRESET_NeXT], presetName))
    {
        m_sysPreset = SYS_PRESET_NeXT;
        cfgDev.sectorsPerTrack = 139;
        cfgDev.headsPerCylinder= 4;
    }
#ifdef PLATFORM_AS400
    else if (strequals(systemPresetName[SYS_PRESET_AS400], presetName))
    {
        deviceInitAS400(SCSI_SETTINGS_SYS_IDX);
        m_sysPreset = SYS_PRESET_AS400;
    }
    else if (strequals(systemPresetName[SYS_PRESET_AS400_BS520], presetName)
            || strequals(systemPresetName[SYS_PRESET_AS400_CISC], presetName))
    {
        deviceInitAS400(SCSI_SETTINGS_SYS_IDX);
        m_sysPreset = SYS_PRESET_AS400_CISC;
    }
    else if (strequals(systemPresetName[SYS_PRESET_AS400_BS522], presetName)
            || strequals(systemPresetName[SYS_PRESET_AS400_PPC], presetName))
    {

        deviceInitAS400(SCSI_SETTINGS_SYS_IDX);
        m_sysPreset = SYS_PRESET_AS400_PPC;
    }
#endif 
    else
    {
        m_sysPreset = SYS_PRESET_NONE;
        logmsg("Unknown System preset name ", presetName, ", using default settings");
    }

    // Clear SCSI device strings
    memset(cfgDev.vendor, 0, sizeof(cfgDev.vendor));
    memset(cfgDev.prodId, 0, sizeof(cfgDev.prodId));
    memset(cfgDev.revision, 0, sizeof(cfgDev.revision));
    memset(cfgDev.serial, 0, sizeof(cfgDev.serial));

    if (m_sysPreset == SYS_PRESET_PC_9801_55)
    {
        // The controller requires that Vendor starts with "NEC"; the
        // remaining characters are ignored by the host
        strncpy(cfgDev.vendor, "NECSCSI", sizeof(cfgDev.vendor));
    }


    
    // Read default setting overrides from ini file for each SCSI device
    readIniSCSIDeviceSetting(cfgDev, "SCSI", log_settings);

    // Read settings from ini file that apply to all SCSI device
    cfgSys.quirks = log_ini_getl("SCSI", "Quirks", cfgSys.quirks, CONFIGFILE, log_settings, log_getl_quirks);
    cfgSys.selectionDelay = log_ini_getl("SCSI", "SelectionDelay", cfgSys.selectionDelay, CONFIGFILE, log_settings);
    cfgSys.maxSyncSpeed = log_ini_getl("SCSI", "MaxSyncSpeed", cfgSys.maxSyncSpeed, CONFIGFILE, log_settings);
    cfgSys.initPreDelay = log_ini_getl("SCSI", "InitPreDelay", cfgSys.initPreDelay, CONFIGFILE, log_settings);
    cfgSys.initPostDelay = log_ini_getl("SCSI", "InitPostDelay", cfgSys.initPostDelay, CONFIGFILE, log_settings);
    cfgSys.phyMode = log_ini_getl("SCSI", "PhyMode", cfgSys.phyMode, CONFIGFILE, log_settings);

    cfgSys.enableUnitAttention = log_ini_getbool("SCSI", "EnableUnitAttention", cfgSys.enableUnitAttention, CONFIGFILE, log_settings);
    cfgSys.enableSCSI2 = log_ini_getbool("SCSI", "EnableSCSI2", cfgSys.enableSCSI2, CONFIGFILE, log_settings);
    cfgSys.enableSelLatch = log_ini_getbool("SCSI", "EnableSelLatch", cfgSys.enableSelLatch, CONFIGFILE, log_settings);
    cfgSys.mapLunsToIDs = log_ini_getbool("SCSI", "MapLunsToIDs", cfgSys.mapLunsToIDs, CONFIGFILE, log_settings);
    cfgSys.enableParity =  log_ini_getbool("SCSI", "EnableParity", cfgSys.enableParity, CONFIGFILE, log_settings);
    cfgSys.controlBoardDisable =  log_ini_getbool("SCSI", "ControlBoardDisable", cfgSys.controlBoardDisable, CONFIGFILE, log_settings);
    cfgSys.controlBoardCache =  log_ini_getbool("SCSI", "ControlBoardCache", cfgSys.controlBoardCache, CONFIGFILE, log_settings);
    cfgSys.controlBoardCacheAlphabetical = log_ini_getbool("SCSI", "ControlBoardCacheAlphabetical", cfgSys.controlBoardCacheAlphabetical, CONFIGFILE, log_settings);
    cfgSys.controlBoardEEPROMProgramming = log_ini_getbool("SCSI", "ControlBoardEEPROMProgramming", cfgSys.controlBoardEEPROMProgramming, CONFIGFILE, log_settings);
    cfgSys.controlBoardReverseRotary =  log_ini_getbool("SCSI", "ControlBoardReverseRotary", cfgSys.controlBoardReverseRotary, CONFIGFILE, log_settings);
    cfgSys.controlBoardFlipDisplay =  log_ini_getbool("SCSI", "ControlBoardFlipDisplay", cfgSys.controlBoardFlipDisplay, CONFIGFILE, log_settings);
    if (ini_haskey("SCSI", "ControlBoardFlipDisplay", CONFIGFILE))
    {
        cfgSys.controlBoardFlipDisplaySet = true;
    }
    cfgSys.controlBoardDimDisplay =  log_ini_getbool("SCSI", "ControlBoardDimDisplay", cfgSys.controlBoardDimDisplay, CONFIGFILE, log_settings);
    cfgSys.controlBoardScreenSaverTimeSec =  log_ini_getl("SCSI", "ControlBoardScreenSaverTimeSec", cfgSys.controlBoardScreenSaverTimeSec, CONFIGFILE, log_settings);
    cfgSys.controlBoardScreenSaverStyle =  log_ini_getl("SCSI", "ControlBoardScreenSaverStyle", cfgSys.controlBoardScreenSaverStyle, CONFIGFILE, log_settings);

    char displaySize[16];
    log_ini_gets("SCSI", "ControlBoardDisplaySize", "", displaySize, sizeof(displaySize), CONFIGFILE, log_settings);
    if (displaySize[0] != '\0')
    {
        cfgSys.controlBoardDisplaySize = stringToControlBoardDisplaySize(displaySize);
        cfgSys.controlBoardDisplaySizeSet = true;
    }

    // 0 doesn't scroll, a negative rate bounces back and forth instead of looping round
    long textScrollRate = log_ini_getl("SCSI", "ControlBoardTextScrollRate", cfgSys.controlBoardTextScrollRate, CONFIGFILE, log_settings);
    if (textScrollRate < -10)
    {
        textScrollRate = -10;
    }
    else if (textScrollRate > 10)
    {
        textScrollRate = 10;
    }
    cfgSys.controlBoardTextScrollRate = textScrollRate;

    char controlBoardInterface[16];
    log_ini_gets("SCSI", "ControlBoardInterface", "", controlBoardInterface, sizeof(controlBoardInterface), CONFIGFILE, log_settings);
    if (controlBoardInterface[0] != '\0')
    {
        cfgSys.controlBoardInterface = stringToControlBoardInterface(controlBoardInterface);
    }

    // The simple display has no screen saver unless ControlBoardScreenSaverTimeSec asks for one
    if (cfgSys.controlBoardInterface == CONTROL_BOARD_INTERFACE_SIMPLE_DISPLAY
        && !ini_haskey("SCSI", "ControlBoardScreenSaverTimeSec", CONFIGFILE))
    {
        cfgSys.controlBoardScreenSaverTimeSec = 0;
    }

    cfgSys.useFATAllocSize = log_ini_getbool("SCSI", "UseFATAllocSize", cfgSys.useFATAllocSize, CONFIGFILE, log_settings);
    cfgSys.enableCDAudio = log_ini_getbool("SCSI", "EnableCDAudio", cfgSys.enableCDAudio, CONFIGFILE, log_settings);
    cfgSys.maxVolume =  log_ini_getl("SCSI", "MaxVolume", cfgSys.maxVolume, CONFIGFILE, log_settings);

    cfgSys.enableUSBMassStorage = log_ini_getbool("SCSI", "EnableUSBMassStorage", cfgSys.enableUSBMassStorage, CONFIGFILE, log_settings);
    cfgSys.usbMassStorageWaitPeriod = log_ini_getl("SCSI", "USBMassStorageWaitPeriod", cfgSys.usbMassStorageWaitPeriod, CONFIGFILE, log_settings);
    cfgSys.usbMassStoragePresentImages = log_ini_getbool("SCSI", "USBMassStoragePresentImages", cfgSys.usbMassStoragePresentImages, CONFIGFILE, log_settings);

    cfgSys.invertStatusLed = log_ini_getbool("SCSI", "InvertStatusLED", cfgSys.invertStatusLed, CONFIGFILE, log_settings);

    char tmp[64];
    log_ini_gets("SCSI", "SpeedGrade", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    if (tmp[0] != '\0')
    {
        if (platform_reclock_supported())
        {
            cfgSys.speedGrade = stringToSpeedGrade(tmp, sizeof(tmp));
        }
        else
        {
            logmsg("Speed grade setting ignored, reclocking the MCU is not supported by this device");
        }
    }

    cfgSys.maxBusWidth = log_ini_getl("SCSI", "MaxBusWidth", cfgSys.maxBusWidth, CONFIGFILE, log_settings, log_getl_bus_width);
    cfgSys.logRotate = log_ini_getl("SCSI", "LogRotate", cfgSys.logRotate, CONFIGFILE, log_settings, log_getl_log_rotate);
    
    cfgSys.wifi_keep_alive_s = log_ini_getl("SCSI", "WiFiKeepAliveSecs", cfgSys.wifi_keep_alive_s, CONFIGFILE, log_settings);

    cfgSys.initiatorParity = log_ini_getbool("SCSI", "InitiatorParity", cfgSys.initiatorParity, CONFIGFILE, log_settings);

    cfgSys.dumpCachedSettings = log_ini_getbool("SCSI", "DumpCachedSettings", cfgSys.dumpCachedSettings, CONFIGFILE, log_settings);

    cfgSys.legacySerialNumber = log_ini_getbool("SCSI", "LegacySerialNumber", cfgSys.legacySerialNumber, CONFIGFILE, log_settings);

    // No need to log this setting - it will print info when true
    cfgSys.printProfiles = ini_getbool("SCSI", "PrintProfiles", cfgSys.printProfiles, CONFIGFILE);

#if ENABLE_COW
    cfgSys.cowBufferSize = log_ini_getl("SCSI", "CowBufferSize", cfgSys.cowBufferSize, CONFIGFILE, log_settings);
#endif

// Setting not stored m_sys or m_dev but should be printed out
    log_ini_getbool("SCSI", "Debug", 0, CONFIGFILE, log_settings);
    log_ini_getbool("SCSI", "LogToSDCard", 1, CONFIGFILE, log_settings);

    int8_t dbgLogScsiId = log_ini_getl("SCSI", "DebugLogSCSIID", -1, CONFIGFILE, log_settings);
    if (dbgLogScsiId >= 0 && dbgLogScsiId < S2S_MAX_TARGETS)
    {
        g_scsi_log_mask = 1 << dbgLogScsiId;
    }
    else if (dbgLogScsiId != -1)
    {
        logmsg("---- DebugLogSCSIID value ", dbgLogScsiId, " is invalid, must be between 0 and ", PLATFORM_MAX_BUS_WIDTH - 1);
        dbgLogScsiId = -1;
    }

#if PLATFORM_MAX_BUS_WIDTH == 1
    log_ini_getl("SCSI", "DebugLogMask", ZULUSCSI_DEFAULT_LOG_MASK, CONFIGFILE, log_settings, &log_getl_16bit_hex);
#else
    log_ini_getl("SCSI", "DebugLogMask", ZULUSCSI_DEFAULT_LOG_MASK, CONFIGFILE, log_settings, &log_getl_8bit_hex);
#endif
    log_ini_getbool("SCSI", "DebugIgnoreBusyFree", 0, CONFIGFILE, log_settings);
    log_ini_getbool("SCSI", "DisableStatusLED", false, CONFIGFILE, log_settings);
    log_ini_getbool("SCSI", "SdTrim", false, CONFIGFILE, log_settings);
    log_ini_getbool("SCSI", "SdScrub", false, CONFIGFILE, log_settings);
    log_ini_getl("SCSI", "SdScrubPauseHours", 24, CONFIGFILE, log_settings);

    log_ini_getl("SCSI", "InitiatorImageHandling", 0, CONFIGFILE, log_settings, &log_getl_initiator_img_handling);
    log_ini_getl("SCSI", "InitiatorID", 7, CONFIGFILE, log_settings);
    log_ini_getl("SCSI", "InitiatorMaxRetry", 5, CONFIGFILE, log_settings);
    log_ini_getbool("SCSI", "InitiatorMSC", false, CONFIGFILE, log_settings);
    log_ini_getl("SCSI", "InitiatorMSCInitDelay", 0, CONFIGFILE, log_settings);
    log_ini_getl("SCSI", "InitiatorBusWidth", PLATFORM_MAX_BUS_WIDTH, CONFIGFILE, log_settings, &log_getl_bus_width);
    log_ini_getl("SCSI", "InitiatorMaxSyncSpeed", 10, CONFIGFILE, log_settings);
    log_ini_getbool("SCSI", "InitiatorUseRead10", false, CONFIGFILE, log_settings);

    log_ini_gets("SCSI", "WiFiMACAddress", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    log_ini_gets("SCSI", "WiFiSSID", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);
    log_ini_gets("SCSI", "WiFiPassword", "", tmp, sizeof(tmp), CONFIGFILE, log_settings, &log_gets_password);
    log_ini_gets("SCSI", "WiFiSecurity", "", tmp, sizeof(tmp), CONFIGFILE, log_settings);

    log_ini_getbool("SCSI", "DisableROMDrive", 0, CONFIGFILE, log_settings);
    log_ini_getl("SCSI", "ROMDriveSCSIID", -1, CONFIGFILE, log_settings);



    if (dbgLogScsiId == -1)
    {
        g_scsi_log_mask = ini_getl("SCSI", "DebugLogMask", ZULUSCSI_DEFAULT_LOG_MASK, CONFIGFILE) & ZULUSCSI_DEFAULT_LOG_MASK;
        if (!disable_logging && g_log_debug && g_scsi_log_mask == 0)
        {
#if PLATFORM_MAX_BUS_WIDTH == 1
            logmsg("---- DebugLogMask set to ", (uint16_t) 0x0000, ", this will silence all debug messages when a SCSI ID has been selected");
#else
            logmsg("---- DebugLogMask set to ", (uint8_t) 0x00, ", this will silence all debug messages when a SCSI ID has been selected");
#endif
        }
        else if (!disable_logging && g_scsi_log_mask != ZULUSCSI_DEFAULT_LOG_MASK)
        {
#if PLATFORM_MAX_BUS_WIDTH == 1
            logmsg("---- DebugLogMask set to ", (uint16_t) g_scsi_log_mask, " only SCSI ID's matching the bit mask will be logged");
#else
            logmsg("---- DebugLogMask set to ", (uint8_t) g_scsi_log_mask, " only SCSI ID's matching the bit mask will be logged");
#endif
        }
    }

    g_log_ignore_busy_free = ini_getbool("SCSI", "DebugIgnoreBusyFree", 0, CONFIGFILE);
    if (!disable_logging && g_log_debug && g_log_ignore_busy_free)
    {
        logmsg("---- DebugIgnoreBusyFree enabled, BUS_FREE/BUS_BUSY messages suppressed");
    }

    return &cfgSys;
}

scsi_device_settings_t* ZuluSCSISettings::initDevice(uint8_t scsiId, S2S_CFG_TYPE type, bool disable_logging)
{
    scsi_device_settings_t& cfg = m_dev[scsiId];
    char presetName[32] = {};
    char section[SCSI_INI_SECTION_SIZE];
    scsiGetIniSection(scsiId, section, sizeof(section));
    bool log_settings = false; 

#ifdef ZULUSCSI_HARDWARE_CONFIG
    const char *hwDevicePresetName = g_scsi_settings.getDevicePresetName(scsiId);
    if (g_hw_config.is_active())
    {
        if (strlen(hwDevicePresetName) < sizeof(presetName))
        {
            strncpy(presetName, hwDevicePresetName, sizeof(presetName) - 1);
        }
    }
    else
#endif
    {
        int32_t partition = ini_getl(section, "Partition", 0, CONFIGFILE);

        // This is a hack to log ini settings for when partition is set
        // as logging the settings is disabled when the setting are applied without an image
        // on the SD card
        if (!disable_logging || partition > 0)
        {
            log_settings = ini_getbool("SCSI", "LogIniSettings", true, CONFIGFILE);
            if (log_settings)
            {
                logmsg("-- [", section,"] settings in ", CONFIGFILE,":");
                // Log device settings not saved in the setting struct but used else where
                log_ini_getl(section, "Partition", 0, CONFIGFILE, log_settings);
            }
        }
        log_ini_gets(section, "Device", "", presetName, sizeof(presetName), CONFIGFILE, log_settings);
    }


    // Write default configuration from system setting initialization
    memcpy(&cfg, &m_dev[SCSI_SETTINGS_SYS_IDX], sizeof(cfg));
    setDefaultDriveInfo(scsiId, presetName, type, log_settings);
    readIniSCSIDeviceSetting(cfg, section, log_settings);

    if (cfg.serial[0] == '\0')
    {
        // Use SD card serial number
        cid_t sd_cid;
        uint32_t sd_sn = 0;
        if (SD.card()->readCID(&sd_cid))
        {
            sd_sn = sd_cid.psn();
        }

        // Default: "v<FW_VER_NUM> <SD card serial in hex>", e.g. "v2026.12.03 1A2B3C4D".
        // LegacySerialNumber = 1: only the SD card serial, e.g. "1A2B3C4D".
        // AS/400 systems always use the SD card serial only, as they identify
        // disks by serial number and it must not change with a firmware update.
        // Both are right aligned below.
        char sn[sizeof(cfg.serial) + 1];
        if (m_sys.legacySerialNumber || (m_sys.quirks & S2S_CFG_QUIRKS_AS400))
        {
            snprintf(sn, sizeof(sn), "%08" PRIX32, sd_sn);
        }
        else
        {
            snprintf(sn, sizeof(sn), "v" FW_VER_NUM " %08" PRIX32, sd_sn);
        }
        memset(cfg.serial, 0, sizeof(cfg.serial));
        memcpy(cfg.serial, sn, strlen(sn));
    }


    formatDriveInfoField(cfg.vendor, sizeof(cfg.vendor), cfg.rightAlignStrings);
    formatDriveInfoField(cfg.prodId, sizeof(cfg.prodId), cfg.rightAlignStrings);
    formatDriveInfoField(cfg.revision, sizeof(cfg.revision), cfg.rightAlignStrings);
    formatDriveInfoField(cfg.serial, sizeof(cfg.serial), true);

    return &cfg;
}

scsi_device_settings_t* ZuluSCSISettings::applyDynamicSectionOverrides(uint8_t scsiId, bool disable_logging)
{
    scsi_device_settings_t& cfg = m_dev[scsiId];
    bool log_settings = false;
    if (!disable_logging)
    {
        log_settings = ini_getbool("SCSI", "LogIniSettings", true, CONFIGFILE);
        if (log_settings)
        {
            logmsg("-- [" DYNAMIC_SCSI_INI_SECTION "] settings in ", CONFIGFILE, ":");
            // Partition is not part of the settings struct (it is read back as
            // an image name by scsiDiskReadImgX), so log it here the same way
            // initDevice() does for a [SCSI<X>] section.
            log_ini_getl(DYNAMIC_SCSI_INI_SECTION, "Partition", 0, CONFIGFILE, log_settings);
        }
    }
    readIniSCSIDeviceSetting(cfg, DYNAMIC_SCSI_INI_SECTION, log_settings);
    formatDriveInfoField(cfg.vendor, sizeof(cfg.vendor), cfg.rightAlignStrings);
    formatDriveInfoField(cfg.prodId, sizeof(cfg.prodId), cfg.rightAlignStrings);
    formatDriveInfoField(cfg.revision, sizeof(cfg.revision), cfg.rightAlignStrings);
    formatDriveInfoField(cfg.serial, sizeof(cfg.serial), true);
    return &cfg;
}

scsi_system_settings_t *ZuluSCSISettings::getSystem()
{
    return &m_sys;
}

// The mask used by the device accessors below is a bounds check only because
// S2S_MAX_TARGETS is a power of two, which makes S2S_CFG_TARGET_ID_BITS a
// contiguous low-bit mask covering exactly the valid index range.
static_assert((S2S_MAX_TARGETS & (S2S_MAX_TARGETS - 1)) == 0,
              "S2S_MAX_TARGETS must be a power of two for S2S_CFG_TARGET_ID_BITS to bound an array index");
static_assert(S2S_CFG_TARGET_ID_BITS == S2S_MAX_TARGETS - 1,
              "S2S_CFG_TARGET_ID_BITS must cover exactly the target index range");

// The device accessors below are reached with two different kinds of ID:
// a bare 0-based target index, and a raw S2S_TargetCfg::scsiId, which carries
// S2S_CFG_TARGET_ENABLED (0x80) on every enabled target -- so target 5 arrives
// as 0x85. Neither array is anywhere near that long, and an unmasked index read
// roughly 12 kB past the end of g_scsi_settings (m_dev is its last member),
// quietly returning whatever BSS followed it. Mask here rather than relying on
// every call site to remember: getCustomSPD() (custom_vendor_inquiry.cpp) did
// not, and served the resulting garbage as the vendor/product fields of every
// AS/400 standard INQUIRY. S2S_CFG_TARGET_ID_BITS is S2S_MAX_TARGETS-1 and
// S2S_MAX_TARGETS is a power of two, so the mask alone always lands in bounds.
scsi_device_settings_t *ZuluSCSISettings::getDevice(uint8_t scsiId)
{
    // SCSI_SETTINGS_SYS_IDX is the [SCSI] section's device defaults, one slot
    // past the last target, so it is the one index that must not be masked.
    // Today only this class uses it, indexing m_dev directly, but accept it
    // here so an outside caller reaching for the defaults gets them.
    if (scsiId != SCSI_SETTINGS_SYS_IDX)
    {
        scsiId &= S2S_CFG_TARGET_ID_BITS;
    }
    return &m_dev[scsiId];
}

scsi_system_preset_t ZuluSCSISettings::getSystemPreset()
{
    return m_sysPreset;
}

const char* ZuluSCSISettings::getSystemPresetName()
{
    return systemPresetName[m_sysPreset];
}

// Unlike m_dev, m_devPreset has no defaults slot -- it is exactly
// S2S_MAX_TARGETS long -- so SCSI_SETTINGS_SYS_IDX is out of bounds here too
// and the mask is unconditional.
scsi_device_preset_t ZuluSCSISettings::getDevicePreset(uint8_t scsiId)
{
    return m_devPreset[scsiId & S2S_CFG_TARGET_ID_BITS];
}

const char* ZuluSCSISettings::getDevicePresetName(uint8_t scsiId)
{
    return devicePresetName[m_devPreset[scsiId]];
}


zuluscsi_speed_grade_t ZuluSCSISettings::stringToSpeedGrade(const char *speed_grade_target, size_t length)
{
    zuluscsi_speed_grade_t grade = zuluscsi_speed_grade_t::SPEED_GRADE_DEFAULT;

    bool found_speed_grade = false;
    // search the list of speed grade strings for a matching target
    for (uint8_t i = 0; i < sizeof(speed_grade_strings)/sizeof(speed_grade_strings[0]); i++)
    {
        if (strncasecmp(speed_grade_target, speed_grade_strings[i], length) == 0)
        {
            grade = (zuluscsi_speed_grade_t)i;
            found_speed_grade = true;
            break;
        }
    }
    if (!found_speed_grade)
    {
      logmsg("Setting \"", speed_grade_target, "\" does not match any known speed grade, using default");
      grade = SPEED_GRADE_DEFAULT;
    }

    return grade;
}

zuluscsi_wifi_security_t ZuluSCSISettings::stringToWifiSecurity(const char *wifi_security_target)
{
    for (uint8_t i = 0; i < sizeof(wifi_security_strings)/sizeof(wifi_security_strings[0]); i++)
    {
        if (strequals(wifi_security_target, wifi_security_strings[i]))
        {
            return (zuluscsi_wifi_security_t)i;
        }
    }

    logmsg("Setting \"", wifi_security_target, "\" does not match any known Wi-Fi security mode, using WPA2");
    return WIFI_SECURITY_WPA2;
}

zuluscsi_control_board_display_size_t ZuluSCSISettings::stringToControlBoardDisplaySize(const char *display_size_target)
{
    for (uint8_t i = 0; i < sizeof(control_board_display_size_strings)/sizeof(control_board_display_size_strings[0]); i++)
    {
        if (strequals(display_size_target, control_board_display_size_strings[i]))
        {
            return (zuluscsi_control_board_display_size_t)i;
        }
    }

    logmsg("Setting \"", display_size_target, "\" does not match any known control board display size, using 128x64");
    return CONTROL_BOARD_DISPLAY_128X64;
}

zuluscsi_control_board_interface_t ZuluSCSISettings::stringToControlBoardInterface(const char *interface_target)
{
    for (uint8_t i = 0; i < sizeof(control_board_interface_strings)/sizeof(control_board_interface_strings[0]); i++)
    {
        if (strequals(interface_target, control_board_interface_strings[i]))
        {
            return (zuluscsi_control_board_interface_t)i;
        }
    }

    logmsg("Setting \"", interface_target, "\" does not match any known control board interface, using Default");
    return CONTROL_BOARD_INTERFACE_DEFAULT;
}

#ifdef PLATFORM_AS400
zuluscsi_align_unaligned_t ZuluSCSISettings::stringToAlignUnalignedAccesses(const char *align_target)
{
    // "0"/"no" and "1"/"yes" are accepted as plain boolean-style synonyms
    // for off/auto (part of this setting's original design, alongside the
    // named off/cisc/ppc/auto values below) -- checked first since they
    // don't fit the same one-string-per-enum-value scan.
    if (strequals(align_target, "0") || strequals(align_target, "no"))
        return ALIGN_UNALIGNED_OFF;
    if (strequals(align_target, "1") || strequals(align_target, "yes"))
        return ALIGN_UNALIGNED_AUTO;

    for (uint8_t i = 0; i < sizeof(align_unaligned_strings)/sizeof(align_unaligned_strings[0]); i++)
    {
        if (strequals(align_target, align_unaligned_strings[i]))
        {
            return (zuluscsi_align_unaligned_t)i;
        }
    }

    logmsg("Setting \"", align_target, "\" does not match any known AlignUnalignedAccesses mode, using Off");
    return ALIGN_UNALIGNED_OFF;
}
#endif

const char *ZuluSCSISettings::getSpeedGradeString()
{
    return speed_grade_strings[m_sys.speedGrade];
}


const bool ZuluSCSISettings::isEjectButtonSet()
{
    bool is_set = false;
    for (uint8_t i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (
            (m_dev[i].ejectButton & EJECT_BTN_MASK) != 0)
        {
            is_set = true;
            break;
        }
    }
    return is_set;
}
