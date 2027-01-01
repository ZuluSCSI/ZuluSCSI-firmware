/**
 * ZuluSCSI™ - Copyright (c) 2022-2026 Rabbit Hole Computing™
 * BlueSCSI - Copyright (c) 2026 Eric Helgeson, Androda*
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


/*
 * Main program for initiator mode.
 */
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_log_trace.h"
#include "ZuluSCSI_blink.h"
#include "ZuluSCSI_initiator.h"
#include "ZuluSCSI_msc_initiator.h"
#include "ZuluSCSI_initiator_cdrom.h"
#include "ZuluSCSI_msc.h"
#include <ZuluSCSI_platform.h>
#include <minIni.h>
#include "SdFat.h"
#include "vhd_support.h"
#include "ui.h"
#include "ZuluSCSI_disk.h"
#include <numeric>

#include <scsi2sd.h>
extern "C" {
#include <scsi.h>
}

#ifndef PLATFORM_HAS_INITIATOR_MODE

void scsiInitiatorInit()
{
}

void scsiInitiatorMainLoop()
{
}

int scsiInitiatorRunCommand(const uint8_t *command, size_t cmdlen,
                            uint8_t *bufIn, size_t bufInLen,
                            const uint8_t *bufOut, size_t bufOutLen)
{
    return -1;
}

bool scsiInitiatorReadCapacity(int target_id, uint32_t *sectorcount, uint32_t *sectorsize)
{
    return false;
}

#else

// From ZuluSCSI.cpp
extern bool g_sdcard_present;

/*************************************
 * High level initiator mode logic   *
 *************************************/

// Not in the SCSI_MESSAGE enum in scsi.h
#define MSG_NO_OPERATION 0x08

static struct {
    // Bitmap of all drives that have been imaged
    uint32_t drives_imaged;

    // Configuration from .ini
    uint8_t initiator_id;
    uint8_t max_retry_count;
    bool use_read10; // Always use read10 commands
    bool use_identify; // Select with ATN and send IDENTIFY before each command
    bool chunked_imaging; // InitiatorStart*/InitiatorMax* set: wait for the SD card instead of entering USB MSC mode
    bool auto_chunk; // InitiatorAutoChunk: start each SD card's chunk where the last one ended
    bool auto_chunk_active; // The chunk being imaged was set up by InitiatorAutoChunk
    bool chunk_active; // Only part of the drive is imaged (InitiatorStart*/InitiatorMax*/InitiatorEnd*)
    uint32_t chunk_end_lba; // Chunked imaging stops before this LBA: InitiatorEnd* or the end of the drive
    bool msc_skip_logged; // The message about not entering USB MSC mode has been logged since the SD card was removed

    // Is imaging a drive in progress, or are we scanning?
    bool imaging;

    // Information about currently selected drive
    int target_id;
    uint32_t sectorsize;
    uint32_t lcm_scsi_vs_sd_sectorsize;
    uint32_t sectorcount;
    uint32_t sectorcount_all;
    uint32_t sectors_done;
    uint32_t lba_offset; // First LBA of the chunk being imaged (sectors_done is relative to this)
    uint32_t max_sector_per_transfer;
    uint32_t bad_sector_count;
    uint8_t ansi_version;
    uint8_t device_type;

    // Retry information for sector reads.
    // If a large read fails, retry is done sector-by-sector.
    int retrycount;
    uint32_t failposition;
    bool eject_when_done;
    bool removable;

    uint32_t removable_count[8];

    // VHD output format (opt-in via InitiatorVHD=1)
    bool use_vhd_format;

    // CD is imaged as .bin/.cue instead of .iso
    bool cd_bincue;

    // Negotiated bus width for targets
    int targetBusWidth[S2S_MAX_TARGETS];

    // Highest synchronous transfer rate to negotiate in MT/s, 0 for asynchronous only
    int max_sync_speed;

    // Negotiated synchronous transfer period factor for targets, 0 for asynchronous
    int targetSyncPeriod[S2S_MAX_TARGETS];

    // Synchronous agreement with target has passed its test transfer
    bool targetSyncVerified[S2S_MAX_TARGETS];

    // scsiHostPhyResetCount() when bus widths and synchronous agreements were last valid
    uint32_t bus_reset_count;

    // Widest bus to accept, 0 for 8-bit, 1 for 16-bit
    int max_bus_width;

    // Bus width and verified synchronous transfers to restore after a bus reset
    int restoreBusWidth[S2S_MAX_TARGETS];
    bool restoreSync[S2S_MAX_TARGETS];

    // Negotiations that targets have started, INITIATOR_TARGET_NEGOTIATED_* bits.
    // Cleared by scsiInitiatorRestoreAfterBusReset() before it runs commands.
    uint8_t targetNegotiated[S2S_MAX_TARGETS];

    // INQUIRY data read with asynchronous transfers, for testing synchronous transfers
    uint8_t inquiryRef[S2S_MAX_TARGETS][36];
    bool inquiryRefValid[S2S_MAX_TARGETS];

    // Bus scan status shown on the USB console: bitmaps of the IDs that
    // were copied, and of those that were found but could not be copied fully
    uint32_t ids_scanned;
    uint32_t ids_done;
    uint32_t ids_errored;
    bool scan_report_pending; // Log the scan message after the next full bus scan
    bool scan_key_shown; // Key to the scan status line has been shown
    bool scan_start_pending; // Log the number of SCSI IDs to scan before the next one is scanned

    FsFile target_file;
    uint32_t last_flush_time; // millis() when target_file was last flushed
} g_initiator_state;

// InitiatorAutoChunk: start LBA of the next chunk for each SCSI ID, kept
// across SD card reinsertion (scsiInitiatorInit() does not reset it).
// Valid only after a chunk of that ID has been imaged since power on.
static struct {
    bool valid;
    uint32_t next_lba;
    bool more_chunks; // Chunks remain to be imaged (auto or normal chunking), shown as [C] on the scan status line
} g_initiator_auto_chunk[S2S_MAX_TARGETS];

extern SdFs SD;
static bool g_pause = false;

// Blink asking for the next SD card after a chunk: 0 = off, else its period in ms.
// Fast while the SD card is in (eject it), a quarter of the speed once it has been removed (insert the next one).
#define CHUNK_BLINK_PERIOD_CARD_IN 50
#define CHUNK_BLINK_PERIOD_CARD_OUT 200
static uint32_t g_chunk_blink_period = 0;

static void scsiInitiatorChunkBlink(uint32_t period)
{
    blink_cancel();
    g_chunk_blink_period = period;
    if (period != 0)
    {
        blinkStatus((uint32_t)(-1), period);
    }
}

// Time spent reading from the SCSI bus in the last scsiInitiatorReadDataToFile(), in microseconds
static uint32_t g_initiator_transfer_scsi_us;

// Transfer period in ns from the SDTR transfer period factor.
// Factor 12 is defined as 50 ns by Fast-20, others are factor * 4 ns.
static int scsiInitiatorSyncPeriodNs(int syncPeriod)
{
    return (syncPeriod == 12) ? 50 : syncPeriod * 4;
}

// Standard name of a synchronous transfer rate in MT/s, for log messages
static const char *scsiInitiatorSyncRateName(int rate)
{
    if (rate >= 20) return " MT/s (Fast-20)";
    if (rate >= 10) return " MT/s (Fast-10)";
    return " MT/s";
}

// Shortest synchronous transfer period factor allowed by InitiatorMaxSyncSpeed:
// 12 = 50 ns (20 MT/s), 25 = 100 ns (10 MT/s), 50 = 200 ns (5 MT/s).
// Returns 0 if only asynchronous transfers are allowed.
static int scsiInitiatorMinSyncPeriod()
{
    int maxSpeed = g_initiator_state.max_sync_speed;
    if (maxSpeed < 5 || scsiHostPhyMaxSyncOffset() <= 0) return 0;
    return (maxSpeed >= 20) ? 12 : (maxSpeed >= 10) ? 25 : 50;
}

#define INITIATOR_TARGET_NEGOTIATED_WIDTH 1
#define INITIATOR_TARGET_NEGOTIATED_SYNC 2

// Store the synchronous transfer agreement for a target, both for the PHY
// and for reporting. A zero period or offset means asynchronous transfers.
static void scsiInitiatorSetSyncAgreement(int target_id, int syncPeriod, int syncOffset)
{
    if (target_id < 0 || target_id >= S2S_MAX_TARGETS) return;
    g_initiator_state.targetSyncPeriod[target_id] = (syncPeriod > 0 && syncOffset > 0) ? syncPeriod : 0;
    g_initiator_state.targetSyncVerified[target_id] = false;
    scsiHostPhySetSyncAgreement(target_id, syncPeriod, syncOffset);
}

static void scsiInitiatorCheckBusReset();

// Name of the transfer mode in use with a target, e.g. "Async", "AsyncW", "Sync10" or "Sync10W",
// where the number is the synchronous transfer rate in MT/s and W marks the wide bus.
static void scsiInitiatorTransferModeName(int target_id, char *buf, size_t bufLen)
{
    scsiInitiatorCheckBusReset();
    const char *wide = g_initiator_state.targetBusWidth[target_id] ? "W" : "";
    int syncPeriod = g_initiator_state.targetSyncPeriod[target_id];
    if (syncPeriod <= 0)
    {
        snprintf(buf, bufLen, "Async%s", wide);
        return;
    }

    int periodNs = scsiInitiatorSyncPeriodNs(syncPeriod);
    snprintf(buf, bufLen, "Sync%d%s", (1000 + periodNs / 2) / periodNs, wide);
}

static void scsiInitiatorResetSync(int target_id);

// Test the synchronous agreement in effect by comparing INQUIRY data with
// the data read using asynchronous transfers.
static bool scsiInitiatorTestSyncAgreement(int target_id)
{
    if (!g_initiator_state.inquiryRefValid[target_id]) return false;

    uint8_t inquirySync[36];
    return scsiInquiry(target_id, inquirySync) &&
           memcmp(g_initiator_state.inquiryRef[target_id], inquirySync, sizeof(inquirySync)) == 0;
}

// A bus reset, also one done inside the PHY, returns all targets to 8-bit
// asynchronous transfers. Forget the negotiated bus width and synchronous
// agreement, so that the data phases match what the targets now use.
// What was in use is restored by scsiInitiatorRestoreAfterBusReset().
//
// This runs before every selection, also in USB mass storage initiator mode,
// so it must stay small: the RP2040 bootloader links the mass storage code.
static void scsiInitiatorCheckBusReset()
{
    uint32_t resetCount = scsiHostPhyResetCount();
    if (resetCount == g_initiator_state.bus_reset_count) return;
    g_initiator_state.bus_reset_count = resetCount;

    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (g_initiator_state.targetBusWidth[i] != 0 || g_initiator_state.targetSyncPeriod[i] != 0)
        {
            logmsg("-- Bus reset returned SCSI ID ", i, " to 8-bit asynchronous transfers");
        }

        // Keep an earlier restore request if this reset came before it was done
        if (g_initiator_state.targetBusWidth[i] != 0 || g_initiator_state.targetSyncVerified[i])
        {
            g_initiator_state.restoreBusWidth[i] = g_initiator_state.targetBusWidth[i];
            g_initiator_state.restoreSync[i] = g_initiator_state.targetSyncVerified[i];
        }

        g_initiator_state.targetBusWidth[i] = 0;
        g_initiator_state.targetSyncPeriod[i] = 0;
        g_initiator_state.targetSyncVerified[i] = false;
    }
}

