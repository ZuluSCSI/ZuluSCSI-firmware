/** 
 * ZuluSCSI™ - Copyright (c) 2022-2026 Rabbit Hole Computing™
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

#include "scsiHostPhy.h"
#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_log_trace.h"
#include "scsi_accel_host.h"
#include <assert.h>
#include <string.h>

#include <scsi2sd.h>
extern "C" {
#include <scsi.h>
}

volatile int g_scsiHostPhyReset;
int g_scsiHostBusWidth;
static uint32_t g_scsiHostPhyResetCount;

uint32_t scsiHostPhyResetCount(void)
{
    return g_scsiHostPhyResetCount;
}

#ifndef PLATFORM_HAS_INITIATOR_MODE

// Dummy functions for platforms without hardware support for
// SCSI initiator mode.
void scsiHostPhyReset(void) {}
bool scsiHostPhySelect(int target_id) { return false; }
int scsiHostPhyGetPhase() { return 0; }
bool scsiHostRequestWaiting() { return false; }
uint32_t scsiHostWrite(const uint8_t *data, uint32_t count) { return 0; }
uint32_t scsiHostRead(uint8_t *data, uint32_t count) { return 0; }
uint32_t scsiHostReadMessageByteWithATN(uint8_t *data) { return 0; }
void scsiHostPhyRelease();
int scsiHostPhyMaxSyncOffset() { return 0; }
void scsiHostPhySetSyncAgreement(int target_id, int syncPeriod, int syncOffset) {}

#else

// Synchronous transfer agreements negotiated with each target.
// Bus reset returns all targets to asynchronous mode.
static struct {
    uint8_t period;
    uint8_t offset;
} g_scsiHostSyncAgreement[S2S_MAX_TARGETS];

// With synchronous transfers, the bus has to be idle this long before checking
// for bus free, see scsiHostPhyGetPhase().
#define SCSIHOST_SYNC_BUS_FREE_CHECK_US 500000

// Last time the target was seen on line, for detecting bus free
static absolute_time_t g_scsiHostLastOnlineTime;

// Does the currently selected target use synchronous data phases?
static bool g_scsiHostSyncActive;

// Target that is currently selected, -1 if none
static int g_scsiHostSelectedTarget = -1;

static void scsiHostSyncStop()
{
    g_scsiHostSyncActive = false;
    scsi_accel_host_set_sync_mode(0, 0);
}

// In synchronous mode, the target can send REQ pulses as soon as it enters a data phase.
// Restart REQ capture before negating ACK on each asynchronous transfer, so that pulses
// in the following phase are not missed, and those from this transfer are discarded.
static inline void scsiHostSyncRearm()
{
    if (g_scsiHostSyncActive)
    {
        scsi_accel_host_sync_arm();
    }
}

// Release bus and pulse RST signal, initialize PHY to host mode.
void scsiHostPhyReset(void)
{
    SCSI_RELEASE_OUTPUTS();
    SCSI_ENABLE_INITIATOR();

    g_scsiHostSyncActive = false;
    g_scsiHostSelectedTarget = -1;
    memset(g_scsiHostSyncAgreement, 0, sizeof(g_scsiHostSyncAgreement));
    scsi_accel_host_init();

    SCSI_OUT(RST, 1);
    delay(2);
    SCSI_OUT(RST, 0);
    delay(250);
    g_scsiHostPhyReset = false;
    g_scsiHostPhyResetCount++;
}

// Check that BSY goes inactive when nobody drives it.
//
// Without termination nothing pulls the bus lines up, and BSY stays active after it
// has been released. That looks like a target answering to selection, and one that never
// goes to BUS FREE, so commands would wait until the watchdog resets the bus.
static bool scsiHostCheckBSYReleases()
{
    static bool warned = false;

    // Drive the line first, an undriven line can be at either level
    SCSI_OUT(BSY, 1);
    delayMicroseconds(1);
    SCSI_OUT(BSY, 0);
    delayMicroseconds(5); // Takes well under 1 us on a terminated bus

    if (!SCSI_IN(BSY))
    {
        warned = false;
        return true;
    }

    if (!warned)
    {
        warned = true;
        logmsg("WARNING: SCSI BSY signal is stuck active, cannot select any device. Check SCSI termination and cabling");
    }
    return false;
}

// Select a device and an initiator, ids 0-7.
// Returns true if the target answers to selection request.
bool scsiHostPhySelect(int target_id, uint8_t initiator_id)
{
    // Command phase always happens in 8-bit mode
    scsiHostSetBusWidth(0);
    scsiHostSyncStop();

    if (!scsiHostCheckBSYReleases())
    {
        SCSI_RELEASE_OUTPUTS();
        return false;
    }

    // We can't write individual data bus bits, so use a bit modified
    // arbitration scheme. We always yield to any other initiator on
    // the bus.
    scsiLogInitiatorPhaseChange(BUS_BUSY);
    SCSI_OUT(BSY, 1);
    for (int wait = 0; wait < 10; wait++)
    {
        delayMicroseconds(1);
#ifdef ZULUSCSI_WIDE
        if (SCSI_IN_DATA() == 0)
        {
#else
        if (SCSI_IN_DATA() != 0)
        {
#endif
            dbgmsg("scsiHostPhySelect: bus is busy");
            scsiLogInitiatorPhaseChange(BUS_FREE);
            SCSI_RELEASE_OUTPUTS();
            return false;
        }
    }

    // Selection phase
    scsiLogInitiatorPhaseChange(SELECTION);
    dbgmsg("------ SELECTING ", target_id, " with initiator ID ", (int)initiator_id);
    SCSI_OUT(SEL, 1);
    delayMicroseconds(5);
    SCSI_OUT_DATA((1 << target_id) | (1 << initiator_id));
    delayMicroseconds(5);
    SCSI_OUT(BSY, 0);

    // Wait for target to respond
    for (int wait = 0; wait < 2500; wait++)
    {
        delayMicroseconds(100);
        if (SCSI_IN(BSY))
        {
            break;
        }
    }

    if (!SCSI_IN(BSY))
    {
        // No response
        SCSI_RELEASE_OUTPUTS();
        return false;
    }

    // We need to assert OUT_BSY to enable IO buffer U105 to read status signals.
    SCSI_RELEASE_DATA_REQ();
    SCSI_OUT(BSY, 1);
    SCSI_OUT(SEL, 0);
    g_scsiHostLastOnlineTime = get_absolute_time();
    g_scsiHostSelectedTarget = target_id;

    // Data phases with this target use the negotiated transfer agreement.
    // A data phase can only follow some other phase, and REQ capture is
    // started at the end of each asynchronous transfer.
    if (target_id >= 0 && target_id < S2S_MAX_TARGETS && g_scsiHostSyncAgreement[target_id].offset > 0)
    {
        scsi_accel_host_set_sync_mode(g_scsiHostSyncAgreement[target_id].period,
                                      g_scsiHostSyncAgreement[target_id].offset);
        g_scsiHostSyncActive = true;
    }

    return true;
}

void scsiHostPhySetATN(bool atn)
{
    SCSI_OUT(ATN, atn);
}

int scsiHostPhyMaxSyncOffset()
{
    return SCSI_HOST_MAX_SYNC_OFFSET;
}

void scsiHostPhySetSyncAgreement(int target_id, int syncPeriod, int syncOffset)
{
    if (target_id < 0 || target_id >= S2S_MAX_TARGETS) return;

    if (syncPeriod <= 0 || syncPeriod > 255 || syncOffset <= 0)
    {
        syncPeriod = 0;
        syncOffset = 0;
    }
    else if (syncOffset > SCSI_HOST_MAX_SYNC_OFFSET)
    {
        syncOffset = SCSI_HOST_MAX_SYNC_OFFSET;
    }

    g_scsiHostSyncAgreement[target_id].period = syncPeriod;
    g_scsiHostSyncAgreement[target_id].offset = syncOffset;

    // An agreement made by messages while the target is selected applies to
    // the data phases of the same connection. REQ capture is started by the
    // asynchronous transfer of the last message byte.
    if (target_id == g_scsiHostSelectedTarget)
    {
        if (syncOffset > 0)
        {
            scsi_accel_host_set_sync_mode(syncPeriod, syncOffset);
            g_scsiHostSyncActive = true;
        }
        else
        {
            scsiHostSyncStop();
        }
    }
}

void scsiHostSetBusWidth(int busWidth)
{
#ifdef ZULUSCSI_WIDE
    g_scsiHostBusWidth = busWidth;
#else
    assert(busWidth == 0);
#endif
}

// Read the current communication phase as signaled by the target
int scsiHostPhyGetPhase()
{
    if (g_scsiHostPhyReset)
    {
        // Reset request from watchdog timer
        scsiHostPhyRelease();
        return BUS_FREE;
    }

    // In synchronous data phases REQ is a short pulse, and once the target has sent
    // REQ/ACK offset pulses it keeps REQ negated until it gets ACKs. Pulses that have
    // been captured but not yet processed count as REQ being asserted.
    //
    // REQ must be checked before the phase signals are read. The target changes
    // them before asserting REQ and keeps them until it gets an ACK, so after REQ
    // they are stable. Otherwise a REQ pulse that comes after reading them would
    // confirm signals read in the middle of a phase change, such as C/D already
    // negated and I/O not yet asserted between COMMAND and DATA IN, read as DATA OUT.
    bool req_in = SCSI_IN(REQ);
    if (!req_in && g_scsiHostSyncActive && scsi_accel_host_sync_req_pending())
    {
        req_in = true;
    }

    int phase = 0;
    if (SCSI_IN(CD)) phase |= __scsiphase_cd;
    if (SCSI_IN(IO)) phase |= __scsiphase_io;
    if (SCSI_IN(MSG)) phase |= __scsiphase_msg;

    if (phase == 0 && req_in && g_scsiHostSyncActive)
    {
        // Target is clearly still on line in DATA OUT phase.
        // Avoid the BSY check below, as disabling the status input buffer
        // could make the REQ capture miss or double count pulses.
        g_scsiHostLastOnlineTime = get_absolute_time();
    }
    else if (phase == 0 && absolute_time_diff_us(g_scsiHostLastOnlineTime, get_absolute_time()) >
                           (g_scsiHostSyncActive ? SCSIHOST_SYNC_BUS_FREE_CHECK_US : 100))
    {
        // Disabling the status input buffer makes REQ read as asserted, which the
        // REQ capture would count as a synchronous REQ pulse. That made the target
        // seem to be in DATA OUT phase while it was still processing a command.
        // Pause the capture until the buffer is enabled again.
        //
        // REQ pulses that the target sends during the pause are lost, and the
        // transfer would then hang. With synchronous transfers the check is only
        // done after the bus has been idle for long, so that it does not happen
        // while the target is processing a command or seeking.
        bool syncPaused = g_scsiHostSyncActive && scsi_accel_host_sync_pause();

        // Disable OUT_BSY for a short time to see if the target is still on line
        SCSI_OUT(BSY, 0);
        delayMicroseconds(1);

        if (!SCSI_IN(BSY))
        {
            scsiLogInitiatorPhaseChange(BUS_FREE);
            return BUS_FREE;
        }

        // Still online, re-enable OUT_BSY to enable IO buffers
        SCSI_OUT(BSY, 1);
        g_scsiHostLastOnlineTime = get_absolute_time();

        if (syncPaused)
        {
            delayMicroseconds(1);
            scsi_accel_host_sync_resume();
        }
    }
    else if (phase != 0)
    {
        g_scsiHostLastOnlineTime = get_absolute_time();
    }

    if (!req_in)
    {
        // Don't act on phase changes until target asserts request signal.
        // This filters out any spurious changes on control signals.
        return BUS_BUSY;
    }
    else
    {
        scsiLogInitiatorPhaseChange(phase);
        return phase;
    }
}

bool scsiHostRequestWaiting()
{
    return SCSI_IN(REQ) || (g_scsiHostSyncActive && scsi_accel_host_sync_req_pending());
}

// Blocking data transfer
#define SCSIHOST_WAIT_ACTIVE(pin) \
  if (!SCSI_IN(pin)) { \
    if (!SCSI_IN(pin)) { \
      while(!SCSI_IN(pin) && !g_scsiHostPhyReset); \
    } \
  }

#define SCSIHOST_WAIT_INACTIVE(pin) \
  if (SCSI_IN(pin)) { \
    if (SCSI_IN(pin)) { \
      while(SCSI_IN(pin) && !g_scsiHostPhyReset); \
    } \
  }

// Write one byte to SCSI target using the handshake mechanism
static inline void scsiHostWriteOneByte(uint8_t value)
{
    SCSIHOST_WAIT_ACTIVE(REQ);
    SCSI_OUT_DATA(value);
    delay_100ns(); // DB setup time before ACK
    SCSI_OUT(ACK, 1);
    SCSIHOST_WAIT_INACTIVE(REQ);
    SCSI_RELEASE_DATA_REQ();
    scsiHostSyncRearm();
    SCSI_OUT(ACK, 0);
}

// Read one byte from SCSI target using the handshake mechanism.
static inline uint8_t scsiHostReadOneByte(int* parityError)
{
    SCSIHOST_WAIT_ACTIVE(REQ);
    uint32_t r = SCSI_IN_DATA();
    SCSI_OUT(ACK, 1);
    SCSIHOST_WAIT_INACTIVE(REQ);
    scsiHostSyncRearm();
    SCSI_OUT(ACK, 0);

#ifdef ZULUSCSI_WIDE // wide keeps data signals inverted
    if (parityError && !scsi_check_parity(~r))
#else
    if (parityError && !scsi_check_parity(r))
#endif
    {

        logmsg("Parity error in scsiReadOneByte(): ", (uint32_t)r);
        *parityError = 1;
    }

    return (uint8_t)r;
}

#ifdef ZULUSCSI_WIDE
static inline void scsiHostWriteOneWord(uint16_t value)
{
    SCSIHOST_WAIT_ACTIVE(REQ);
    SCSI_OUT_DATA(value);
    delay_100ns(); // DB setup time before ACK
    SCSI_OUT(ACK, 1);
    SCSIHOST_WAIT_INACTIVE(REQ);
    SCSI_RELEASE_DATA_REQ();
    scsiHostSyncRearm();
    SCSI_OUT(ACK, 0);
}

// Read one byte from SCSI target using the handshake mechanism.
static inline uint16_t scsiHostReadOneWord(int* parityError)
{
    SCSIHOST_WAIT_ACTIVE(REQ);
    uint32_t r = SCSI_IN_DATA();
    SCSI_OUT(ACK, 1);
    SCSIHOST_WAIT_INACTIVE(REQ);
    scsiHostSyncRearm();
    SCSI_OUT(ACK, 0);

    if (parityError && !scsi_check_parity_16bit(~r))
    {
        logmsg("Parity error in scsiHostReadOneWord(): ", (uint32_t)r);
        *parityError = 1;
    }

    return (uint16_t)r;
}
#endif

uint32_t scsiHostWrite(const uint8_t *data, uint32_t count)
{
    scsiLogDataOut(data, count);

    int cd_start = SCSI_IN(CD);
    int msg_start = SCSI_IN(MSG);

    if (g_scsiHostSyncActive && !SCSI_IN(IO) && !cd_start && !msg_start)
    {
        // Synchronous DATA OUT phase
        uint32_t sent = scsi_accel_host_sync_write(data, count, g_scsiHostBusWidth, &g_scsiHostPhyReset);
        if (sent < count)
        {
            logmsg("scsiHostWrite: sent ", (int)sent, " bytes, expected ", (int)count);
        }
        return sent;
    }

    for (uint32_t i = 0; i < count; i++)
    {
        while (!SCSI_IN(REQ))
        {
            if (g_scsiHostPhyReset || SCSI_IN(IO) || SCSI_IN(CD) != cd_start || SCSI_IN(MSG) != msg_start)
            {
                // Target switched out of DATA_OUT mode
                logmsg("scsiHostWrite: sent ", (int)i, " bytes, expected ", (int)count);
                return i;
            }
        }

        if (g_scsiHostBusWidth == 0)
        {
            scsiHostWriteOneByte(data[i]);
        }
#ifdef ZULUSCSI_WIDE
        else if (g_scsiHostBusWidth == 1)
        {
            uint16_t word = data[i++];
            if (i < count) word |= (uint16_t)data[i] << 8;
            scsiHostWriteOneWord(word);
        }
#endif
        else
        {
            logmsg("Invalid bus width ", g_scsiHostBusWidth);
            return 0;
        }
    }

    return count;
}

uint32_t scsiHostRead(uint8_t *data, uint32_t count)
{
    int parityErrorValue = 0;
    int* parityError = nullptr;
    if (g_scsi_settings.getSystem()->initiatorParity)
    {
        parityError = &parityErrorValue;
    }
    uint32_t fullcount = count;

    int cd_start = SCSI_IN(CD);
    int msg_start = SCSI_IN(MSG);

    if (g_scsiHostSyncActive && SCSI_IN(IO) && !cd_start && !msg_start)
    {
        // Synchronous DATA IN phase
        count = scsi_accel_host_sync_read(data, count, parityError, g_scsiHostBusWidth, &g_scsiHostPhyReset);
    }
    else if (!g_scsiHostSyncActive && (count & 1) == 0 && ((uint32_t)data & 1) == 0)
    {
        // Even number of bytes, use accelerated routine.
        // Not used when synchronous mode is active, because the PIO negates ACK
        // on the last byte before REQ capture could be restarted.
        count = scsi_accel_host_read(data, count, parityError, g_scsiHostBusWidth, &g_scsiHostPhyReset);
    }
    else
    {
        for (uint32_t i = 0; i < count; i++)
        {
            uint32_t start = millis();
            while (!SCSI_IN(REQ) && (millis() - start) < 10000)
            {
                // Wait for REQ asserted
            }

            int io = SCSI_IN(IO);
            int cd = SCSI_IN(CD);
            int msg = SCSI_IN(MSG);

            if (g_scsiHostPhyReset)
            {
                dbgmsg("sciHostRead: aborting due to reset request");
                count = i;
                break;
            }
            else if (!io || cd != cd_start || msg != msg_start)
            {
                dbgmsg("scsiHostRead: aborting because target switched transfer phase (IO: ", io, ", CD: ", cd, ", MSG: ", msg, ")");
                count = i;
                break;
            }

            if (g_scsiHostBusWidth == 0)
            {
                data[i] = scsiHostReadOneByte(parityError);
            }
#ifdef ZULUSCSI_WIDE
            else if (g_scsiHostBusWidth == 1)
            {
                uint16_t word = scsiHostReadOneWord(parityError);
                data[i++] = word & 0xFF;
                if (i < count) data[i] = word >> 8;
            }
#endif
            else
            {
                logmsg("Invalid bus width ", g_scsiHostBusWidth);
                return 0;
            }
        }
    }

    scsiLogDataIn(data, count);

    if (g_scsiHostPhyReset || (parityError && *parityError))
    {
        return 0;
    }
    else
    {
        if (count < fullcount)
        {
            logmsg("scsiHostRead: received ", (int)count, " bytes, expected ", (int)fullcount);
        }

        return count;
    }
}

uint32_t scsiHostReadMessageByteWithATN(uint8_t *data)
{
    uint32_t start = millis();
    while (!SCSI_IN(REQ) && !g_scsiHostPhyReset && (millis() - start) < 10000)
    {
        // Wait for REQ asserted
    }

    if (g_scsiHostPhyReset || !SCSI_IN(REQ) || !SCSI_IN(IO) || !SCSI_IN(CD) || !SCSI_IN(MSG))
    {
        logmsg("scsiHostReadMessageByteWithATN: target left MESSAGE IN phase");
        return 0;
    }

    uint32_t r = SCSI_IN_DATA();
    SCSI_OUT(ACK, 1);
    SCSI_OUT(ATN, 1);
    SCSIHOST_WAIT_INACTIVE(REQ);
    scsiHostSyncRearm();
    SCSI_OUT(ACK, 0);

    *data = (uint8_t)r;
    scsiLogDataIn(data, 1);
    return 1;
}

// Release bus signals and expect the target to do the same.
// Cycles ACK in case target still holds BSY and REQ.
void scsiHostWaitBusFree()
{
    // Any extra bytes below are transferred with the asynchronous handshake
    scsiHostSyncStop();
    SCSI_RELEASE_OUTPUTS();

    sleep_us(2);

    // Wait for the target to release BSY signal.
    // If the target is expecting more data, transfer dummy bytes.
    // This happens for some reason with READ6 command on IBM H3171-S2.
    // A dead target holds BSY and REQ forever, so both loops need the deadline
    // and the watchdog reset request or the drain below never returns.
    uint32_t start = millis();
    int extra_bytes = 0;
    while (SCSI_IN(BSY) && !g_scsiHostPhyReset)
    {
        platform_poll();

        if (SCSI_IN(REQ))
        {
            // Target is expecting something more
            // Transfer dummy bytes
             SCSI_OUT(BSY, 1);
             sleep_us(1);

             while (SCSI_IN(REQ) && !g_scsiHostPhyReset &&
                    (uint32_t)(millis() - start) <= 10000)
             {
                scsiHostReadOneByte(nullptr);
                extra_bytes++;
                sleep_us(1);
             }

             SCSI_OUT(BSY, 0);
             sleep_us(1);
        }

        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("Target is holding BSY for unexpectedly long, running reset.");
            scsiHostPhyReset();
            break;
        }
    }

    if (extra_bytes > 0)
    {
        dbgmsg("---- Target requested ", extra_bytes, " extra bytes after command complete");
    }

    scsiHostPhyRelease();
}

// Release all bus signals
void scsiHostPhyRelease()
{
    scsiLogInitiatorPhaseChange(BUS_FREE);
    scsiHostSyncStop();
    g_scsiHostSelectedTarget = -1;
    SCSI_RELEASE_OUTPUTS();
}

#endif
