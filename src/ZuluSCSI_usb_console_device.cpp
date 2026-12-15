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

#include "ZuluSCSI_usb_console_device.h"
#include "ZuluSCSI_activity.h"
#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_disk.h"
#include <ZuluSCSI_log.h>
#include <ZuluSCSI_control_api.h>
#include <string.h>
#include <stdio.h>

extern "C" {
#include <scsi2sd.h>
#include <scsi.h>
}

// How long to wait while serial interface is busy
// before giving up printing more characters
#ifndef USB_CONSOLE_DEVICE_SERIAL_PRINT_TIMEOUT_MS
#define USB_CONSOLE_DEVICE_SERIAL_PRINT_TIMEOUT_MS 30
#endif

// -----------------------------------------------------------------------
// Direct serial output helpers - bypass the log buffer entirely so that
// interactive menu text does not pollute zululog.txt.
// -----------------------------------------------------------------------

static void serial_out(const char *str)
{
    if (!str || !*str) return;
    uint32_t remaining = (uint32_t)strlen(str);
    const uint8_t *p = (const uint8_t *)str;
    uint32_t timeout_start = millis();
    const uint32_t timeout_ms = USB_CONSOLE_DEVICE_SERIAL_PRINT_TIMEOUT_MS;

    while ((uint32_t)(millis() - timeout_start) < timeout_ms && remaining > 0)
    {
        uint32_t sent = platform_write_to_serial((uint8_t *)p, remaining);
        // sent == 0 when serial is busy, reset timeout whenever serial isn't busy
        if (sent > 0)
            timeout_start = millis();
        p += sent;
        remaining -= sent;
        platform_reset_watchdog();
    }
}

static void serial_out_int(int value)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", value);
    serial_out(buf);
}

// Convenience: print a string followed by \r\n
static void serial_println(const char *str)
{
    serial_out(str);
    serial_out("\r\n");
}

// Print a fixed-length, space-padded INQUIRY field without the trailing padding
static void serial_out_field(const char *field, size_t len)
{
    char buf[24];
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, field, len);
    buf[len] = '\0';
    while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == '\0'))
    {
        buf[--len] = '\0';
    }
    serial_out("\"");
    serial_out(buf);
    serial_out("\"");
}

// -----------------------------------------------------------------------
// State machine
// -----------------------------------------------------------------------

typedef enum
{
    DEVICE_MENU_INACTIVE,
    DEVICE_MENU_DEVICE_LIST,   // Waiting for a SCSI ID, 't' or 'b'
    DEVICE_MENU_DEVICE_INFO,   // Showing one device, waiting for 't', 'r' or 'b'
    DEVICE_MENU_THROUGHPUT,    // Live throughput line, any key returns
} device_menu_state_t;

static device_menu_state_t s_state = DEVICE_MENU_INACTIVE;

static uint8_t s_device_ids[S2S_MAX_TARGETS];
static int     s_device_count = 0;
static int     s_selected_id = -1;

// SCSI ID being typed, used only when IDs have two digits
static int     s_id_entry = -1;

// Throughput monitor: the SCSI ID shown, or ScsiActivity::ALL_TARGETS for all
// devices, and the state to return to when a key is pressed.
static int                 s_tp_target = ScsiActivity::ALL_TARGETS;
static device_menu_state_t s_tp_return_state = DEVICE_MENU_DEVICE_LIST;

// Throughput line, written out a piece at a time so that a slow or stalled USB
// host never blocks SCSI transfers.
static char     s_tp_line[384];
static uint32_t s_tp_pos = 0;
static uint32_t s_tp_len = 0;
static uint32_t s_tp_sample = 0;

// -----------------------------------------------------------------------
// Device helpers
// -----------------------------------------------------------------------

// A device is listed if it is enabled, or if it is a removable device that is
// configured but currently has no image (it is then not marked enabled).
static bool is_configured_device(uint8_t id)
{
    image_config_t &img = scsiDiskGetImageConfig(id);
    return (img.scsiId & S2S_CFG_TARGET_ENABLED) || controlIsRemovableDevice(id);
}

static void refresh_device_list()
{
    s_device_count = 0;
    for (uint8_t id = 0; id < S2S_MAX_TARGETS; id++)
    {
        if (is_configured_device(id))
        {
            s_device_ids[s_device_count++] = id;
        }
    }
}

static bool is_listed_device(int id)
{
    for (int i = 0; i < s_device_count; i++)
    {
        if (s_device_ids[i] == id) return true;
    }
    return false;
}