// Restore the bus width and synchronous transfers that were in use before a bus reset.
// Many targets start the negotiation themselves on the first command after
// a reset. That is used if it gives the same bus width and synchronous
// transfers pass their test, otherwise the initiator negotiates.
// A synchronous agreement that was still being tested is not retried,
// because a failing test may be what caused the reset.
static void scsiInitiatorRestoreAfterBusReset()
{
    scsiInitiatorCheckBusReset();
    uint32_t resetCount = g_initiator_state.bus_reset_count;

    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        int oldBusWidth = g_initiator_state.restoreBusWidth[i];
        bool oldSync = g_initiator_state.restoreSync[i];
        if (oldBusWidth == 0 && !oldSync) continue;
        g_initiator_state.restoreBusWidth[i] = 0;
        g_initiator_state.restoreSync[i] = false;

        // Clears the unit attention condition from the reset, which would
        // otherwise fail the first message exchange. The target may
        // negotiate during this.
        g_initiator_state.targetNegotiated[i] = 0;
        scsiTestUnitReady(i);
        uint8_t negotiated = g_initiator_state.targetNegotiated[i];

        // Bus width
        if (g_initiator_state.targetBusWidth[i] == oldBusWidth)
        {
            if (negotiated & INITIATOR_TARGET_NEGOTIATED_WIDTH)
            {
                logmsg("-- SCSI ID ", i, " negotiated ", 8 << oldBusWidth, " bit bus width again itself");
            }
        }
        else if (oldBusWidth != 0)
        {
            logmsg("-- Negotiating ", 8 << oldBusWidth, " bit bus width again with SCSI ID ", i);
            scsiInitiatorSetBusWidth(i, oldBusWidth);
        }
        else
        {
            logmsg("-- SCSI ID ", i, " negotiated a wide bus, returning to 8-bit bus used before the reset");
            scsiInitiatorResetBusConfig(i);
        }

        // Synchronous transfers. A bus width negotiation above returned them to asynchronous.
        int syncPeriod = g_initiator_state.targetSyncPeriod[i];
        if (oldSync)
        {
            if (syncPeriod > 0)
            {
                int rate = 1000 / scsiInitiatorSyncPeriodNs(syncPeriod);
                if (scsiInitiatorTestSyncAgreement(i))
                {
                    g_initiator_state.targetSyncVerified[i] = true;
                    logmsg("-- SCSI ID ", i, " negotiated synchronous transfers again itself: ",
                           rate, scsiInitiatorSyncRateName(rate), ", test passed");
                }
                else
                {
                    logmsg("-- Synchronous transfer test at ", rate, scsiInitiatorSyncRateName(rate),
                           " negotiated by SCSI ID ", i, " failed, negotiating from initiator");
                    scsiInitiatorResetSync(i);
                    scsiInitiatorNegotiateSync(i);
                }
            }
            else
            {
                logmsg("-- Negotiating synchronous transfers again with SCSI ID ", i);
                scsiInitiatorNegotiateSync(i);
            }
        }
        else if (syncPeriod > 0)
        {
            logmsg("-- SCSI ID ", i, " negotiated synchronous transfers, returning to asynchronous used before the reset");
            scsiInitiatorResetSync(i);
        }
    }

    scsiInitiatorCheckBusReset();
    if (g_initiator_state.bus_reset_count != resetCount)
    {
        // Another reset during the restore, stay in 8-bit asynchronous mode
        logmsg("-- Bus reset while restoring transfer settings, using 8-bit asynchronous transfers");
        memset(g_initiator_state.restoreBusWidth, 0, sizeof(g_initiator_state.restoreBusWidth));
        memset(g_initiator_state.restoreSync, 0, sizeof(g_initiator_state.restoreSync));
    }
}

// Initialization of initiator mode
void scsiInitiatorInit()
{
    scsiHostPhyReset();

    // Stop the blink that asks for the next SD card after a chunk
    scsiInitiatorChunkBlink(0);

    g_initiator_state.initiator_id = ini_getl("SCSI", "InitiatorID", 7, CONFIGFILE);
    if (g_initiator_state.initiator_id > 7)
    {
        logmsg("InitiatorID set to illegal value in, ", CONFIGFILE, ", defaulting to 7");
        g_initiator_state.initiator_id = 7;
    }
    else
    {
        logmsg("InitiatorID set to ID ", (int) g_initiator_state.initiator_id);
    }
    g_initiator_state.max_retry_count = ini_getl("SCSI", "InitiatorMaxRetry", 5, CONFIGFILE);
    g_initiator_state.use_read10 = ini_getbool("SCSI", "InitiatorUseRead10", false, CONFIGFILE);
    g_initiator_state.use_identify = ini_getbool("SCSI", "InitiatorIdentify", true, CONFIGFILE);
    g_initiator_state.use_vhd_format = ini_getbool("SCSI", "InitiatorVHD", false, CONFIGFILE);
    g_initiator_state.max_sync_speed = ini_getl("SCSI", "InitiatorMaxSyncSpeed", 10, CONFIGFILE);

    // Read while the SD card is present: the settings cannot be read once it is removed
    g_initiator_state.chunked_imaging =
        ini_getul("SCSI", "InitiatorStartSector", 0, CONFIGFILE) > 0 ||
        ini_getul("SCSI", "InitiatorMaxSectors", 0, CONFIGFILE) > 0 ||
        ini_getl("SCSI", "InitiatorStartMB", 0, CONFIGFILE) > 0 ||
        ini_getl("SCSI", "InitiatorMaxMB", 0, CONFIGFILE) > 0 ||
        ini_getul("SCSI", "InitiatorEndSector", 0, CONFIGFILE) > 0 ||
        ini_getl("SCSI", "InitiatorEndMB", 0, CONFIGFILE) > 0;
    g_initiator_state.msc_skip_logged = false;
    g_initiator_state.auto_chunk = ini_getbool("SCSI", "InitiatorAutoChunk", false, CONFIGFILE);

#if defined(PLATFORM_MAX_BUS_WIDTH) && PLATFORM_MAX_BUS_WIDTH > 0
    g_initiator_state.max_bus_width = ini_getl("SCSI", "InitiatorBusWidth", PLATFORM_MAX_BUS_WIDTH, CONFIGFILE);
    if (g_initiator_state.max_bus_width < 0) g_initiator_state.max_bus_width = 0;
    if (g_initiator_state.max_bus_width > PLATFORM_MAX_BUS_WIDTH) g_initiator_state.max_bus_width = PLATFORM_MAX_BUS_WIDTH;
#else
    g_initiator_state.max_bus_width = 0;
#endif

    int maxSyncSpeed = g_initiator_state.max_sync_speed;
    int minSyncPeriod = scsiInitiatorMinSyncPeriod();
    int syncSpeedLimit = minSyncPeriod ? 1000 / scsiInitiatorSyncPeriodNs(minSyncPeriod) : 0;
    if (syncSpeedLimit == 0)
    {
        logmsg("InitiatorMaxSyncSpeed set to ", maxSyncSpeed, ", using asynchronous transfers only");
    }
    else
    {
        logmsg("InitiatorMaxSyncSpeed set to ", maxSyncSpeed, ", negotiating synchronous transfers up to ",
               syncSpeedLimit, scsiInitiatorSyncRateName(syncSpeedLimit));
    }

    // treat initiator id as already imaged drive so it gets skipped
    g_initiator_state.drives_imaged = 1 << g_initiator_state.initiator_id;
    g_initiator_state.ids_scanned = 0;
    g_initiator_state.ids_done = 0;
    g_initiator_state.scan_key_shown = false;
    g_initiator_state.ids_errored = 0;
    g_initiator_state.scan_report_pending = true;
    g_initiator_state.scan_start_pending = true;

    g_initiator_state.imaging = false;
    g_initiator_state.target_id = -1;
    g_initiator_state.sectorsize = 0;
    g_initiator_state.sectorcount = 0;
    g_initiator_state.sectors_done = 0;
    g_initiator_state.lba_offset = 0;
    g_initiator_state.auto_chunk_active = false;
    g_initiator_state.chunk_active = false;
    g_initiator_state.chunk_end_lba = 0;
    g_initiator_state.retrycount = 0;
    g_initiator_state.failposition = 0;
    g_initiator_state.max_sector_per_transfer = 512;
    g_initiator_state.ansi_version = 0;
    g_initiator_state.bad_sector_count = 0;
    g_initiator_state.device_type = SCSI_DEVICE_TYPE_DIRECT_ACCESS;
    g_initiator_state.removable = false;
    g_initiator_state.eject_when_done = false;
    memset(g_initiator_state.removable_count, 0, sizeof(g_initiator_state.removable_count));
    platform_led_breath(true, 0);

}

int scsiInitiatorGetOwnID()
{
    return g_initiator_state.initiator_id;
}

// Update progress bar LED during transfers
static void scsiInitiatorUpdateLed()
{
    // Update status indicator, the led blinks every 5 seconds and is on the longer the more data has been transferred
    const int period = 256;
    int phase = (millis() % period);
    int duty = (int64_t)g_initiator_state.sectors_done * period / g_initiator_state.sectorcount;

    // Minimum and maximum time to verify that the blink is visible
    if (duty < 50) duty = 50;
    if (duty > period - 50) duty = period - 50;

    if (phase <= duty)
    {
        LED_ON();
    }
    else
    {
        LED_OFF();
    }
}

uint8_t ejectButtonUpdate()
{
    // treat '1' to '0' transitions as reset actions
    static uint8_t previous = 0x00;
    uint8_t bitmask = platform_get_buttons() & EJECT_BTN_MASK;
    uint8_t ejectors = (previous ^ bitmask) & previous;
    previous = bitmask;
    return ejectors;
}

static void pollPauseOnEjectButton()
{
    if (ejectButtonUpdate() == 1)
    {
        logmsg("Eject button detected while in initiator mode, resetting state...");
        g_pause = true;
    }
}

void delay_with_poll(uint32_t ms)
{
    uint32_t start = millis();
    while ((uint32_t)(millis() - start) < ms)
    {
        pollPauseOnEjectButton();
        platform_poll();
        blink_poll();
        delay(1);
    }
}

// Map a SCSI peripheral device type to a human-readable name.
// Returns nullptr for unsupported (non-block) types — the initiator skips
// those rather than attempting to clone them.
static const char *initiatorPeripheralTypeName(uint8_t device_type, bool removable)
{
    switch (device_type)
    {
        case SCSI_DEVICE_TYPE_DIRECT_ACCESS:  return removable ? "Removable " : "Disk";
        case SCSI_DEVICE_TYPE_SEQUENTIAL:     return "Sequential (Tape)";
        case SCSI_DEVICE_TYPE_WRITE_ONCE:     return "Write Once";
        case SCSI_DEVICE_TYPE_CD:             return "Optical (CD/DVD)";
        case SCSI_DEVICE_TYPE_MO:             return "Optical Memory (Magneto-optical)";
        case SCSI_DEVICE_TYPE_MEDIA_CHANGER:  return "Media Changer";
        case SCSI_DEVICE_TYPE_DISK_ARRAY:     return "Disk Array";
        default:                              return nullptr;
    }
}

// Check if VHD output should be used for the current target
static bool initiatorShouldWriteVhd()
{
    return g_initiator_state.use_vhd_format &&
           g_initiator_state.device_type == SCSI_DEVICE_TYPE_DIRECT_ACCESS &&
           !g_initiator_state.removable;
}

// Record the result for a SCSI ID that was found: copied, or not copied fully
// because of an error. Copies that finish and new errors are reported after
// the next full bus scan.
static void scsiInitiatorMarkScanResult(int target_id, bool error)
{
    uint32_t bit = 1UL << target_id;
    if (error)
    {
        if (!(g_initiator_state.ids_errored & bit)) g_initiator_state.scan_report_pending = true;
        g_initiator_state.ids_errored |= bit;
        g_initiator_state.ids_done &= ~bit;
    }
    else
    {
        g_initiator_state.scan_report_pending = true;
        g_initiator_state.ids_done |= bit;
        g_initiator_state.ids_errored &= ~bit;
    }
}

static uint32_t scsiInitiatorAutoChunkIds();

// Called after each full bus scan. After the first one, and after copies that
// finish and new errors, logs that the scan continues. The key to the scan
// status line is shown again after it.
static void scsiInitiatorReportFullScan()
{
    if (g_initiator_state.scan_report_pending)
    {
        g_initiator_state.scan_report_pending = false;
        // Not while InitiatorAutoChunk is in progress: only its IDs are scanned,
        // and it waits for the next SD card
        if (scsiInitiatorAutoChunkIds() == 0)
        {
            logmsg("All applicable SCSI IDs scanned, continuing indefinitely until one responds");
            g_initiator_state.scan_key_shown = false;
        }
    }
}

// Called when scanning starts, and when it starts again after a copy.
// Logs how many SCSI IDs can still be scanned: not the host's own ID,
// and not done or errored copying.
// Bitmap of the SCSI IDs with InitiatorAutoChunk in progress: a chunk has
// been imaged and more remain. While there are any, only they are scanned.
static uint32_t scsiInitiatorAutoChunkIds()
{
    uint32_t ids = 0;
    for (int id = 0; id < S2S_MAX_TARGETS; id++)
    {
        if (g_initiator_auto_chunk[id].valid && g_initiator_auto_chunk[id].more_chunks)
        {
            ids |= 1UL << id;
        }
    }
    return ids;
}

static void scsiInitiatorReportScanStart()
{
    if (!g_initiator_state.scan_start_pending) return;
    g_initiator_state.scan_start_pending = false;

    uint32_t all_ids = (1UL << S2S_MAX_TARGETS) - 1;
    uint32_t auto_chunk_ids = scsiInitiatorAutoChunkIds();
    if (auto_chunk_ids != 0) all_ids = auto_chunk_ids;
    uint32_t unavailable = (1UL << g_initiator_state.initiator_id)
                         | g_initiator_state.ids_done
                         | g_initiator_state.ids_errored;
    int available = __builtin_popcount(all_ids & ~unavailable);
    if (auto_chunk_ids != 0)
    {
        logmsg("InitiatorAutoChunk in progress, not scanning other SCSI IDs until all its chunks are imaged");
    }
    else
    {
        logmsg("Scanning ", available, " available SCSI IDs from the host's SCSI ID ",
               (int)g_initiator_state.initiator_id);
    }
}

// Called before scanning each SCSI ID. Shows the state of all SCSI IDs on one
// line of the USB console that each call overwrites, without logging it.
// scanning_id is the ID being scanned, -1 for none.
// Alternates on each idle redraw: while waiting for the SD card to be swapped,
// an ID being auto-chunked blinks between [*] and [C]
static bool g_scan_status_blink_phase = false;

static void scsiInitiatorShowScanStatus(int scanning_id)
{

    // Show the key once a terminal is connected to see it
    if (!platform_serial_connected()) return;

    if (!g_initiator_state.scan_key_shown)
    {
        g_initiator_state.scan_key_shown = true;
        platform_write_console("[S] = Scanned, [D] = Done, [E] = Errored, [C] = Chunking, [H] = Host, [*] = Scanning, [?] = Unscanned\r\n");
    }

    static const char waiting_text[] = " - waiting for SD card";
    char line[16 + 6 * S2S_MAX_TARGETS + sizeof(waiting_text)];
    int len = snprintf(line, sizeof(line), "\rSCSI IDs");
    for (int id = 0; id < S2S_MAX_TARGETS && len < (int)sizeof(line); id++)
    {
        uint32_t bit = 1UL << id;
        char state = 'S';
        if (id == g_initiator_state.initiator_id) state = 'H';
        else if (id == scanning_id) state = '*';
        else if (g_initiator_state.ids_errored & bit) state = 'E';
        else if (g_initiator_state.ids_done & bit) state = 'D';
        else if (g_initiator_auto_chunk[id].more_chunks)
        {
            // Waiting for the SD card to be swapped (no ID being scanned): blink [*] over [C]
            bool auto_chunk = g_initiator_auto_chunk[id].valid;
            state = (auto_chunk && scanning_id < 0 && g_scan_status_blink_phase) ? '*' : 'C';
        }
        else if (!(g_initiator_state.ids_scanned & bit)) state = '?';
        len += snprintf(line + len, sizeof(line) - len, " %d[%c]", id, state);
    }
    // Spaces of the same width when the SD card is present, to overwrite the text on the console
    if (len < (int)sizeof(line))
    {
        snprintf(line + len, sizeof(line) - len, "%s",
                 g_sdcard_present ? "                      " : waiting_text);
    }
    platform_write_console(line);
}

// Shows the scan status line once a second when no SCSI ID is being scanned:
// while waiting for the next SD card, or when every ID is skipped.
// Redraws the status line every 500 ms when no SCSI ID is being scanned:
// while waiting for the SD card to be swapped, or when every ID is skipped.
// An ID being auto-chunked blinks between [*] and [C] meanwhile.
static void scsiInitiatorShowIdleScanStatus()
{
    static uint32_t last_shown = 0;
    if ((uint32_t)(millis() - last_shown) < 500) return;
    last_shown = millis();
    g_scan_status_blink_phase = !g_scan_status_blink_phase;
    scsiInitiatorShowScanStatus(-1);
}