// Runtime state of the target, or NULL if the target is not active
static const TargetState *find_target_state(uint8_t id)
{
    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (scsiDev.targets[i].cfg && scsiDev.targets[i].targetId == id)
        {
            return &scsiDev.targets[i];
        }
    }
    return NULL;
}

static const char *device_type_name(uint8_t id)
{
    image_config_t &img = scsiDiskGetImageConfig(id);
    switch ((S2S_CFG_TYPE)img.deviceType)
    {
        case S2S_CFG_FIXED:       return "Fixed disk";
        case S2S_CFG_REMOVABLE:   return "Removable";
        case S2S_CFG_OPTICAL:     return "CD-ROM";
        case S2S_CFG_FLOPPY_14MB: return "Floppy";
        case S2S_CFG_MO:          return "MO";
        case S2S_CFG_SEQUENTIAL:  return "Tape";
        case S2S_CFG_NETWORK:     return "Network";
        case S2S_CFG_ZIP100:      return "Zip";
        case S2S_CFG_AMIGAWIFI:   return "Amiga WiFi";
        case S2S_CFG_AUDIO:       return "Audio";
        default:                  return "Unknown";
    }
}

// Print the image name, or "(no image)", and "[ejected]" if the media is ejected
static void print_image_name(uint8_t id)
{
    image_config_t &img = scsiDiskGetImageConfig(id);
    char name[MAX_FILE_PATH];
    bool ejected = true;

    if (!controlGetMediaStatus(id, name, sizeof(name), &ejected))
    {
        // Fixed disks do not always record the image name in current_image
        name[0] = '\0';
        if (img.file.isOpen())
        {
            img.file.getFilename(name, sizeof(name));
            ejected = img.ejected;
        }
    }

    if (name[0] == '\0')
    {
        serial_out("(no image)");
        return;
    }

    const char *slash = strrchr(name, '/');
    serial_out(slash ? slash + 1 : name);

    if (ejected && controlIsRemovableDevice(id))
    {
        serial_out(" [ejected]");
    }
}

// -----------------------------------------------------------------------
// Display helpers
// -----------------------------------------------------------------------

static void format_bus_speed(char *buf, size_t size, const TargetState *target);

static void show_header()
{
    serial_println("");
    serial_out("  ZuluSCSI ("); serial_out(g_log_short_firmwareversion); serial_println(")");
}

static void show_device_list()
{
    platform_flush_usb_log();
    log_lock();
    show_header();
    serial_println("  Device Info");
    serial_println("  ================================================");

    if (s_device_count == 0)
    {
        serial_println("    (no devices configured)");
    }

    for (int i = 0; i < s_device_count; i++)
    {
        uint8_t id = s_device_ids[i];
        serial_out("    ID ");
        serial_out_int((int)id);
        serial_out(": ");
        serial_out(device_type_name(id));
        serial_out("  [");
        print_image_name(id);
        serial_out("]  ");

        char bus[48];
        format_bus_speed(bus, sizeof(bus), find_target_state(id));
        serial_println(bus);
    }

    serial_println("  ------------------------------------------------");
    if (s_device_count > 0)
    {
        serial_println("    SCSI ID - show device information");
        serial_println("    't' - show transfer throughput of all devices");
    }
    serial_println("    'b' - exit device info");
    log_unlock();
}

// Transfer period in units of 0.1 ns for an SDTR period factor. Factors 9 to 12
// are fixed values in the SCSI Parallel Interface standard, the rest are 4 ns steps.
static uint32_t sync_period_ns_x10(uint8_t factor)
{
    switch (factor)
    {
        case 9:  return 125; // Fast-80
        case 10: return 250; // Fast-40
        case 11: return 303;
        case 12: return 500; // Fast-20
        default: return (uint32_t)factor * 40;
    }
}

static bool is_sync(const TargetState *target)
{
    return target->syncOffset > 0 && target->syncPeriod > 0;
}

// Negotiated bus speed in units of 0.1 MB/s, 0 when asynchronous
static uint32_t bus_speed_MBps_x10(const TargetState *target)
{
    if (!is_sync(target)) return 0;
    uint32_t period = sync_period_ns_x10(target->syncPeriod);
    uint32_t width_bytes = 1u << target->busWidth;
    return (width_bytes * 100000u + period / 2) / period;
}