// High level logic of the initiator mode
void scsiInitiatorMainLoop()
{
    if (g_scsiHostPhyReset)
    {
        logmsg("Executing BUS RESET after aborted command");
        scsiHostPhyReset();
    }

#ifdef PLATFORM_MASS_STORAGE
    if (g_msc_initiator)
    {
        poll_msc_initiator();
        platform_run_msc();
        return;
    }
    else
    {
        if (!g_sdcard_present && g_initiator_state.chunked_imaging)
        {
            // Chunked imaging continues on the next SD card, so wait for it
            if (!g_initiator_state.msc_skip_logged)
            {
                g_initiator_state.msc_skip_logged = true;
                logmsg("Chunked imaging is set (InitiatorStart/InitiatorMax), not entering USB MSC mode. Waiting for SD card");
            }
        }
        else if (!g_sdcard_present || ini_getbool("SCSI", "InitiatorMSC", false, CONFIGFILE))
        {
            // This delay allows the USB serial console to connect immediately to the host
            // It also decreases the delay in callback processing of MSC commands
            int32_t msc_init_delay = ini_getl("SCSI", "InitiatorMSCInitDelay", MSC_INIT_DELAY, CONFIGFILE);
            if (msc_init_delay != MSC_INIT_DELAY)
                logmsg("Initiator init delay set in ", CONFIGFILE ," to ", (int)msc_init_delay, " milliseconds");
            delay(msc_init_delay);

            // GT TODO
            logmsg("Entering USB MSC initiator mode");
            platform_enter_msc();
            setup_msc_initiator();
            return;
        }
    }
#endif

    if (!g_sdcard_present)
    {
        // Wait for SD card
        if (g_chunk_blink_period == CHUNK_BLINK_PERIOD_CARD_IN)
        {
            // SD card removed after a chunk: blink at a quarter of the speed until the next one is inserted
            scsiInitiatorChunkBlink(CHUNK_BLINK_PERIOD_CARD_OUT);
        }
        scsiInitiatorShowIdleScanStatus();
        return;
    }
    g_initiator_state.msc_skip_logged = false;

    scsiInitiatorRestoreAfterBusReset();

    pollPauseOnEjectButton();
    if (g_pause)
    {
        g_initiator_state.target_file.close();
        scsiInitiatorInit();
        logmsg("Initiator reset, pausing. Press eject to start initiator...");
        LED_OFF();
        platform_set_blink_status(false);
        platform_led_breath(true, PLATFORM_LED_PWM_BREATH_PERIOD_MS / 4);
        while(ejectButtonUpdate() != 1)
        {
            platform_poll();
            platform_reset_watchdog();
        }

        platform_led_breath(true, 0);
        g_pause = false;
        scsiHostPhyReset();
    }

    if (!g_initiator_state.imaging)
    {
        if (g_initiator_state.target_id == S2S_MAX_TARGETS - 1)
        {
            scsiInitiatorReportFullScan();
        }

        scsiInitiatorReportScanStart();

        // Scan for SCSI drives one at a time
        g_initiator_state.target_id = (g_initiator_state.target_id + 1) % S2S_MAX_TARGETS;
        g_initiator_state.sectorsize = 0;
        g_initiator_state.sectorcount = 0;
        g_initiator_state.sectors_done = 0;
        g_initiator_state.lba_offset = 0;
        g_initiator_state.auto_chunk_active = false;
        g_initiator_state.chunk_active = false;
        g_initiator_state.chunk_end_lba = 0;
        g_initiator_state.retrycount = 0;
        g_initiator_state.failposition = 0;
        g_initiator_state.max_sector_per_transfer = 512;
        g_initiator_state.ansi_version = 0;
        g_initiator_state.bad_sector_count = 0;
        g_initiator_state.device_type = SCSI_DEVICE_TYPE_DIRECT_ACCESS;
        g_initiator_state.removable = false;
        g_initiator_state.eject_when_done = false;
        g_initiator_state.use_read10 = false;
        g_initiator_state.cd_bincue = false;

        UIInitiatorScanning(g_initiator_state.target_id, g_initiator_state.initiator_id);

        // While InitiatorAutoChunk is in progress, scan only the IDs being chunked
        uint32_t auto_chunk_ids = scsiInitiatorAutoChunkIds();
        bool skip_for_auto_chunk = auto_chunk_ids != 0 && !(auto_chunk_ids & (1UL << g_initiator_state.target_id));

        if ((g_initiator_state.drives_imaged & (1 << g_initiator_state.target_id)) || skip_for_auto_chunk)
        {
            // Not scanned: keep the status line up to date, e.g. while waiting for the next SD card
            scsiInitiatorShowIdleScanStatus();
        }
        else
        {
            scsiInitiatorShowScanStatus(g_initiator_state.target_id);
            g_initiator_state.ids_scanned |= 1UL << g_initiator_state.target_id;

            delay_with_poll(1000);

            uint8_t inquiry_data[36] = {0};

            LED_ON();

            bool startstopok =
                scsiTestUnitReady(g_initiator_state.target_id) &&
                scsiStartStopUnit(g_initiator_state.target_id, true);

#if defined(PLATFORM_MAX_BUS_WIDTH) && PLATFORM_MAX_BUS_WIDTH > 0
            if (startstopok)
            {
                // Negotiate bus width
                // This is done before other commands just in case the target
                // happens to be in 16-bit mode. Only commands that have no
                // data phase can be used before this.
                int configBusWidth = ini_getl("SCSI", "InitiatorBusWidth", PLATFORM_MAX_BUS_WIDTH, CONFIGFILE);
                bool busWidthSet = scsiInitiatorSetBusWidth(g_initiator_state.target_id, configBusWidth);
                if (!busWidthSet && ini_haskey("SCSI", "InitiatorBusWidth", CONFIGFILE))
                {
                    logmsg("-- Failed to negotiate ", 8 << configBusWidth, " bit bus width that is forced in .ini file");
                    logmsg("-- Refusing to connect at lower bus width");
                    return;
                }
            }
#endif

            if (startstopok)
            {
                // Must be done after bus width negotiation, because a WDTR
                // message exchange resets the target to asynchronous mode.
                scsiInitiatorNegotiateSync(g_initiator_state.target_id);
            }

            bool inquiryok = startstopok &&
                scsiInquiry(g_initiator_state.target_id, inquiry_data);

            // CDs with audio or several tracks are imaged as .bin/.cue
            // according to the table of contents
            bool is_cd = inquiryok &&
                (inquiry_data[0] & 0x1f) == SCSI_DEVICE_TYPE_CD;
            if (is_cd)
            {
                char cd_vendor[9];
                memcpy(cd_vendor, &inquiry_data[8], 8);
                cd_vendor[8] = 0;

                initiator_cd_image_t cd_image = scsiInitiatorCDProbe(g_initiator_state.target_id, cd_vendor);
                if (cd_image == INITIATOR_CD_IMAGE_SKIP)
                {
                    LED_OFF();
                    if (inquiry_data[1] & 0x80)
                    {
                        // Eject the disc so that another one can be inserted
                        g_initiator_state.eject_when_done = true;
                        scsiStartStopUnit(g_initiator_state.target_id, false);
                    }
                    else
                    {
                        g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                    }
                    scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                    return;
                }
                g_initiator_state.cd_bincue = (cd_image == INITIATOR_CD_IMAGE_BINCUE);
            }
            bool is_bincue = g_initiator_state.cd_bincue;

            bool readcapok = startstopok && !is_bincue &&
                scsiInitiatorReadCapacity(g_initiator_state.target_id,
                                          &g_initiator_state.sectorcount,
                                          &g_initiator_state.sectorsize);

            LED_OFF();

            uint64_t total_bytes = 0;
            if (readcapok)
            {
                logmsg("SCSI ID ", g_initiator_state.target_id,
                    " capacity ", (int)g_initiator_state.sectorcount,
                    " sectors x ", (int)g_initiator_state.sectorsize, " bytes");

                // Calculate the LCM of the SCSI medium's sector size vs SD sector size for transfer optimization
                uint32_t sectorsize = g_initiator_state.sectorsize;
                g_initiator_state.lcm_scsi_vs_sd_sectorsize = 0;
                if (sectorsize != SD_SECTOR_SIZE) 
                {
                    uint32_t gcd = std::gcd(sectorsize, SD_SECTOR_SIZE);
                    uint32_t factor = sectorsize / gcd;
                    uint32_t lcm_alignment = factor * SD_SECTOR_SIZE;
                    if (factor <= UINT32_MAX / SD_SECTOR_SIZE)
                        g_initiator_state.lcm_scsi_vs_sd_sectorsize = lcm_alignment;
                }

                UIInitiatorReadCapOk(g_initiator_state.target_id, (S2S_CFG_TYPE)g_initiator_state.device_type, g_initiator_state.sectorcount, g_initiator_state.sectorsize);
                
                g_initiator_state.sectorcount_all = g_initiator_state.sectorcount;

                // Optional chunked imaging: InitiatorStart[MB|Sector] / InitiatorMax[MB|Sectors] /
                // InitiatorEnd[MB|Sector] in [SCSI] section.
                // Lets a drive larger than the SD card be imaged in several passes.
                {
                    uint32_t start_sector = ini_getul("SCSI", "InitiatorStartSector", 0, CONFIGFILE);
                    uint32_t max_sectors = ini_getul("SCSI", "InitiatorMaxSectors", 0, CONFIGFILE);
                    uint32_t end_sector = ini_getul("SCSI", "InitiatorEndSector", 0, CONFIGFILE);
                    int32_t start_mb = ini_getl("SCSI", "InitiatorStartMB", 0, CONFIGFILE);
                    int32_t max_mb = ini_getl("SCSI", "InitiatorMaxMB", 0, CONFIGFILE);
                    int32_t end_mb = ini_getl("SCSI", "InitiatorEndMB", 0, CONFIGFILE);
                    if (start_mb > 0 || max_mb > 0 || end_mb > 0 || start_sector > 0 || max_sectors > 0 || end_sector > 0)
                    {
                        // Imaging stops before end_lba: InitiatorEnd* if set and inside the drive
                        if (end_sector == 0 && end_mb > 0)
                        {
                            uint64_t end = end_mb * 1048576ULL / g_initiator_state.sectorsize;
                            end_sector = (end > UINT32_MAX) ? UINT32_MAX : (uint32_t)end;
                        }
                        uint32_t end_lba = g_initiator_state.sectorcount_all;
                        if (end_sector > 0 && end_sector < end_lba)
                        {
                            end_lba = end_sector;
                            logmsg("Chunked imaging stops before LBA ", (int)end_lba, " (InitiatorEnd[MB|Sector])");
                        }
                        g_initiator_state.chunk_end_lba = end_lba;

                        if (start_sector == 0 && start_mb > 0)
                        {
                            uint64_t start = start_mb * 1048576ULL / g_initiator_state.sectorsize;
                            if (start > UINT32_MAX)
                            {
                                logmsg("InitiatorStartMB is beyond end of drive, nothing to image");
                                g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                                scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                                return;
                            }
                            else
                            {
                                start_sector = (uint32_t)start;
                            }
                        }
                        if (max_sectors == 0 && max_mb > 0)
                        {
                            uint64_t max = max_mb * 1048576ULL / g_initiator_state.sectorsize;
                            if (max > UINT32_MAX)
                            {
                                max_sectors = UINT32_MAX;
                            }
                            else
                            {
                                max_sectors = (uint32_t)max;
                            }
                        }

                        // InitiatorAutoChunk: continue where the last chunk of this ID ended
                        if (g_initiator_state.auto_chunk)
                        {
                            if (max_sectors == 0)
                            {
                                logmsg("InitiatorAutoChunk needs InitiatorMaxSectors or InitiatorMaxMB to be set, ignoring it");
                            }
                            else
                            {
                                g_initiator_state.auto_chunk_active = true;
                                if (g_initiator_auto_chunk[g_initiator_state.target_id].valid)
                                {
                                    start_sector = g_initiator_auto_chunk[g_initiator_state.target_id].next_lba;
                                    if (start_sector >= end_lba)
                                    {
                                        logmsg("InitiatorAutoChunk: all chunks of SCSI ID ", g_initiator_state.target_id,
                                               " have been imaged, nothing more to image");
                                        g_initiator_auto_chunk[g_initiator_state.target_id].more_chunks = false;
                                        g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                                        scsiInitiatorMarkScanResult(g_initiator_state.target_id, false);
                                        return;
                                    }
                                    logmsg("InitiatorAutoChunk: continuing from LBA ", (int)start_sector,
                                           " where the last chunk ended");
                                }
                            }
                        }

                        if (start_sector >= g_initiator_state.sectorcount_all)
                        {
                            logmsg("InitiatorStart[MB|Sector] is beyond end of drive, nothing to image");
                            g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                            scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                            return;
                        }
                        if (start_sector >= end_lba)
                        {
                            logmsg("InitiatorStart[MB|Sector] is at or beyond InitiatorEnd[MB|Sector], nothing to image");
                            g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                            scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                            return;
                        }
                        uint32_t count = end_lba - start_sector;
                        if (max_sectors > 0 && max_sectors < count) count = max_sectors;

                        g_initiator_state.lba_offset = start_sector;
                        g_initiator_state.sectorcount = count;
                        g_initiator_state.chunk_active = true;
                        logmsg("Chunked imaging: LBA ", (int)g_initiator_state.lba_offset,
                               " + ", (int)g_initiator_state.sectorcount, " sectors");
                    }
                }

                total_bytes = (uint64_t)g_initiator_state.sectorcount * g_initiator_state.sectorsize;
                logmsg("Drive total size is ", (int)(total_bytes / (1024 * 1024)), " MiB");
                if (total_bytes >= 0xFFFFFFFF && SD.fatType() != FAT_TYPE_EXFAT)
                {
                    // GT TODO
                    // Note: the FAT32 limit is 4 GiB - 1 byte
                    logmsg("Target SCSI ID ", g_initiator_state.target_id, " image size is equal or larger than 4 GiB.");
                    logmsg("This is larger than the max filesize supported by SD card's filesystem");
                    logmsg("Please reformat the SD card with exFAT format to image this target");
                    g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                    scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                    return;
                }
            }
            else if (is_bincue)
            {
                g_initiator_state.sectorsize = 2352;
                g_initiator_state.sectorcount = g_initiator_state.sectorcount_all = scsiInitiatorCDTotalSectors();
                total_bytes = scsiInitiatorCDTotalBytes();
                logmsg("CD image size is ", (int)(total_bytes / (1024 * 1024)), " MiB");
                UIInitiatorReadCapOk(g_initiator_state.target_id, (S2S_CFG_TYPE)SCSI_DEVICE_TYPE_CD,
                                     g_initiator_state.sectorcount, g_initiator_state.sectorsize);
            }
            else if (startstopok)
            {
                // GT TODO
                logmsg("SCSI ID ", g_initiator_state.target_id, " responds but ReadCapacity command failed");
                logmsg("Possibly SCSI-1 drive? Attempting to read up to 1 GB.");
                g_initiator_state.sectorsize = 512;
                g_initiator_state.sectorcount = g_initiator_state.sectorcount_all = 2097152;
                g_initiator_state.max_sector_per_transfer = 128;
            }
            else
            {
                dbgmsg("Failed to connect to SCSI ID ", g_initiator_state.target_id);
                g_initiator_state.sectorsize = 0;
                g_initiator_state.sectorcount = g_initiator_state.sectorcount_all = 0;
            }

            char filename_base[12];
            strncpy(filename_base, "HD00-imaged", sizeof(filename_base));
            const char *filename_extension = ".hda";

            if (inquiryok)
            {
                char vendor[9], product[17], revision[5];
                g_initiator_state.device_type=inquiry_data[0] & 0x1f;
                g_initiator_state.ansi_version = inquiry_data[2] & 0x7;
                g_initiator_state.removable = !!(inquiry_data[1] & 0x80);
                g_initiator_state.eject_when_done = g_initiator_state.removable;
                memcpy(vendor, &inquiry_data[8], 8);
                vendor[8]=0;
                memcpy(product, &inquiry_data[16], 16);
                product[16]=0;
                memcpy(revision, &inquiry_data[32], 4);
                revision[4]=0;

                if (!is_bincue)
                {
                    g_initiator_state.use_read10 = scsiInitiatorTestSupportsRead10(g_initiator_state.target_id, g_initiator_state.sectorsize);
                    if(!g_initiator_state.use_read10)
                    {
                        // READ6 command can transfer up to 256 sectors
                        g_initiator_state.max_sector_per_transfer = 256;
                    }
                    else if (readcapok && g_initiator_state.sectorsize > 0)
                    {
                        // Each command has a fixed cost (selection, command, the drive starting
                        // the transfer, finishing the SD card writes), so transfer up to 1 MiB
                        // per READ10 command.
                        uint32_t max_sectors = (1024 * 1024) / g_initiator_state.sectorsize;
                        if (max_sectors > 0xFFFF) max_sectors = 0xFFFF;
                        if (max_sectors < 1) max_sectors = 1;
                        g_initiator_state.max_sector_per_transfer = max_sectors;
                    }

                    // Transfers larger than the buffer are streamed through it as a ring buffer,
                    // which keeps the SCSI bus and the SD card busy at the same time for most of
                    // the transfer. That needs the buffer to hold a whole number of sectors, so
                    // that no sector gets split at the buffer edge. Otherwise limit the transfer
                    // to what fits in the buffer.
                    uint32_t sectorsize = g_initiator_state.sectorsize;
                    if (sectorsize > 0 && sizeof(scsiDev.data) % sectorsize != 0)
                    {
                        uint32_t max_by_buffer = sizeof(scsiDev.data) / sectorsize;
                        if (max_by_buffer < g_initiator_state.max_sector_per_transfer)
                        {
                            g_initiator_state.max_sector_per_transfer = max_by_buffer;
                        }
                    }
                }


                logmsg("SCSI Version ", (int) g_initiator_state.ansi_version);
                logmsg("[SCSI", g_initiator_state.target_id,"]");
                logmsg("  Vendor = \"", vendor,"\"");
                logmsg("  Product = \"", product,"\"");
                logmsg("  Version = \"", revision,"\"");


                const char *typeName = initiatorPeripheralTypeName(
                    g_initiator_state.device_type, g_initiator_state.removable);

                if (typeName == nullptr)
                {
                    logmsg("  SCSI Peripheral device type id ", g_initiator_state.device_type, " unsupported. Skipping this device");
                    g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                    scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                    return;
                }

                logmsg("  SCSI Device Type = ", typeName);

                if (g_initiator_state.device_type == SCSI_DEVICE_TYPE_CD)
                {
                    strncpy(filename_base, "CD00-imaged", sizeof(filename_base));
                    filename_extension = is_bincue ? ".bin" : ".iso";
                }
                else if (g_initiator_state.device_type == SCSI_DEVICE_TYPE_MO)
                {
                    strncpy(filename_base, "MO00-imaged", sizeof(filename_base));
                    filename_extension = ".img";
                }
                else if (g_initiator_state.device_type != SCSI_DEVICE_TYPE_DIRECT_ACCESS)
                {
                    logmsg("  No specific handler for the device type, treating as Direct Access Device.");
                    g_initiator_state.device_type = SCSI_DEVICE_TYPE_DIRECT_ACCESS;
                }

                if (g_initiator_state.device_type == SCSI_DEVICE_TYPE_DIRECT_ACCESS && g_initiator_state.removable)
                {
                    strncpy(filename_base, "RM00-imaged", sizeof(filename_base));
                    filename_extension = ".img";
                }

                if (initiatorShouldWriteVhd())
                {
                    filename_extension = ".vhd";
                    logmsg("VHD output enabled for SCSI ID ", g_initiator_state.target_id);
                }
            }

            if (g_initiator_state.eject_when_done && g_initiator_state.removable_count[g_initiator_state.target_id] == 0)
            {
                g_initiator_state.removable_count[g_initiator_state.target_id] = 1;
            }

            if (g_initiator_state.sectorcount > 0)
            {
                char filename[MAX_FILE_PATH] = {0};
                filename_base[2] = scsiEncodeID(g_initiator_state.target_id);

                // Chunked imaging: name the chunk by block size and first LBA,
                // e.g. HD00_512-imaged-LBAStart-0008388608.hda (LBA zero padded to the 10 digits of UINT32_MAX)
                // filename_base is "XX00-imaged": keep its 4 character prefix and put the block size after it
                char filename_prefix[sizeof(filename_base) + 32];
                if (g_initiator_state.chunk_active)
                {
                    snprintf(filename_prefix, sizeof(filename_prefix), "%.4s_%lu-imaged-LBAStart-%010lu", filename_base,
                             (unsigned long)g_initiator_state.sectorsize, (unsigned long)g_initiator_state.lba_offset);
                }
                else
                {
                    snprintf(filename_prefix, sizeof(filename_prefix), "%s", filename_base);
                }
                if (g_initiator_state.eject_when_done)
                {
                    auto removable_count = g_initiator_state.removable_count[g_initiator_state.target_id];
                    snprintf(filename, sizeof(filename), "%s(%lu)%s",filename_prefix, removable_count, filename_extension);
                }
                else
                {
                    snprintf(filename, sizeof(filename), "%s%s", filename_prefix, filename_extension);
                }
                static int handling = -1;
                if (handling == -1)
                {
                    handling = ini_getl("SCSI", "InitiatorImageHandling", 0, CONFIGFILE);
                }
                // Stop if a file already exists
                if (handling == 0)
                {
                    if (SD.exists(filename))
                    {
                        // GT TODO
                        logmsg("File, ", filename, ", already exists, InitiatorImageHandling set to stop if file exists.");
                        g_initiator_state.drives_imaged |= (1 << g_initiator_state.target_id);
                        scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                        return;
                    }
                }
                // Create a new copy to the file 002-999
                else if (handling == 1)
                {
                    for (uint32_t i = 1; i <= 1000; i++)
                    {
                        if (i == 1)
                        {
                            if (SD.exists(filename))
                                continue;
                            break;
                        }
                        else if(i >= 1000)
                        {
                            // GT TODO
                            logmsg("Max images created from SCSI ID ", g_initiator_state.target_id, ", skipping image creation");
                            g_initiator_state.drives_imaged |= (1 << g_initiator_state.target_id);
                            scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                            return;
                        }
                        char filename_copy[6] = {0};
                        if (g_initiator_state.eject_when_done)
                        {
                            auto removable_count = g_initiator_state.removable_count[g_initiator_state.target_id];
                            snprintf(filename, sizeof(filename), "%s(%lu)-%03lu%s", filename_prefix, removable_count, i, filename_extension);
                        }
                        else
                        {
                            snprintf(filename, sizeof(filename), "%s-%03lu%s", filename_prefix, i, filename_extension);
                        }
                        snprintf(filename_copy, sizeof(filename_copy), "-%03lu", i);
                        if (SD.exists(filename))
                            continue;
                        break;
                    }

                }
                // overwrite file if it exists
                else if (handling == 2)
                {
                    if (SD.exists(filename))
                    {
                        // GT TODO
                        logmsg("File, ",filename, " already exists, InitiatorImageHandling set to overwrite file");
                        SD.remove(filename);
                    }
                }
                // InitiatorImageHandling invalid setting
                else
                {
                    static bool invalid_logged_once = false;
                    if (!invalid_logged_once)
                    {
                        logmsg("InitiatorImageHandling is set to, ", handling, ", which is invalid");
                        invalid_logged_once = true;
                    }
                    return;
                }

                uint64_t vhd_overhead = initiatorShouldWriteVhd() ? VHD_FOOTER_SIZE : 0;
                uint64_t sd_card_free_bytes = (uint64_t)SD.vol()->freeClusterCount() * SD.vol()->bytesPerCluster();
                if (sd_card_free_bytes < total_bytes + vhd_overhead)
                {
                    // GT TODO
                    logmsg("SD Card only has ", (int)(sd_card_free_bytes / (1024 * 1024)),
                           " MiB - not enough free space to image SCSI ID ", g_initiator_state.target_id);
                    g_initiator_state.drives_imaged |= 1 << g_initiator_state.target_id;
                    scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                    return;
                }

                g_initiator_state.target_file = SD.open(filename, O_WRONLY | O_CREAT | O_TRUNC);
                if (!g_initiator_state.target_file.isOpen())
                {
                    logmsg("Failed to open file for writing: ", filename);
                    scsiInitiatorMarkScanResult(g_initiator_state.target_id, true);
                    return;
                }

                if (SD.fatType() == FAT_TYPE_EXFAT && !is_bincue)
                {
                    // Only preallocate on exFAT, on FAT32 preallocating can result in false garbage data in the
                    // file if write is interrupted.
                    logmsg("Preallocating image file");
                    g_initiator_state.target_file.preAllocate(
                        (uint64_t)g_initiator_state.sectorcount * g_initiator_state.sectorsize + vhd_overhead
                    );
                }

                UIInitiatorTargetFilename(g_initiator_state.target_id, filename);

                if (is_bincue)
                {
                    scsiInitiatorCDBegin(&g_initiator_state.target_file, filename,
                                         g_initiator_state.max_retry_count);
                }

                logmsg("Starting to copy drive data to ", filename);
                g_initiator_state.last_flush_time = millis();
                g_initiator_state.imaging = true;
                scsiInitiatorChunkBlink(0); // Stop the blink for a chunk of another drive, show copy progress instead
            }
        }
    }
    else if (g_initiator_state.cd_bincue)
    {
        // Copy CD tracks to .bin file
        uint32_t time_start = millis();
        uint32_t sectors_in_batch = 0;
        uint32_t sectors_before = g_initiator_state.sectors_done;
        initiator_cd_step_t result = scsiInitiatorCDStep(&g_initiator_state.sectors_done, &sectors_in_batch);
        scsiInitiatorUpdateLed();

        // Sectors skipped as unreadable move the progress too, with no sectors in the batch
        if (g_initiator_state.sectors_done != sectors_before)
        {
            UIInitiatorProgress(g_initiator_state.target_id, millis() - time_start,
                                g_initiator_state.sectors_done, sectors_in_batch);
        }

        if (result == INITIATOR_CD_CONTINUE)
        {
            return;
        }

        if (result == INITIATOR_CD_FAILED)
        {
            logmsg("CD imaging on SCSI ID ", g_initiator_state.target_id, " stopped because of errors, the image is incomplete");
        }

        uint32_t bad_sectors = scsiInitiatorCDEnd();
        g_initiator_state.imaging = false;
        g_initiator_state.target_file.close();
        scsiInitiatorMarkScanResult(g_initiator_state.target_id,
                                    result == INITIATOR_CD_FAILED || bad_sectors != 0);
        g_initiator_state.scan_start_pending = true;

        scsiStartStopUnit(g_initiator_state.target_id, false);
        if (!g_initiator_state.eject_when_done)
        {
            logmsg("Marking SCSI ID, ", g_initiator_state.target_id, ", as imaged, wont ask it again.");
            g_initiator_state.drives_imaged |= (1 << g_initiator_state.target_id);
        }

        logmsg("Finished imaging CD with id ", g_initiator_state.target_id);
        LED_OFF();
        UIInitiatorImagingComplete(g_initiator_state.target_id);
        return;
    }
    else
    {
        // Copy sectors from SCSI drive to file
        if (g_initiator_state.sectors_done >= g_initiator_state.sectorcount)
        {
            scsiStartStopUnit(g_initiator_state.target_id, false);
            if (g_initiator_state.chunk_active)
            {
                uint32_t chunk_end = g_initiator_state.lba_offset + g_initiator_state.sectorcount;
                logmsg("Imaging chunk finished on id ", g_initiator_state.target_id,
                       ", LBA ", (int)g_initiator_state.lba_offset, " to ", (int)(chunk_end - 1),
                       " of ", (int)g_initiator_state.sectorcount_all, " sectors");
            }
            else
            {
                logmsg("Finished imaging drive with id ", g_initiator_state.target_id);
            }
            LED_OFF();

            UIInitiatorImagingComplete(g_initiator_state.target_id);

            // A chunked drive is done once its last chunk has been imaged
            bool last_chunk = true;
            g_initiator_auto_chunk[g_initiator_state.target_id].more_chunks = false;
            if (g_initiator_state.chunk_active)
            {
                uint32_t next_lba = g_initiator_state.lba_offset + g_initiator_state.sectorcount;
                last_chunk = next_lba >= g_initiator_state.chunk_end_lba;
                if (g_initiator_state.auto_chunk_active)
                {
                    // Remember where the next chunk starts, for the next SD card
                    g_initiator_auto_chunk[g_initiator_state.target_id].valid = true;
                    g_initiator_auto_chunk[g_initiator_state.target_id].next_lba = next_lba;
                }
                g_initiator_auto_chunk[g_initiator_state.target_id].more_chunks = !last_chunk;
                if (!last_chunk)
                {
                    // Rapid blink like a media eject until the next SD card is inserted,
                    // to show it can be swapped. Stopped by blink_cancel() in scsiInitiatorInit()
                    // and when another drive starts copying.
                    scsiInitiatorChunkBlink(CHUNK_BLINK_PERIOD_CARD_IN);
                }
                if (last_chunk)
                {
                    logmsg("This was the last chunk of SCSI ID ", g_initiator_state.target_id);
                }
                else if (g_initiator_state.auto_chunk_active)
                {
                    logmsg("InitiatorAutoChunk: SCSI ID ", g_initiator_state.target_id,
                           " has more chunks to image, insert the next SD card to image the next chunk from LBA ", (int)next_lba);
                }
                else
                {
                    logmsg("SCSI ID ", g_initiator_state.target_id,
                           " has more chunks to image, set InitiatorStartSector=", (int)next_lba,
                           " on the next SD card to image the next chunk");
                }
            }

            if(g_initiator_state.bad_sector_count != 0)
            {
                // GT TODO
                logmsg("NOTE: There were ",  (int) g_initiator_state.bad_sector_count, " bad sectors that could not be read off this drive.");
            }

            if (!g_initiator_state.eject_when_done)
            {
                // GT TODO
                if (last_chunk)
                {
                    logmsg("Marking SCSI ID, ", g_initiator_state.target_id, ", as done, wont ask it again.");
                }
                // Not done yet when more chunks remain (logged above): skip it on this SD card,
                // the next SD card images the next chunk
                g_initiator_state.drives_imaged |= (1 << g_initiator_state.target_id);
            }

            // Write VHD footer if enabled for this target
            if (initiatorShouldWriteVhd())
            {
                uint64_t raw_bytes = (uint64_t)g_initiator_state.sectorcount * g_initiator_state.sectorsize;
                uint8_t vhd_footer[VHD_FOOTER_SIZE];
                // Use 0 for timestamp — embedded device has no RTC epoch reference
                vhd_build_fixed_footer(vhd_footer, raw_bytes,
                                       g_initiator_state.sectorcount, 0,
                                       g_initiator_state.target_id);
                if (g_initiator_state.target_file.write(vhd_footer, VHD_FOOTER_SIZE) == VHD_FOOTER_SIZE)
                {
                    logmsg("VHD footer written successfully");
                }
                else
                {
                    logmsg("WARNING: Failed to write VHD footer");
                }
            }


            g_initiator_state.imaging = false;
            g_initiator_state.target_file.close();
            if (g_initiator_state.bad_sector_count != 0 || last_chunk)
            {
                scsiInitiatorMarkScanResult(g_initiator_state.target_id, g_initiator_state.bad_sector_count != 0);
            }
            else
            {
                // Chunk copied but more remain: not marked done, report the copy after the next full scan
                g_initiator_state.scan_report_pending = true;
            }
            g_initiator_state.scan_start_pending = true;
            return;
        }

        scsiInitiatorUpdateLed();

        // How many sectors to read in one batch?
        int numtoread = g_initiator_state.sectorcount - g_initiator_state.sectors_done;
        if (numtoread > g_initiator_state.max_sector_per_transfer)
            numtoread = g_initiator_state.max_sector_per_transfer;

        // Retry sector-by-sector after failure
        if (g_initiator_state.sectors_done < g_initiator_state.failposition)
            numtoread = 1;

        uint32_t time_start = millis();
        bool status = scsiInitiatorReadDataToFile(g_initiator_state.target_id,
            g_initiator_state.lba_offset + g_initiator_state.sectors_done,
            numtoread, g_initiator_state.sectorsize,
            g_initiator_state.target_file);

        if (!status)
        {
            logmsg("Failed to transfer ", numtoread, " sectors starting at ", (int)g_initiator_state.sectors_done);

            UIInitiatorFailedToTransfer(g_initiator_state.target_id);          

            if (g_initiator_state.retrycount < g_initiator_state.max_retry_count)
            {
                logmsg("Retrying.. ", g_initiator_state.retrycount + 1, "/", (int) g_initiator_state.max_retry_count);
                delay_with_poll(200);
                // This reset causes some drives to hang and seems to have no effect if left off.
                // scsiHostPhyReset();
                delay_with_poll(200);

                g_initiator_state.retrycount++;
                g_initiator_state.target_file.seek((uint64_t)g_initiator_state.sectors_done * g_initiator_state.sectorsize);

                if (g_initiator_state.retrycount > 1 && numtoread > 1)
                {
                    // GT TODO
                    logmsg("Multiple failures, retrying sector-by-sector");
                    g_initiator_state.failposition = g_initiator_state.sectors_done + numtoread;
                }

                UIInitiatorRetry(g_initiator_state.target_id);
            }
            else
            {
                logmsg("Retry limit exceeded, skipping one sector");
                g_initiator_state.retrycount = 0;
                g_initiator_state.sectors_done++;
                g_initiator_state.bad_sector_count++;
                g_initiator_state.target_file.seek((uint64_t)g_initiator_state.sectors_done * g_initiator_state.sectorsize);

                UIInitiatorSkippedSector(g_initiator_state.target_id);
            }
        }
        else
        {
            g_initiator_state.retrycount = 0;
            g_initiator_state.sectors_done += numtoread;

            // Flushing updates the directory entry, which is a small write elsewhere on the
            // SD card. It interrupts the sequential image writes, so don't do it for every
            // transfer. Close at the end of imaging writes the final state.
            if ((uint32_t)(millis() - g_initiator_state.last_flush_time) >= 1000)
            {
                g_initiator_state.target_file.flush();
                g_initiator_state.last_flush_time = millis();
            }

            // Total speed, and the speed of the SCSI side alone. If they are close,
            // the drive or the SCSI bus limits the speed, otherwise the SD card does.
            uint32_t bytes = numtoread * g_initiator_state.sectorsize;
            uint32_t elapsed_ms = millis() - time_start;
            int speed_kbps = bytes / (elapsed_ms > 0 ? elapsed_ms : 1);
            uint32_t scsi_us = g_initiator_transfer_scsi_us;
            int scsi_kbps = (int)((uint64_t)bytes * 1000 / (scsi_us > 0 ? scsi_us : 1));
            char modeName[16];
            scsiInitiatorTransferModeName(g_initiator_state.target_id, modeName, sizeof(modeName));
            logmsg(modeName, " read succeeded, sectors done: ",
                  (int)g_initiator_state.sectors_done, " / ", (int)g_initiator_state.sectorcount,
                  " speed ", speed_kbps, " kB/s (SCSI ", scsi_kbps, " kB/s) - ",
                  (int)(100 * (int64_t)g_initiator_state.sectors_done / g_initiator_state.sectorcount), "%");

            UIInitiatorProgress(g_initiator_state.target_id, millis() - time_start, g_initiator_state.sectors_done, numtoread);
        }
    }
}

/*************************************
 * Low level command implementations *
 *************************************/

// Reply to a negotiation that the target starts in a command
struct InitiatorNegotiationReply
{
    uint8_t msg[5];
    size_t len;  // Bytes in msg, 0 if no reply
    size_t sent; // Bytes sent so far
    int busWidth; // Agreed bus width for WDTR, -1 for SDTR
    int syncPeriod;
    int syncOffset;
};

// Read the rest of an EXTENDED MESSAGE from the target, after its first byte.
// SYNCHRONOUS DATA TRANSFER REQUEST and WIDE DATA TRANSFER REQUEST start a
// negotiation (SCSI-2 6.6.21, 6.6.23). The initiator must answer by asserting
// ATN before ACK of the last byte and sending its own message. Without that,
// both devices use 8-bit asynchronous transfers.
// Other extended messages are ignored.
static void scsiInitiatorReadExtendedMessage(int target_id, InitiatorNegotiationReply *reply)
{
    uint8_t len = 0;
    uint8_t code = 0;
    if (scsiHostRead(&len, 1) != 1 || len == 0) return;
    if (scsiHostRead(&code, 1) != 1) return;

    bool isSdtr = (code == 0x01 && len == 3);
    bool isWdtr = (code == 0x03 && len == 2);

    uint8_t args[2] = {0};
    for (int i = 0; i < len - 1; i++)
    {
        uint8_t b = 0;
        uint32_t got;
        if ((isSdtr || isWdtr) && i == len - 2)
        {
            // Ask for MESSAGE OUT to answer, while ACK is asserted on the last byte
            got = scsiHostReadMessageByteWithATN(&b);
        }
        else
        {
            got = scsiHostRead(&b, 1);
        }
        if (got != 1)
        {
            scsiHostPhySetATN(false);
            return;
        }
        if (i < 2) args[i] = b;
    }

    if (isWdtr)
    {
        int width = args[0];
        int agreed = (width < g_initiator_state.max_bus_width) ? width : g_initiator_state.max_bus_width;
        logmsg("-- Target SCSI ID ", target_id, " started bus width negotiation: target asked for ", 8 << width,
               " bit, ZuluSCSI answered ", 8 << agreed, " bit");
        reply->msg[0] = 0x01;
        reply->msg[1] = 0x02;
        reply->msg[2] = 0x03;
        reply->msg[3] = (uint8_t)agreed;
        reply->len = 4;
        reply->busWidth = agreed;
        reply->syncPeriod = 0;
        reply->syncOffset = 0;
    }
    else if (isSdtr)
    {
        int period = args[0];
        int offset = args[1];
        int minPeriod = scsiInitiatorMinSyncPeriod();
        int maxOffset = scsiHostPhyMaxSyncOffset();
        if (period == 0 || offset == 0 || minPeriod == 0)
        {
            // Asynchronous transfers
            offset = 0;
        }
        else
        {
            if (period < minPeriod) period = minPeriod;
            if (offset > maxOffset) offset = maxOffset;
        }

        int askedRate = args[0] ? 1000 / scsiInitiatorSyncPeriodNs(args[0]) : 0;
        if (offset > 0)
        {
            int rate = 1000 / scsiInitiatorSyncPeriodNs(period);
            logmsg("-- Target SCSI ID ", target_id, " started synchronous negotiation: target asked for ",
                   askedRate, scsiInitiatorSyncRateName(askedRate), " with offset ", (int)args[1],
                   ", ZuluSCSI answered ", rate, scsiInitiatorSyncRateName(rate), " with offset ", offset);
        }
        else
        {
            logmsg("-- Target SCSI ID ", target_id, " started synchronous negotiation: target asked for ",
                   askedRate, scsiInitiatorSyncRateName(askedRate), " with offset ", (int)args[1],
                   ", ZuluSCSI answered asynchronous");
        }
        reply->msg[0] = 0x01;
        reply->msg[1] = 0x03;
        reply->msg[2] = 0x01;
        reply->msg[3] = (uint8_t)period;
        reply->msg[4] = (uint8_t)offset;
        reply->len = 5;
        reply->busWidth = -1;
        reply->syncPeriod = period;
        reply->syncOffset = offset;
    }
    else
    {
        return;
    }

    reply->sent = 0;
}