// Write "<n>.<d>" for a value in tenths
static void format_tenths(char *buf, size_t size, uint32_t tenths)
{
    snprintf(buf, size, "%lu.%lu", (unsigned long)(tenths / 10), (unsigned long)(tenths % 10));
}

// Short bus speed description, such as "16-bit sync 40.0 MB/s" or "8-bit async"
static void format_bus_speed(char *buf, size_t size, const TargetState *target)
{
    if (!target)
    {
        snprintf(buf, size, "not active");
        return;
    }

    if (is_sync(target))
    {
        char speed[12];
        format_tenths(speed, sizeof(speed), bus_speed_MBps_x10(target));
        snprintf(buf, size, "%d-bit sync %s MB/s", 8 << target->busWidth, speed);
    }
    else
    {
        snprintf(buf, size, "%d-bit async", 8 << target->busWidth);
    }
}

static const char *sync_limit_name()
{
    switch ((S2S_CFG_SPEED)scsiDev.boardCfg.scsiSpeed)
    {
        case S2S_CFG_SPEED_NoLimit:  return "no limit";
        case S2S_CFG_SPEED_ASYNC_15:
        case S2S_CFG_SPEED_ASYNC_33:
        case S2S_CFG_SPEED_ASYNC_50: return "asynchronous only";
        case S2S_CFG_SPEED_SYNC_5:   return "5 MHz (Fast-5)";
        case S2S_CFG_SPEED_SYNC_10:  return "10 MHz (Fast-10)";
        case S2S_CFG_SPEED_SYNC_20:  return "20 MHz (Fast-20)";
        default:                     return "unknown";
    }
}

static void show_bus_info(const TargetState *target)
{
    char buf[48];
    format_bus_speed(buf, sizeof(buf), target);
    serial_out("  Bus speed:  ");
    serial_out(buf);

    if (is_sync(target))
    {
        // Period and offset as negotiated with SDTR
        char period[12];
        format_tenths(period, sizeof(period), sync_period_ns_x10(target->syncPeriod));
        serial_out(" (period ");
        serial_out(period);
        serial_out(" ns, factor ");
        serial_out_int(target->syncPeriod);
        serial_out(", offset ");
        serial_out_int(target->syncOffset);
        serial_out(")");
    }
    serial_println("");

    serial_out("  Sync limit: ");
    serial_println(sync_limit_name());
}

static void show_device_info()
{
    uint8_t id = (uint8_t)s_selected_id;
    image_config_t &img = scsiDiskGetImageConfig(id);
    const TargetState *target = find_target_state(id);

    platform_flush_usb_log();
    log_lock();
    show_header();
    serial_out("  Device SCSI ID ");
    serial_out_int((int)id);
    serial_out(": ");
    serial_println(device_type_name(id));
    serial_println("  ================================================");

    serial_out("  Image:      ");
    print_image_name(id);
    serial_println("");

    if (img.file.isOpen())
    {
        uint64_t size = img.file.size();
        uint32_t sector_size = target ? target->liveCfg.bytesPerSector : img.bytesPerSector;

        serial_out("  Size:       ");
        serial_out_int((int)((size + 524288ULL) / 1048576ULL));
        serial_out(" MB");
        if (sector_size > 0)
        {
            serial_out(", ");
            serial_out_int((int)(size / sector_size));
            serial_out(" sectors of ");
            serial_out_int((int)sector_size);
            serial_out(" bytes");
        }
        serial_println("");

        serial_out("  Access:     ");
        if (img.file.isRom())
            serial_println("ROM drive, read-only");
        else if (!img.file.isWritable())
            serial_println("read-only");
        else
            serial_println("read/write");

        serial_out("  Storage:    ");
        if (img.file.isRom())
            serial_println("microcontroller flash");
        else if (img.file.isRaw())
            serial_println("raw SD card sectors");
        else if (img.file.isContiguous())
            serial_println("contiguous file (fast access)");
        else
            serial_println("fragmented file (slower access through filesystem)");
    }

    serial_out("  Inquiry:    ");
    serial_out_field(img.vendor, sizeof(img.vendor));
    serial_out(" ");
    serial_out_field(img.prodId, sizeof(img.prodId));
    serial_out(" ");
    serial_out_field(img.revision, sizeof(img.revision));
    serial_println("");

    serial_out("  Serial:     ");
    serial_out_field(img.serial, sizeof(img.serial));
    serial_println("");

    char quirks[8];
    snprintf(quirks, sizeof(quirks), "0x%02X", (unsigned)img.quirks);
    serial_out("  Quirks:     ");
    serial_println(quirks);

    if (target)
    {
        show_bus_info(target);
    }
    else
    {
        serial_println("  Bus speed:  (device is not active)");
    }

    serial_println("  ------------------------------------------------");
    serial_println("    't' - show transfer throughput of this device");
    serial_println("    'r' - refresh");
    serial_println("    'b' - back to device list");
    log_unlock();
}

// Append, for one device or ALL_TARGETS:
//   "label R/W/C: r/w/c  SCSI R/W: r/w"
// and for a single device the negotiated bus speed, " bus: 40.0 MB/s"
static void append_rates(char *line, size_t size, const char *label, int target)
{
    size_t len = strlen(line);
    snprintf(line + len, size - len, "%s R/W/C: %lu/%lu/%lu  SCSI R/W: %lu/%lu", label,
        (unsigned long)g_scsi_activity.read_kBps(target),
        (unsigned long)g_scsi_activity.write_kBps(target),
        (unsigned long)g_scsi_activity.combined_kBps(target),
        (unsigned long)g_scsi_activity.read_scsi_kBps(target),
        (unsigned long)g_scsi_activity.write_scsi_kBps(target));

    if (target != ScsiActivity::ALL_TARGETS)
    {
        const TargetState *state = find_target_state((uint8_t)target);
        char bus[24];
        if (!state)
            snprintf(bus, sizeof(bus), "inactive");
        else if (!is_sync(state))
            snprintf(bus, sizeof(bus), "async");
        else
        {
            char speed[12];
            format_tenths(speed, sizeof(speed), bus_speed_MBps_x10(state));
            snprintf(bus, sizeof(bus), "%s MB/s", speed);
        }

        len = strlen(line);
        snprintf(line + len, size - len, "  bus: %s", bus);
    }

    len = strlen(line);
    snprintf(line + len, size - len, " | ");
}

static void format_throughput_line()
{
    // "\x1b[2K" clears the current line so each update overwrites the last
    strcpy(s_tp_line, "\r\x1b[2K");

    if (s_tp_target == ScsiActivity::ALL_TARGETS && s_device_count > 1)
    {
        // Several devices: a short entry for each so the line does not wrap,
        // the details are in the "All" entry and in the single device view
        for (int i = 0; i < s_device_count; i++)
        {
            int id = s_device_ids[i];
            size_t len = strlen(s_tp_line);
            snprintf(s_tp_line + len, sizeof(s_tp_line) - len, "ID%d C: %lu | ", id,
                (unsigned long)g_scsi_activity.combined_kBps(id));
        }
        append_rates(s_tp_line, sizeof(s_tp_line), "All", ScsiActivity::ALL_TARGETS);
    }
    else
    {
        int id = (s_tp_target == ScsiActivity::ALL_TARGETS) ? s_device_ids[0] : s_tp_target;
        char label[8];
        snprintf(label, sizeof(label), "ID%d", id);
        append_rates(s_tp_line, sizeof(s_tp_line), label, id);
    }

    // Replace the trailing " | " separator, keeping room for the line end
    size_t len = strlen(s_tp_line);
    if (len >= 3 && strcmp(s_tp_line + len - 3, " | ") == 0) len -= 3;
    if (len > sizeof(s_tp_line) - 2) len = sizeof(s_tp_line) - 2;
    s_tp_line[len++] = '\r';
    s_tp_line[len] = '\0';

    s_tp_len = strlen(s_tp_line);
    s_tp_pos = 0;
}

static void show_throughput_monitor(int target, device_menu_state_t return_state)
{
    s_tp_target = target;
    s_tp_return_state = return_state;
    s_state = DEVICE_MENU_THROUGHPUT;

    platform_flush_usb_log();
    log_lock();
    serial_println("");
    serial_out("  Transfer throughput in kB/s, updated every ");
    serial_out_int((int)ScsiActivity::OUTPUT_INTERVAL_MS);
    serial_println(" ms");
    serial_println("  R = read (data sent to the host), W = write (data received from the host), C = combined");
    serial_println("  R/W/C: overall rate, bytes moved over the whole interval");
    serial_println("  SCSI:  rate while data was actually moving on the bus, without the command,");
    serial_println("         status and idle time between commands or the time spent waiting on");
    serial_println("         the SD card");
    serial_println("  bus:   speed negotiated with the host, async until it requests sync");
    serial_println("  Press any key to return");
    log_unlock();

    s_tp_sample = g_scsi_activity.sample_count();
    format_throughput_line();
}