// Put the agreement of a negotiation reply in effect, also for the rest of this connection
static void scsiInitiatorApplyNegotiationReply(int target_id, const InitiatorNegotiationReply *reply)
{
    if (reply->busWidth >= 0)
    {
        // WDTR also returns synchronous transfers to asynchronous (SCSI-2 6.6.23)
        g_initiator_state.targetBusWidth[target_id] = reply->busWidth;
        scsiInitiatorSetSyncAgreement(target_id, 0, 0);
        g_initiator_state.targetNegotiated[target_id] |= INITIATOR_TARGET_NEGOTIATED_WIDTH;
    }
    else
    {
        scsiInitiatorSetSyncAgreement(target_id, reply->syncPeriod, reply->syncOffset);
        g_initiator_state.targetNegotiated[target_id] |= INITIATOR_TARGET_NEGOTIATED_SYNC;
    }
}

int scsiInitiatorRunCommand(int target_id,
                            const uint8_t *command, size_t cmdLen,
                            uint8_t *bufIn, size_t bufInLen,
                            const uint8_t *bufOut, size_t bufOutLen,
                            bool returnDataPhase, uint32_t timeout)
{
    // SCSI-3 targets take the LUN from the IDENTIFY message and reject
    // anything selected without one (ILLEGAL REQUEST / LUN NOT SUPPORTED).
    // The target only offers MESSAGE_OUT if we select with ATN asserted.
    bool send_identify = g_initiator_state.use_identify;
    bool identify_sent = false;

    if (send_identify)
    {
        scsiHostPhySetATN(true);
    }

    scsiInitiatorCheckBusReset();
    if (!scsiHostPhySelect(target_id, g_initiator_state.initiator_id))
    {
        scsiHostPhySetATN(false);
        dbgmsg("------ Target ", target_id, " did not respond");
        scsiHostPhyRelease();
        return -1;
    }

    // Negotiation started by the target, and the last one that was answered
    InitiatorNegotiationReply reply = {};
    InitiatorNegotiationReply answered = {};

    SCSI_PHASE phase;
    int status = -1;
    uint32_t start = millis();
    while ((phase = (SCSI_PHASE)scsiHostPhyGetPhase()) != BUS_FREE)
    {
        // If explicit timeout is specified, prevent watchdog from triggering too early.
        if ((uint32_t)(millis() - start) < timeout)
        {
            platform_reset_watchdog();
        }

        platform_poll();

        if (phase == MESSAGE_IN)
        {
            uint8_t msg = 0;
            scsiHostRead(&msg, 1);

            if (msg == MSG_COMMAND_COMPLETE)
            {
                break;
            }
            else if (msg == 0x01)
            {
                // EXTENDED MESSAGE
                answered.len = 0;
                scsiInitiatorReadExtendedMessage(target_id, &reply);
            }
            else if (msg == 0x07 && answered.len > 0)
            {
                // MESSAGE REJECT for our answer, use 8-bit asynchronous transfers
                logmsg("-- SCSI ID ", target_id, " rejected the answer to its negotiation");
                if (answered.busWidth >= 0)
                {
                    g_initiator_state.targetBusWidth[target_id] = 0;
                }
                scsiInitiatorSetSyncAgreement(target_id, 0, 0);
                answered.len = 0;
            }
            else
            {
                answered.len = 0;
            }
        }
        else if (phase == MESSAGE_OUT && reply.sent < reply.len)
        {
            // Answer to a negotiation started by the target.
            // ATN must be negated before ACK is asserted on the last byte.
            bool last = (reply.sent + 1 >= reply.len);
            if (last)
            {
                scsiHostPhySetATN(false);
                delayMicroseconds(1);

                // The agreement applies from the end of this message
                scsiInitiatorApplyNegotiationReply(target_id, &reply);
            }
            scsiHostWrite(&reply.msg[reply.sent], 1);
            reply.sent++;
            if (last)
            {
                answered = reply;
                reply.len = 0;
            }
        }
        else if (phase == MESSAGE_OUT)
        {
            // Negate ATN before the byte is acknowledged, otherwise the target
            // keeps asking for more messages.
            scsiHostPhySetATN(false);

            // IDENTIFY, LUN 0, no disconnect privilege. A target that asks
            // again gets NO OPERATION rather than a second IDENTIFY.
            uint8_t msg = identify_sent ? MSG_NO_OPERATION : 0x80;
            identify_sent = true;
            scsiHostWrite(&msg, 1);
        }
        else if (phase == COMMAND)
        {
            if (send_identify && !identify_sent)
            {
                // Target went straight to COMMAND, it does not use messages
                scsiHostPhySetATN(false);
            }
            scsiHostWrite(command, cmdLen);
        }
        else if (phase == DATA_IN)
        {
            if (returnDataPhase) return 0;
            if (bufInLen == 0)
            {
                logmsg("DATA_IN phase but no data to receive!");
                status = -3;
                break;
            }

            scsiHostSetBusWidth(g_initiator_state.targetBusWidth[target_id]);
            uint32_t readCount = scsiHostRead(bufIn, bufInLen);
            scsiHostSetBusWidth(0);
            if (readCount != bufInLen)
            {
                logmsg("scsiHostRead failed, tried to read ", (int)bufInLen, " bytes, got ", (int)readCount);
                status = -2;
                break;
            }
        }
        else if (phase == DATA_OUT)
        {
            if (returnDataPhase) return 0;
            if (bufOutLen == 0)
            {
                logmsg("DATA_OUT phase but no data to send!");
                status = -3;
                break;
            }

            scsiHostSetBusWidth(g_initiator_state.targetBusWidth[target_id]);
            uint32_t writeCount = scsiHostWrite(bufOut, bufOutLen);
            scsiHostSetBusWidth(0);
            if (writeCount != bufOutLen)
            {
                logmsg("scsiHostWrite failed, was writing ", bytearray(bufOut, bufOutLen), " return value ", (int)writeCount);
                status = -2;
                break;
            }
        }
        else if (phase == STATUS)
        {
            uint8_t tmp = -1;
            scsiHostRead(&tmp, 1);
            status = tmp;
            dbgmsg("------ STATUS: ", tmp);
        }
    }

    scsiHostPhySetATN(false);
    scsiHostWaitBusFree();

    return status;
}

int scsiInitiatorMessage(int target_id,
    const uint8_t *msgOut, size_t msgOutLen,
    uint8_t *msgIn, size_t msgInBufSize, size_t *msgInLen,
    uint32_t timeout)
{
    uint8_t command[6] = {0x00, 0, 0, 0, 0, 0};

    scsiHostPhySetATN(true);

    scsiInitiatorCheckBusReset();
    if (!scsiHostPhySelect(target_id, g_initiator_state.initiator_id))
    {
        dbgmsg("------ Target ", target_id, " did not respond");
        scsiHostPhyRelease();
        return -1;
    }

    size_t dummy;
    if (!msgInLen) msgInLen = &dummy;
    *msgInLen = 0;

    size_t msgOutSent = 0;

    SCSI_PHASE phase;
    int status = -1;
    uint32_t start = millis();
    while ((phase = (SCSI_PHASE)scsiHostPhyGetPhase()) != BUS_FREE)
    {
        // If explicit timeout is specified, prevent watchdog from triggering too early.
        if ((uint32_t)(millis() - start) < timeout)
        {
            platform_reset_watchdog();
        }

        platform_poll();

        if (phase == MESSAGE_IN)
        {
            uint8_t msg = 0;
            scsiHostRead(&msg, 1);

            if (*msgInLen < msgInBufSize)
            {
                msgIn[*msgInLen] = msg;
                *msgInLen += 1;
            }

            if (status != -1 && msg == MSG_COMMAND_COMPLETE)
            {
                break;
            }
        }
        else if (phase == MESSAGE_OUT)
        {
            if (msgOutSent + 1 >= msgOutLen)
            {
                // ATN must be negated at least two deskew delays before ACK is asserted
                // on the last byte of extended messages such as SDTR and WDTR, otherwise
                // the target goes to BUS FREE (SCSI-2 6.2.1). REQ is asserted here.
                scsiHostPhySetATN(false);
                delayMicroseconds(1);
            }

            // If the target asks for more than we have, send NO OPERATION.
            // Note that target may switch to MESSAGE_IN earlier than the end of our messages.
            uint8_t msg = (msgOutSent < msgOutLen) ? msgOut[msgOutSent] : MSG_NO_OPERATION;
            msgOutSent++;
            scsiHostWrite(&msg, 1);
        }
        else if (phase == COMMAND)
        {
            scsiHostWrite(command, sizeof(command));
        }
        else if (phase == STATUS)
        {
            uint8_t tmp = -1;
            scsiHostRead(&tmp, 1);
            status = tmp;
            dbgmsg("------ STATUS: ", tmp);
        }
    }

    scsiHostWaitBusFree();

    return status;
}

bool scsiInitiatorTestSupportsRead10(int target_id, uint32_t sectorsize)
{
    if (ini_haskey("SCSI", "InitiatorUseRead10", CONFIGFILE))
    {
        return ini_getbool("SCSI", "InitiatorUseRead10", false, CONFIGFILE);
    }

    uint8_t command[10] = {0x28, 0x00, 0, 0, 0, 0, 0, 0, 1, 0}; // READ10, LBA 0, 1 sector
    int status = scsiInitiatorRunCommand(target_id, command, sizeof(command),
        scsiDev.data, sectorsize, NULL, 0);

    if (status == 0)
    {
        dbgmsg("Target supports READ10 command");
        return true;
    }
    else
    {
        dbgmsg("Target does not support READ10 command");
        return false;
    }
}

bool scsiInitiatorReadCapacity(int target_id, uint32_t *sectorcount, uint32_t *sectorsize)
{
    uint8_t command[10] = {0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t response[8] = {0};
    int status = scsiInitiatorRunCommand(target_id,
                                         command, sizeof(command),
                                         response, sizeof(response),
                                         NULL, 0);

    if (status == 0)
    {
        *sectorcount = ((uint32_t)response[0] << 24)
                    | ((uint32_t)response[1] << 16)
                    | ((uint32_t)response[2] <<  8)
                    | ((uint32_t)response[3] <<  0);

        *sectorcount += 1; // SCSI reports last sector address

        *sectorsize = ((uint32_t)response[4] << 24)
                    | ((uint32_t)response[5] << 16)
                    | ((uint32_t)response[6] <<  8)
                    | ((uint32_t)response[7] <<  0);

        return true;
    }
    else if (status == 2)
    {
        uint8_t sense_key;
        scsiRequestSense(target_id, &sense_key);
        scsiLogInitiatorCommandFailure("READ CAPACITY", target_id, status, sense_key);
        return false;
    }
    else
    {
        *sectorcount = *sectorsize = 0;
        return false;
    }
}

// Execute REQUEST SENSE command to get more information about error status
bool scsiRequestSense(int target_id, uint8_t *sense_key, uint8_t *sense_asc, uint8_t *sense_ascq)
{
    uint8_t command[6] = {0x03, 0, 0, 0, 18, 0};
    uint8_t response[18] = {0};

    int status = scsiInitiatorRunCommand(target_id,
                                         command, sizeof(command),
                                         response, sizeof(response),
                                         NULL, 0);

    dbgmsg("RequestSense response: ", bytearray(response, 18),
        " sense_key ", (int)(response[2] & 0xF),
        " asc ", response[12], " ascq ", response[13]);

    if (sense_key) *sense_key = response[2] & 0xF;
    if (sense_asc) *sense_asc = response[12];
    if (sense_ascq) *sense_ascq = response[13];

    return status == 0;
}

// Execute UNIT START STOP command to load/unload media
bool scsiStartStopUnit(int target_id, bool start)
{
    uint8_t command[6] = {0x1B, 0x1, 0, 0, 0, 0};
    uint8_t response[4] = {0};

    if (start)
    {
        command[4] |= 1; // Start
        command[1] = 0;  // Immediate
    }
    else // stop
    {
        if(g_initiator_state.eject_when_done)
        {
            logmsg("Ejecting media on SCSI ID: ", target_id);
            g_initiator_state.removable_count[g_initiator_state.target_id]++;
            command[4] = 0b00000010; // eject(6), stop(7).
        }
    }

    uint32_t timeout = 60000; // Some drives can take long to initialize
    int status = scsiInitiatorRunCommand(target_id,
                                         command, sizeof(command),
                                         response, sizeof(response),
                                         NULL, 0, false, timeout);

    if (status == 2)
    {
        uint8_t sense_key;
        scsiRequestSense(target_id, &sense_key);
        scsiLogInitiatorCommandFailure("START STOP UNIT", target_id, status, sense_key);

        if (sense_key == NOT_READY)
        {
            dbgmsg("--- Device reports NOT_READY, running STOP to attempt restart");
            // Some devices will only leave NOT_READY state after they have been
            // commanded to stop state first.
            delay(1000);
            uint8_t cmd_stop[6] = {0x1B, 0x1, 0, 0, 0, 0};
            scsiInitiatorRunCommand(target_id,
                                    cmd_stop, sizeof(cmd_stop),
                                    response, sizeof(response),
                                    NULL, 0);
        }
    }

    return status == 0;
}

// Execute INQUIRY command
bool scsiInquiry(int target_id, uint8_t inquiry_data[36])
{
    uint8_t command[6] = {0x12, 0, 0, 0, 36, 0};
    int status = scsiInitiatorRunCommand(target_id,
                                         command, sizeof(command),
                                         inquiry_data, 36,
                                         NULL, 0);
    return status == 0;
}

// Execute TEST UNIT READY command and handle unit attention state
bool scsiTestUnitReady(int target_id)
{
    for (int retries = 0; retries < 2; retries++)
    {
        uint8_t command[6] = {0x00, 0, 0, 0, 0, 0};
        int status = scsiInitiatorRunCommand(target_id,
                                            command, sizeof(command),
                                            NULL, 0,
                                            NULL, 0);

        if (status == 0)
        {
            return true;
        }
        else if (status == -1)
        {
            // No response to select
            return false;
        }
        else if (status == 2)
        {
            uint8_t sense_key;
            scsiRequestSense(target_id, &sense_key);

            if (sense_key == UNIT_ATTENTION)
            {
                uint8_t inquiry[36];
                dbgmsg("Target ", target_id, " reports UNIT_ATTENTION, running INQUIRY");
                scsiInquiry(target_id, inquiry);
            }
            else if (sense_key == NOT_READY)
            {
                dbgmsg("Target ", target_id, " reports NOT_READY, running STARTSTOPUNIT");
                scsiStartStopUnit(target_id, true);
            }
        }
        else
        {
            dbgmsg("Target ", target_id, " TEST UNIT READY response: ", status);
        }
    }

    return false;
}

bool scsiInitiatorResetBusConfig(int target_id)
{
    uint8_t msgOut[] = {0x80, // Identify
        0x01, 0x03, 0x01, 0x00, 0x00, // Disable synchronous mode
        0x01, 0x02, 0x03, 0x00  // 8-bit mode
    };

    g_initiator_state.targetBusWidth[target_id] = 0;
    scsiInitiatorSetSyncAgreement(target_id, 0, 0);

    int status = scsiInitiatorMessage(target_id, msgOut, sizeof(msgOut), nullptr, 0, nullptr);
    return status == 0;
}

#if !defined(PLATFORM_MAX_BUS_WIDTH) || PLATFORM_MAX_BUS_WIDTH == 0
bool scsiInitiatorSetBusWidth(int target_id, int busWidth)
{
    return false;
}
#else
bool scsiInitiatorSetBusWidth(int target_id, int busWidth)
{
    uint8_t msgOut[] = {0x80, // Identify
        0x01, 0x02, 0x03, (uint8_t)busWidth  // Bus width
    };

    uint8_t msgIn[16] = {0};
    size_t msgInLen = 0;

    // A target that accepts WDTR resets its synchronous agreement (SCSI-2 6.6.23)
    scsiInitiatorSetSyncAgreement(target_id, 0, 0);

    dbgmsg("---- Negotiating bus width = ", (uint8_t)busWidth);
    int status = scsiInitiatorMessage(target_id, msgOut, sizeof(msgOut), msgIn, sizeof(msgIn), &msgInLen);
    if (status != 0)
    {
        scsiInitiatorResetBusConfig(target_id);
        return false;
    }

    // Parse response message
    int agreedMode = -1;
    size_t parsed = 0;
    while (parsed < msgInLen)
    {
        uint8_t msgByte = msgIn[parsed++];
        if (msgByte == 0x01)
        {
            // Extended message
            uint8_t extLen = msgIn[parsed++];
            uint8_t *extMsg = &msgIn[parsed];
            parsed += extLen;

            if (extMsg[0] == 0x03)
            {
                dbgmsg("-- Target bus width response: ", extMsg[1]);
                agreedMode = extMsg[1];
            }
        }
        else if ((msgByte & 0xF0) == 0x20)
        {
            // Two-byte message, ignore
            parsed++;
        }
    }

    if (agreedMode < 0)
    {
        logmsg("-- Target did not respond to bus width negotiation, reverting to 8-bit");
        scsiInitiatorResetBusConfig(target_id);
        return false;
    }
    else if (agreedMode == busWidth)
    {
        dbgmsg("-- Negotiated bus width ", 8 << busWidth, " bits, testing with Inquiry command");
        g_initiator_state.targetBusWidth[target_id] = busWidth;
        uint8_t inquiryData[36];
        if (!scsiInquiry(target_id, inquiryData))
        {
            logmsg("-- Bus width test failed, reverting to 8-bit");
            scsiInitiatorResetBusConfig(target_id);
            return false;
        }
        else
        {
            logmsg("-- Successfully negotiated ", 8 << busWidth, " bit bus mode");
            return true;
        }
    }
    else
    {
        logmsg("-- Target refused wide bus request, reverting to 8-bit");
        scsiInitiatorResetBusConfig(target_id);
        return false;
    }
}
#endif

// Exchange SYNCHRONOUS DATA TRANSFER REQUEST messages with target (SCSI-2 6.6.21).
// Returns true if the target agreed to synchronous transfers, and the agreed
// transfer period factor and REQ/ACK offset that both sides must respect.
static bool scsiInitiatorExchangeSDTR(int target_id, int syncPeriod, int syncOffset,
                                      int *agreedPeriod, int *agreedOffset)
{
    uint8_t msgOut[] = {0x80, // Identify
        0x01, 0x03, 0x01, (uint8_t)syncPeriod, (uint8_t)syncOffset // SDTR
    };

    uint8_t msgIn[16] = {0};
    size_t msgInLen = 0;

    *agreedPeriod = 0;
    *agreedOffset = 0;

    int status = scsiInitiatorMessage(target_id, msgOut, sizeof(msgOut), msgIn, sizeof(msgIn), &msgInLen);
    if (status != 0)
    {
        logmsg("-- SDTR message exchange failed with status ", status);
        return false;
    }

    // Parse response messages
    int respPeriod = -1;
    int respOffset = -1;
    bool rejected = false;
    size_t parsed = 0;
    while (parsed < msgInLen)
    {
        uint8_t msgByte = msgIn[parsed++];
        if (msgByte == 0x01)
        {
            // Extended message
            if (parsed >= msgInLen) break;
            uint8_t extLen = msgIn[parsed++];
            if (parsed + extLen > msgInLen) break;
            const uint8_t *extMsg = &msgIn[parsed];
            parsed += extLen;

            if (extLen == 3 && extMsg[0] == 0x01)
            {
                respPeriod = extMsg[1];
                respOffset = extMsg[2];
                dbgmsg("-- Target SDTR response: period ", respPeriod, ", offset ", respOffset);
            }
        }
        else if (msgByte == 0x07)
        {
            // MESSAGE REJECT
            rejected = true;
        }
        else if ((msgByte & 0xF0) == 0x20)
        {
            // Two-byte message, ignore
            parsed++;
        }
    }

    if (rejected)
    {
        logmsg("-- Target rejected synchronous transfer request");
        return false;
    }
    else if (respPeriod < 0)
    {
        logmsg("-- Target did not respond to synchronous transfer request");
        return false;
    }
    else if (respOffset == 0 || respPeriod == 0)
    {
        logmsg("-- Target requested asynchronous transfers");
        return false;
    }

    // Each device transmits with a period equal or greater and an offset equal or
    // less than what the other one requested. The target should only ever increase
    // the period and decrease the offset in its response, but don't rely on it.
    *agreedPeriod = (respPeriod > syncPeriod) ? respPeriod : syncPeriod;
    *agreedOffset = (respOffset < syncOffset) ? respOffset : syncOffset;
    return true;
}

// Return target to asynchronous transfers
static void scsiInitiatorResetSync(int target_id)
{
    uint8_t msgOut[] = {0x80, // Identify
        0x01, 0x03, 0x01, 0x00, 0x00 // SDTR with offset 0
    };

    scsiInitiatorSetSyncAgreement(target_id, 0, 0);
    scsiInitiatorMessage(target_id, msgOut, sizeof(msgOut), nullptr, 0, nullptr);
}

bool scsiInitiatorNegotiateSync(int target_id)
{
    int maxOffset = scsiHostPhyMaxSyncOffset();
    int maxPeriod = scsiInitiatorMinSyncPeriod();

    if (maxPeriod == 0)
    {
        dbgmsg("-- Synchronous transfers disabled, using asynchronous transfers");
        return false;
    }

    // Check if target supports synchronous transfers, and get reference data for
    // testing them. The reference data must be read with asynchronous transfers,
    // also if the target has started a synchronous negotiation itself.
    if (g_initiator_state.targetSyncPeriod[target_id] > 0)
    {
        scsiInitiatorResetSync(target_id);
    }

    uint8_t *inquiryRef = g_initiator_state.inquiryRef[target_id];
    g_initiator_state.inquiryRefValid[target_id] = false;
    if (!scsiInquiry(target_id, inquiryRef))
    {
        dbgmsg("-- INQUIRY failed, not negotiating synchronous transfers");
        return false;
    }
    g_initiator_state.inquiryRefValid[target_id] = true;

    if (!(inquiryRef[7] & 0x10))
    {
        logmsg("-- Target does not report synchronous transfer support, using asynchronous transfers");
        return false;
    }

    // Transfer period factors from fastest to slowest:
    // 12 = 50 ns (20 MT/s), 25 = 100 ns (10 MT/s), 50 = 200 ns (5 MT/s)
    // If the test at one speed fails, try the next slower one before
    // reverting to asynchronous transfers.
    static const int syncPeriods[] = {12, 25, 50};

    for (int syncPeriod : syncPeriods)
    {
        if (syncPeriod < maxPeriod) continue;

        dbgmsg("---- Negotiating synchronous transfers, period ", scsiInitiatorSyncPeriodNs(syncPeriod),
               " ns, REQ/ACK offset ", maxOffset);

        int agreedPeriod, agreedOffset;
        if (!scsiInitiatorExchangeSDTR(target_id, syncPeriod, maxOffset, &agreedPeriod, &agreedOffset))
        {
            logmsg("-- Using asynchronous transfers");
            return false;
        }

        // Transfer rate in MT/s
        int agreedRate = 1000 / scsiInitiatorSyncPeriodNs(agreedPeriod);

        scsiInitiatorSetSyncAgreement(target_id, agreedPeriod, agreedOffset);

        // Test that data comes through correctly in synchronous mode
        if (scsiInitiatorTestSyncAgreement(target_id))
        {
            g_initiator_state.targetSyncVerified[target_id] = true;

            int periodNs = scsiInitiatorSyncPeriodNs(agreedPeriod);
            int busBytes = 1 << g_initiator_state.targetBusWidth[target_id];
            logmsg("-- Negotiated synchronous transfers: ", agreedRate, scsiInitiatorSyncRateName(agreedRate),
                   ", up to ", (busBytes * 1000 + periodNs / 2) / periodNs, " MB/s on ", 8 * busBytes, "-bit bus");
            return true;
        }

        scsiInitiatorResetSync(target_id);

        // Continue from the next speed slower than what was tested
        maxPeriod = agreedPeriod + 1;
        if (maxPeriod > syncPeriods[sizeof(syncPeriods) / sizeof(syncPeriods[0]) - 1])
        {
            logmsg("-- Synchronous transfer test at ", agreedRate, scsiInitiatorSyncRateName(agreedRate),
                   " failed, reverting to asynchronous transfers");
            return false;
        }
        logmsg("-- Synchronous transfer test at ", agreedRate, scsiInitiatorSyncRateName(agreedRate),
               " failed, trying a slower speed");
    }

    logmsg("-- Using asynchronous transfers");
    return false;
}

// This uses callbacks to run SD and SCSI transfers in parallel
static struct {
    uint32_t bytes_sd; // Number of bytes that have been transferred on SD card side
    uint32_t bytes_sd_scheduled; // Number of bytes scheduled for transfer on SD card side
    uint32_t bytes_scsi; // Number of bytes that have been scheduled for transfer on SCSI side
    uint32_t bytes_scsi_done; // Number of bytes that have been transferred on SCSI side

    uint32_t bytes_per_sector;
    bool all_ok;
} g_initiator_transfer;

static void initiatorReadSDCallback(uint32_t bytes_complete)
{
    if (g_initiator_transfer.bytes_scsi_done < g_initiator_transfer.bytes_scsi)
    {
        // How many bytes remaining in the transfer?
        uint32_t remain = g_initiator_transfer.bytes_scsi - g_initiator_transfer.bytes_scsi_done;
        uint32_t len = remain;

        // Limit maximum amount of data transferred at one go, to give enough callbacks to SD driver.
        // Select the limit based on total bytes in the transfer.
        // Transfer size is reduced towards the end of transfer to reduce the dead time between
        // end of SCSI transfer and the SD write completing.
        uint32_t limit = g_initiator_transfer.bytes_scsi / 8;
        uint32_t bytesPerSector = g_initiator_transfer.bytes_per_sector;
        uint32_t bufsize = sizeof(scsiDev.data);
        if (limit < PLATFORM_OPTIMAL_MIN_SD_WRITE_SIZE) limit = PLATFORM_OPTIMAL_MIN_SD_WRITE_SIZE;
        if (limit > PLATFORM_OPTIMAL_MAX_SD_WRITE_SIZE) limit = PLATFORM_OPTIMAL_MAX_SD_WRITE_SIZE;
        // Read at most half the buffer at a time, so that the SD card can write
        // one half while the SCSI bus fills the other.
        if (limit > bufsize / 2) limit = bufsize / 2;
        if (limit > len) limit = PLATFORM_OPTIMAL_LAST_SD_WRITE_SIZE;
        if (limit < bytesPerSector) limit = bytesPerSector;

        if (len > limit)
        {
            len = limit;
        }

        // Split read so that it doesn't wrap around buffer edge
        uint32_t start = (g_initiator_transfer.bytes_scsi_done % bufsize);
        if (start + len > bufsize)
            len = bufsize - start;

        // Don't overwrite data that has not yet been written to SD card
        uint32_t sd_ready_cnt = g_initiator_transfer.bytes_sd + bytes_complete;
        if (g_initiator_transfer.bytes_scsi_done + len > sd_ready_cnt + bufsize)
            len = sd_ready_cnt + bufsize - g_initiator_transfer.bytes_scsi_done;

        if (sd_ready_cnt == g_initiator_transfer.bytes_sd_scheduled &&
            g_initiator_transfer.bytes_sd_scheduled + bytesPerSector <= g_initiator_transfer.bytes_scsi_done)
        {
            // Current SD transfer is complete, it is better we return now and offer a chance for the next
            // transfer to begin.
            return;
        }

        // Keep transfers a multiple of sector size.
        if (remain >= bytesPerSector && len % bytesPerSector != 0)
        {
            len -= len % bytesPerSector;
        }

        if (len == 0)
            return;

        // dbgmsg("SCSI read ", (int)start, " + ", (int)len, ", sd ready cnt ", (int)sd_ready_cnt, " ", (int)bytes_complete, ", scsi done ", (int)g_initiator_transfer.bytes_scsi_done);
        scsiHostSetBusWidth(g_initiator_state.targetBusWidth[g_initiator_state.target_id]);
        uint32_t read_start = micros();
        uint32_t rxcount = scsiHostRead(&scsiDev.data[start], len);
        g_initiator_transfer_scsi_us += micros() - read_start;
        scsiHostSetBusWidth(0);
        if (rxcount != len)
        {
            logmsg("Read failed at byte ", (int)g_initiator_transfer.bytes_scsi_done);
            g_initiator_transfer.all_ok = false;
        }
        g_initiator_transfer.bytes_scsi_done += len;
    }
}

static void scsiInitiatorWriteDataToSd(FsFile &file, bool use_callback)
{
    // Figure out longest continuous block in buffer
    uint32_t bufsize = sizeof(scsiDev.data);
    uint32_t start = g_initiator_transfer.bytes_sd % bufsize;
    uint32_t len = g_initiator_transfer.bytes_scsi_done - g_initiator_transfer.bytes_sd;
    if (start + len > bufsize) len = bufsize - start;


    // Try to do writes in multiples that align to both SCSI sectors and SD card sectors.
    // SD cards use 512-byte sectors, so writes should be 512-byte aligned for performance.
    // LCM(512, 520) = 33280 bytes = 64 SCSI sectors = 65 SD sectors.
    uint32_t lcm_alignment = g_initiator_state.lcm_scsi_vs_sd_sectorsize;
    uint32_t sectorsize = g_initiator_state.sectorsize;
    if (sectorsize == SD_SECTOR_SIZE)
    {
        if (len >= SD_SECTOR_SIZE) {
            len &= ~(SD_SECTOR_SIZE - 1);
        }
    }
    else if (lcm_alignment > 0 && len >= lcm_alignment)
    {
        len -= len % lcm_alignment;
    }
    else if (len >= sectorsize)
    {
        // not enough for LCM alignment, but write complete sectors
        len -= len % sectorsize;
    }

    // Start writing to SD card and simultaneously reading more from SCSI bus
    uint8_t *buf = &scsiDev.data[start];
    // dbgmsg("SD write ", (int)start, " + ", (int)len);

    if (use_callback)
    {
        platform_set_sd_callback(&initiatorReadSDCallback, buf);
    }

    g_initiator_transfer.bytes_sd_scheduled = g_initiator_transfer.bytes_sd + len;
    if (file.write(buf, len) != len)
    {
        logmsg("scsiInitiatorReadDataToFile: SD card write failed");
        g_initiator_transfer.all_ok = false;
    }
    platform_set_sd_callback(NULL, NULL);
    g_initiator_transfer.bytes_sd += len;
}

bool scsiInitiatorReadDataToFile(int target_id, uint32_t start_sector, uint32_t sectorcount, uint32_t sectorsize,
                                 FsFile &file)
{
    int status = -1;

    // Read6 command supports 21 bit LBA - max of 0x1FFFFF
    // ref: https://www.seagate.com/files/staticfiles/support/docs/manual/Interface%20manuals/100293068j.pdf pg 134
    bool fits_read6 = (start_sector < 0x1FFFFF && sectorcount <= 256);
    if (!g_initiator_state.use_read10 && fits_read6)
    {
        // Use READ6 command for compatibility with old SCSI1 drives
        // Note that even with SCSI1 drives we have no choice but to use READ10 if the drive
        // size is larger than 1 GB, as the sector number wouldn't fit in the command.
        uint8_t command[6] = {0x08,
            (uint8_t)(start_sector >> 16),
            (uint8_t)(start_sector >> 8),
            (uint8_t)start_sector,
            (uint8_t)sectorcount,
            0x00
        };

        // Start executing command, return in data phase
        status = scsiInitiatorRunCommand(target_id, command, sizeof(command), NULL, 0, NULL, 0, true);
    }
    else
    {
        // Use READ10 command for larger number of blocks
        uint8_t command[10] = {0x28, 0x00,
            (uint8_t)(start_sector >> 24), (uint8_t)(start_sector >> 16),
            (uint8_t)(start_sector >> 8), (uint8_t)start_sector,
            0x00,
            (uint8_t)(sectorcount >> 8), (uint8_t)(sectorcount),
            0x00
        };

        // Start executing command, return in data phase
        status = scsiInitiatorRunCommand(target_id, command, sizeof(command), NULL, 0, NULL, 0, true);
    }


    if (status != 0)
    {
        uint8_t sense_key;
        scsiRequestSense(target_id, &sense_key);

        scsiLogInitiatorCommandFailure("scsiInitiatorReadDataToFile command phase", target_id, status, sense_key);
        scsiHostPhyRelease();
        return false;
    }

    SCSI_PHASE phase;

    g_initiator_transfer.bytes_scsi = sectorcount * sectorsize;
    g_initiator_transfer.bytes_per_sector = sectorsize;
    g_initiator_transfer.bytes_sd = 0;
    g_initiator_transfer.bytes_sd_scheduled = 0;
    g_initiator_transfer.bytes_scsi_done = 0;
    g_initiator_transfer.all_ok = true;
    g_initiator_transfer_scsi_us = 0;

    while (true)
    {
        platform_poll();

        phase = (SCSI_PHASE)scsiHostPhyGetPhase();
        if (phase != DATA_IN && phase != BUS_BUSY)
        {
            break;
        }

        // Read next block from SCSI bus if buffer empty
        if (g_initiator_transfer.bytes_sd == g_initiator_transfer.bytes_scsi_done)
        {
            initiatorReadSDCallback(0);
        }
        else
        {
            // Write data to SD card and simultaneously read more from SCSI
            scsiInitiatorUpdateLed();
            scsiInitiatorWriteDataToSd(file, true);
        }
    }

    // Write any remaining buffered data
    while (g_initiator_transfer.bytes_sd < g_initiator_transfer.bytes_scsi_done)
    {
        platform_poll();
        scsiInitiatorWriteDataToSd(file, false);
    }

    if (g_initiator_transfer.bytes_sd != g_initiator_transfer.bytes_scsi)
    {
        logmsg("SCSI read from sector ", (int)start_sector, " was incomplete: expected ",
             (int)g_initiator_transfer.bytes_scsi, " got ", (int)g_initiator_transfer.bytes_sd, " bytes");
        g_initiator_transfer.all_ok = false;
    }

    while ((phase = (SCSI_PHASE)scsiHostPhyGetPhase()) != BUS_FREE)
    {
        platform_poll();

        if (phase == MESSAGE_IN)
        {
            uint8_t msg = 0;
            scsiHostRead(&msg, 1);

            if (msg == MSG_COMMAND_COMPLETE)
            {
                break;
            }
        }
        else if (phase == MESSAGE_OUT)
        {
            uint8_t identify_msg = 0x80;
            scsiHostWrite(&identify_msg, 1);
        }
        else if (phase == STATUS)
        {
            uint8_t tmp = 0;
            scsiHostRead(&tmp, 1);
            status = tmp;
            dbgmsg("------ STATUS: ", tmp);
        }
    }

    scsiHostWaitBusFree();

    if (!g_initiator_transfer.all_ok)
    {
        dbgmsg("scsiInitiatorReadDataToFile: Incomplete transfer");
        return false;
    }
    else if (status == 2)
    {
        uint8_t sense_key;
        scsiRequestSense(target_id, &sense_key);

        if (sense_key == RECOVERED_ERROR)
        {
            dbgmsg("scsiInitiatorReadDataToFile: RECOVERED_ERROR at ", (int)start_sector);
            return true;
        }
        else if (sense_key == UNIT_ATTENTION)
        {
            dbgmsg("scsiInitiatorReadDataToFile: UNIT_ATTENTION");
            return true;
        }
        else
        {
            scsiLogInitiatorCommandFailure("scsiInitiatorReadDataToFile data phase", target_id, status, sense_key);
            return false;
        }
    }
    else
    {
        return status == 0;
    }
}


#endif