static void select_device(int id)
{
    s_id_entry = -1;
    if (!is_listed_device(id))
    {
        serial_out("  SCSI ID ");
        serial_out_int(id);
        serial_println(" is not configured.");
        show_device_list();
        return;
    }

    s_selected_id = id;
    s_state = DEVICE_MENU_DEVICE_INFO;
    show_device_info();
}

// -----------------------------------------------------------------------
// Public interface
// -----------------------------------------------------------------------

bool serialDeviceMenuActive()
{
    return s_state != DEVICE_MENU_INACTIVE;
}

void serialDeviceMenuEnter()
{
    refresh_device_list();
    s_selected_id = -1;
    s_id_entry = -1;
    s_state = DEVICE_MENU_DEVICE_LIST;
    show_device_list();
}

void serialDeviceMenuPoll()
{
    g_scsi_activity.poll();

    if (s_state != DEVICE_MENU_THROUGHPUT)
        return;

    uint32_t sample = g_scsi_activity.sample_count();
    if (s_tp_sample != sample)
    {
        // Newer values replace any part of the old line not yet sent
        s_tp_sample = sample;
        format_throughput_line();
    }

    if (s_tp_pos < s_tp_len)
    {
        uint32_t sent = platform_write_console_nonblocking(s_tp_line + s_tp_pos, s_tp_len - s_tp_pos);
        if (sent == 0 && s_tp_pos > 0)
        {
            // Log output may have interrupted the line, start it again on a new line
            s_tp_pos = 0;
        }
        s_tp_pos += sent;
    }
}

void serialDeviceMenuProcess(char c)
{
    switch (s_state)
    {
        // ------------------------------------------------------------
        case DEVICE_MENU_DEVICE_LIST:
        {
            if (c >= '0' && c <= '9')
            {
                int digit = c - '0';
                int id = (s_id_entry >= 0) ? s_id_entry * 10 + digit : digit;

                if (id >= S2S_MAX_TARGETS)
                {
                    s_id_entry = -1;
                    serial_println("  Invalid SCSI ID.");
                    show_device_list();
                }
                else if (s_id_entry < 0 && id * 10 < S2S_MAX_TARGETS && id > 0)
                {
                    // On a wide bus a second digit can follow, wait for it or Enter
                    s_id_entry = id;
                    serial_out("  >> ");
                    serial_out_int(id);
                    serial_println(" (press Enter to select, or type the second digit)");
                }
                else
                {
                    select_device(id);
                }
                return;
            }

            if ((c == '\r' || c == '\n'))
            {
                if (s_id_entry >= 0)
                {
                    select_device(s_id_entry);
                }
                return;
            }

            s_id_entry = -1;
            if (c == 'b' || c == 'B')
            {
                serial_println("  Exiting device info.");
                s_state = DEVICE_MENU_INACTIVE;
            }
            else if ((c == 't' || c == 'T') && s_device_count > 0)
            {
                show_throughput_monitor(ScsiActivity::ALL_TARGETS, DEVICE_MENU_DEVICE_LIST);
            }
            else
            {
                refresh_device_list();
                show_device_list();
            }
            break;
        }

        // ------------------------------------------------------------
        case DEVICE_MENU_DEVICE_INFO:
        {
            switch (c)
            {
                case '\r':
                case '\n':
                    break;

                case 'b':
                case 'B':
                    s_state = DEVICE_MENU_DEVICE_LIST;
                    refresh_device_list();
                    show_device_list();
                    break;

                case 't':
                case 'T':
                    show_throughput_monitor(s_selected_id, DEVICE_MENU_DEVICE_INFO);
                    break;

                default:
                    show_device_info();
                    break;
            }
            break;
        }

        // ------------------------------------------------------------
        case DEVICE_MENU_THROUGHPUT:
        {
            // Terminals may send a line ending after the key that started the monitor
            if (c == '\r' || c == '\n')
                break;

            // Any other key stops the monitor, the key itself is consumed
            s_tp_len = 0;
            s_tp_pos = 0;
            serial_println("");
            s_state = s_tp_return_state;
            if (s_state == DEVICE_MENU_DEVICE_INFO)
            {
                show_device_info();
            }
            else
            {
                refresh_device_list();
                show_device_list();
            }
            break;
        }

        default:
            s_state = DEVICE_MENU_INACTIVE;
            break;
    }
}
