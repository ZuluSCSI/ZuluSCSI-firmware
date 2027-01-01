/** 
 * SCSI2SD V6 - Copyright (C) 2013 Michael McMaster <michael@codesrc.com>
 * ZuluSCSI™ - Copyright (c) 2022-2025 Rabbit Hole Computing™
 * 
 * This file is licensed under the GPL version 3 or any later version.  
 * It is derived from scsiPhy.c in SCSI2SD V6.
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

// Implements the low level interface to SCSI bus
// Partially derived from scsiPhy.c from SCSI2SD-V6

#include "scsiPhy.h"
#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_log_trace.h"
#include "ZuluSCSI_config.h"
#include "scsi_accel_target.h"
#include "ZuluSCSI_activity.h"
#include "hardware/structs/iobank0.h"
#include "hardware/timer.h"
#include <scsi2sd.h>
extern "C" {
#include <scsi.h>
#include <scsi2sd_time.h>
}

/*****************************/
/* Transfer time statistics  */
/*****************************/

// Time spent actually moving data over the SCSI bus, without the time the
// firmware waits for the SD card between transfers. Begin is only called while
// no transfer is running, and end is called before the transfer is marked done,
// so begin and end never race even when the DMA IRQ runs on the other core.
static volatile bool     g_scsi_transfer_active;
static volatile uint32_t g_scsi_transfer_start_us;
static volatile uint32_t g_scsi_transfer_total_us;

void scsi_transfer_time_begin()
{
    if (!g_scsi_transfer_active)
    {
        g_scsi_transfer_start_us = time_us_32();
        g_scsi_transfer_active = true;
    }
}

void scsi_transfer_time_end()
{
    if (g_scsi_transfer_active)
    {
        g_scsi_transfer_total_us += time_us_32() - g_scsi_transfer_start_us;
        g_scsi_transfer_active = false;
    }
}

uint32_t scsi_transfer_time_us()
{
    return g_scsi_transfer_total_us;
}

/***********************/
/* SCSI status signals */
/***********************/

extern "C" bool scsiStatusATN()
{
    return SCSI_IN(ATN);
}

extern "C" bool scsiStatusBSY()
{
    return SCSI_IN(BSY);
}

/************************/
/* SCSI selection logic */
/************************/

static SCSI_PHASE g_scsi_phase;

// Bytes sent to the host in the current DATA IN phase in 16-bit mode.
// If the total is odd, the last transfer carried a padding byte in the
// high lane and the host must be told to discard it (see scsiEnterPhaseImmediate).
static uint32_t g_wide_data_in_bytes;

// Set when a new piece of DATA IN data starts after an odd running total.
// The 16-bit transfer code pads each piece separately, so everything after
// that point lands in the wrong byte lanes. Logged when the phase ends.
static bool g_wide_data_in_misaligned;
volatile uint8_t g_scsi_sts_selection;
volatile uint8_t g_scsi_sts_selection_initiator;
volatile uint8_t g_scsi_ctrl_bsy;

static uint8_t pack_selection_status(uint32_t sel_bits)
{
    // SCSI-2 6.1.3: a target shall not respond to a selection if more
    // than two SCSI ID bits are asserted on the DATA BUS.
    int bitCount = 0;
    for (int id = 0; id < S2S_MAX_TARGETS; id++)
    {
        if (sel_bits & (1u << id))
        {
            bitCount++;
        }
    }
    if (bitCount > 2)
    {
        return 0;
    }

    int sel_id = -1;

    for (int i = 0; i < S2S_MAX_TARGETS; i++)
    {
        if (scsiDev.targets[i].targetId < S2S_MAX_TARGETS && scsiDev.targets[i].cfg)
        {
            if (sel_bits & (1u << scsiDev.targets[i].targetId))
            {
                sel_id = scsiDev.targets[i].targetId;
                break;
            }
        }
    }

    if (sel_id < 0)
    {
        return 0;
    }

    g_scsi_sts_selection_initiator = 0xFF;
    for (int id = 0; id < S2S_MAX_TARGETS; id++)
    {
        if (id != sel_id && (sel_bits & (1u << id)))
        {
            g_scsi_sts_selection_initiator = id;
            break;
        }
    }

    // ATN is only reliably readable after BSY enables the bus transceiver.
    return SCSI_STS_SELECTION_SUCCEEDED | SCSI_STS_SELECTION_ATN | sel_id;
}

void scsi_bsy_deassert_interrupt()
{
    if (SCSI_IN(SEL) && !SCSI_IN(BSY))
    {
        g_scsi_phase = BUS_BUSY;

        // Check if any of the targets we simulate is selected
        uint32_t sel_bits = SCSI_IN_DATA();
        uint8_t sel_status = pack_selection_status(sel_bits);
        if (sel_status != 0)
        {
            g_scsi_sts_selection = sel_status;
        }

        // selFlag is required for Philips P2000C which releases it after 600ns
        // without waiting for BSY.
        // Also required for some early Mac Plus roms
        scsiDev.selFlag = *SCSI_STS_SELECTED;
    }
}

extern "C" bool scsiStatusSEL()
{
    if (g_scsi_ctrl_bsy)
    {
        // We don't have direct register access to BSY bit like SCSI2SD scsi.c expects.
        // Instead update the state here.
        // Releasing happens with bus release.uint16_t w = scsiReadOneByte(parityError);
        g_scsi_ctrl_bsy = 0;

#ifdef ZULUSCSI_BS2
        // From BS2 repository commit 8971584485c42, not sure of purpose.
        SCSI_OUT(CD, 0);
        SCSI_OUT(MSG, 0);
        SCSI_ENABLE_CONTROL_OUT();
#endif

        SCSI_OUT(BSY, 1);

        // On RP2040 hardware the ATN signal is only available after OUT_BSY enables
        // the IO buffer U105, so check the signal status here.
        delay_100ns();
        if (!scsiStatusATN())
        {
            // This is a SCSI1 host that does send IDENTIFY message
            scsiDev.atnFlag = 0;
            // Dropping the pending unit attention here, unconditionally, silently
            // overrode the EnableUnitAttention handling in scsi.c's
            // process_SelectionPhase(), which exists to keep it for ATN-less hosts
            // that expect one -- the AS/400 IOP probes its devices with ATN-less
            // selects and takes a missing unit attention on the first TEST UNIT
            // READY for a failed self-test (SRC 917BB982). Apply the same rule as
            // scsi.c: only discard it when EnableUnitAttention is off, or for
            // optical drives (a real AS/400 Model 600 CD-ROM IPL regressed with it).
            if (!(scsiDev.boardCfg.flags & S2S_CFG_ENABLE_UNIT_ATTENTION) ||
                scsiDev.target->cfg->deviceType == S2S_CFG_OPTICAL)
            {
                scsiDev.target->unitAttention = 0;
            }
            scsiDev.compatMode = COMPAT_SCSI1;
        }
    }

    return SCSI_IN(SEL);
}

extern "C" bool scsiPhyReselect(uint8_t targetId, uint8_t initiatorId)
{
    if (initiatorId >= S2S_MAX_TARGETS || targetId >= S2S_MAX_TARGETS)
    {
        return false;
    }

    if (SCSI_IN(BSY) || SCSI_IN(SEL))
    {
        return false;
    }

    s2s_delay_us(1);
    if (SCSI_IN(BSY) || SCSI_IN(SEL))
    {
        return false;
    }

    g_scsi_sts_selection = 0;
    g_scsi_sts_selection_initiator = 0xFF;
    scsiDev.selFlag = 0;
    g_scsi_phase = RESELECTION;
    scsiLogPhaseChange(RESELECTION);
    // SCSI-2 6.1.2: arbitrate by asserting BSY and our own SCSI ID bit
    // together, then waiting a full arbitration delay (2.4us, table 7)
    // before checking whether a higher-priority ID (DB(7) highest) is
    // also asserted. Only a higher-priority bit means we lost -- a
    // lower-priority contender does not, and must not prevent us from
    // winning.
    SCSI_OUT(BSY, 1);
    SCSI_OUT_DATA(1u << targetId);
    s2s_delay_us(3); // arbitration delay, >= 2.4us

    uint8_t higherPriorityMask = (uint8_t)(~((2u << targetId) - 1));
    if (SCSI_IN_DATA() & higherPriorityMask)
    {
        // Lost arbitration to a higher-priority ID.
        SCSI_RELEASE_DATA_REQ();
        SCSI_OUT(BSY, 0);
        g_scsi_phase = BUS_FREE;
        return false;
    }

    // Won arbitration. SCSI-2 6.1.2(e)/6.1.4.1: wait at least a bus clear
    // delay (800ns) plus a bus settle delay (400ns) after asserting SEL
    // before changing any other signal.
    SCSI_OUT(IO, 1);
    SCSI_OUT(SEL, 1);
    s2s_delay_us(2);
    SCSI_OUT_DATA((1u << targetId) | (1u << initiatorId));
    s2s_delay_us(1);
    SCSI_OUT(BSY, 0);
    s2s_delay_us(1); // bus settle delay before looking for a response

    uint32_t waitStart_ms = s2s_getTime_ms();
    while (!SCSI_IN(BSY) &&
           !scsiDev.resetFlag &&
           s2s_elapsedTime_ms(waitStart_ms) < 250)
    {
        platform_poll();
    }

    if (!SCSI_IN(BSY))
    {
        SCSI_RELEASE_DATA_REQ();
        SCSI_OUT(SEL, 0);
        SCSI_OUT(IO, 0);
        g_scsi_phase = BUS_FREE;
        return false;
    }

    SCSI_OUT(BSY, 1);
    s2s_delay_us(1);
    SCSI_RELEASE_DATA_REQ();
    SCSI_OUT(SEL, 0);
    g_scsi_sts_selection = 0;
    g_scsi_sts_selection_initiator = 0xFF;
    scsiDev.selFlag = 0;
    return true;
}

/************************/
/* SCSI bus reset logic */
/************************/

static void scsi_rst_assert_interrupt()
{
    // Glitch filtering
    bool rst1 = SCSI_IN(RST);
    delay_ns(500);
    bool rst2 = SCSI_IN(RST);

    if (rst1 && rst2)
    {
        dbgmsg("BUS RESET");
        scsiDev.busResetFlag = 1;
        scsiDev.resetFlag = 1;
    }
}

static void scsiPhyIRQ(uint gpio, uint32_t events)
{
    if (gpio == SCSI_IN_BSY || gpio == SCSI_IN_SEL)
    {
        // Note BSY / SEL interrupts only when we are not driving OUT_BSY low ourselves.
        // The BSY input pin may be shared with other signals.
#if SCSI_OUT_BSY > 31
        if (sio_hw->gpio_hi_out & (1 << (SCSI_OUT_BSY - 32)))
#else
        if (sio_hw->gpio_out & (1 << SCSI_OUT_BSY))
#endif
        {
            scsi_bsy_deassert_interrupt();
        }
    }
    else if (gpio == SCSI_IN_RST)
    {
        scsi_rst_assert_interrupt();
    }
}

// This function is called to initialize the phy code.
// It is called after power-on and after SCSI bus res slow transfer, bufferet.
extern "C" void scsiPhyReset(void)
{
    SCSI_RELEASE_OUTPUTS();
    g_scsi_sts_selection = 0;
    g_scsi_sts_selection_initiator = 0xFF;
    g_scsi_ctrl_bsy = 0;
    g_scsi_phase = BUS_FREE;


#ifndef RP2MCU_DISABLE_SCSI_ACCEL
    scsi_accel_rp2040_init();
#endif

    // Enable BSY, RST and SEL interrupts
    // Note: RP2040 library currently supports only one callback,
    // so it has to be same for both pins.
    gpio_set_irq_enabled_with_callback(SCSI_IN_BSY, GPIO_IRQ_EDGE_RISE, true, scsiPhyIRQ);
    gpio_set_irq_enabled(SCSI_IN_RST, GPIO_IRQ_EDGE_FALL, true);

    // Check BSY line status when SEL goes active.
    // This is needed to handle SCSI-1 hosts that use the single initiator mode.
    // The host will just assert the SEL directly, without asserting BSY first.
    gpio_set_irq_enabled(SCSI_IN_SEL, GPIO_IRQ_EDGE_FALL, true);
}

/************************/
/* SCSI bus phase logic */
/************************/

static bool useWideMode()
{
    return (scsiDev.target->busWidth == 1) && (g_scsi_phase == DATA_IN || g_scsi_phase == DATA_OUT);
}

extern "C" void scsiEnterPhase(int phase)
{
    int delay = scsiEnterPhaseImmediate(phase);
    if (delay > 0)
    {
        s2s_delay_ns(delay);
    }
}

// Change state and return nanosecond delay to wait
extern "C" uint32_t scsiEnterPhaseImmediate(int phase)
{
    if (phase != g_scsi_phase)
    {
        // ANSI INCITS 362-2002 SPI-3 10.7.1:
        // Phase changes are not allowed while REQ or ACK is asserted.
        while (likely(!scsiDev.resetFlag) && SCSI_IN(ACK)) {}

        // After a 16-bit DATA IN phase that ended on an odd byte,
        // send IGNORE WIDE RESIDUE so the host discards the padding byte.
        // Without it, hosts see one byte too many and fail the command.
        bool odd_wide_data_in = (g_scsi_phase == DATA_IN) && (g_wide_data_in_bytes & 1);
        if (g_wide_data_in_misaligned)
        {
            logmsg("WARNING: 16-bit DATA IN was sent in pieces with an odd length, data after the first odd piece was misaligned (",
                   (int)g_wide_data_in_bytes, " bytes total, command ", (uint8_t)scsiDev.cdb[0], ")");
            g_wide_data_in_misaligned = false;
        }
        g_wide_data_in_bytes = 0;
        if (odd_wide_data_in && phase >= 0 && likely(!scsiDev.resetFlag))
        {
            scsiEnterPhase(MESSAGE_IN);
            scsiWriteByte(MSG_IGNORE_WIDE_RESIDUE);
            scsiWriteByte(0x01); // One byte to ignore
            return scsiEnterPhaseImmediate(phase);
        }

        if (scsiDev.compatMode < COMPAT_SCSI2 && (phase == DATA_IN || phase == DATA_OUT))
        {
            // Akai S1000/S3000 seems to need extra delay before changing to data phase
            // after a command. The code in ZuluSCSI_disk.cpp tries to do this while waiting
            // for SD card, to avoid any extra latency.
            s2s_delay_ns(400000);
        }

        int oldphase = g_scsi_phase;
        g_scsi_phase = (SCSI_PHASE)phase;
        scsiLogPhaseChange(phase);

        // Time the data phases for the transfer rate shown on the USB console
        g_scsi_activity.end_data_phase(scsi_transfer_time_us());
        if ((phase == DATA_IN || phase == DATA_OUT) && scsiDev.target)
        {
            g_scsi_activity.begin_data_phase(scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS, phase == DATA_IN,
                                             scsi_transfer_time_us());
        }

#ifndef RP2MCU_DISABLE_SCSI_ACCEL
        // Select between synchronous vs. asynchronous SCSI writes
        bool syncstatus = false;
        if (scsiDev.target->syncOffset > 0 && (g_scsi_phase == DATA_IN || g_scsi_phase == DATA_OUT))
        {
            syncstatus = scsi_accel_rp2040_setSyncMode(scsiDev.target->syncOffset, scsiDev.target->syncPeriod, useWideMode());
        }
        else
        {
            syncstatus = scsi_accel_rp2040_setSyncMode(0, 0, useWideMode());
        }

        if (!syncstatus)
        {
            // SCSI DMA was not idle, we are in some kind of error state, force bus reset
            scsiDev.resetFlag = 1;
            return 0;
        }
#endif

        if (phase < 0)
        {
            // Other communication on bus or reset state
            SCSI_RELEASE_OUTPUTS();
            return 0;
        }
        else
        {
            // The phase control signals should be changed close to simultaneously.
            // The SCSI spec allows 400 ns for this, but some hosts do not seem to be that
            // tolerant. The Cortex-M0 is also quite slow in bit twiddling.
            //
            // To avoid unnecessary delays, precalculate an XOR mask and then apply it
            // simultaneously to all three signals.
            uint32_t gpio_new = 0;
            if (!(phase & __scsiphase_msg)) { gpio_new |= (1 << SCSI_OUT_MSG); }
            if (!(phase & __scsiphase_cd)) { gpio_new |= (1 << SCSI_OUT_CD); }
            if (!(phase & __scsiphase_io)) { gpio_new |= (1 << SCSI_OUT_IO); }

            uint32_t mask = (1 << SCSI_OUT_MSG) | (1 << SCSI_OUT_CD) | (1 << SCSI_OUT_IO);
            uint32_t gpio_xor = (sio_hw->gpio_out ^ gpio_new) & mask;
            sio_hw->gpio_togl = gpio_xor;
            SCSI_ENABLE_CONTROL_OUT();

            int delayNs = 400; // Bus settle delay
            if ((oldphase & __scsiphase_io) != (phase & __scsiphase_io))
            {
                delayNs += 400; // Data release delay
            }

            if (scsiDev.compatMode < COMPAT_SCSI2)
            {
                // EMU EMAX needs 100uS ! 10uS is not enough.
                delayNs += 100000;
            }

            return delayNs;
        }
    }
    else
    {
        return 0;
    }
}

// Release all signals
void scsiEnterBusFree(void)
{
    g_scsi_activity.end_data_phase(scsi_transfer_time_us());
    g_scsi_phase = BUS_FREE;
    g_wide_data_in_bytes = 0;
    g_wide_data_in_misaligned = false;
    g_scsi_sts_selection = 0;
    g_scsi_sts_selection_initiator = 0xFF;
    g_scsi_ctrl_bsy = 0;
    scsiDev.cdbLen = 0;

    SCSI_RELEASE_OUTPUTS();
}

/********************/
/* Transmit to host */
/********************/

#define SCSI_WAIT_ACTIVE(pin) \
  if (!SCSI_IN(pin)) { \
    if (!SCSI_IN(pin)) { \
      while(!SCSI_IN(pin) && !scsiDev.resetFlag); \
    } \
  }

// In synchronous mode the ACK pulse can be very short, so use edge IRQ to detect it.
#define CHECK_EDGE(pin) \
    ((iobank0_hw->intr[pin / 8] >> (4 * (pin % 8))) & GPIO_IRQ_EDGE_FALL)

#define SCSI_WAIT_ACTIVE_EDGE(pin) \
  if (!CHECK_EDGE(SCSI_IN_ ## pin)) { \
    while(!SCSI_IN(pin) && !CHECK_EDGE(SCSI_IN_ ## pin) && !scsiDev.resetFlag); \
  }

#define SCSI_WAIT_INACTIVE(pin) \
  if (SCSI_IN(pin)) { \
    if (SCSI_IN(pin)) { \
      while(SCSI_IN(pin) && !scsiDev.resetFlag); \
    } \
  }

// Write one byte or halfword to SCSI host using the handshake mechanism
// This is suitable for both asynchronous and synchronous communication.
static inline void scsiWriteOneByte(uint16_t value)
{
    SCSI_OUT_DATA(value);
    delay_100ns(); // DB setup time before REQ
    gpio_acknowledge_irq(SCSI_IN_ACK, GPIO_IRQ_EDGE_FALL);
    SCSI_OUT(REQ, 1);
    SCSI_WAIT_ACTIVE_EDGE(ACK);
    SCSI_RELEASE_DATA_REQ();
    SCSI_WAIT_INACTIVE(ACK);
}

extern "C" void scsiWriteByte(uint8_t value)
{
    scsiLogDataIn(&value, 1);
    if (useWideMode())
    {
        if (g_wide_data_in_bytes & 1) g_wide_data_in_misaligned = true;
        g_wide_data_in_bytes += 1;
    }
    scsiWriteOneByte(value);
}

extern "C" void scsiWrite(const uint8_t* data, uint32_t count)
{
    scsiStartWrite(data, count);
    scsiFinishWrite();
}

extern "C" void scsiStartWrite(const uint8_t* data, uint32_t count)
{
    scsiLogDataIn(data, count);
    if (scsiDev.phase == DATA_IN && scsiDev.target)
    {
        g_scsi_activity.add_read(scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS, count);
    }
    if (useWideMode() && count > 0)
    {
        if (g_wide_data_in_bytes & 1) g_wide_data_in_misaligned = true;
        g_wide_data_in_bytes += count;
    }
#ifdef RP2MCU_DISABLE_SCSI_ACCEL
    scsi_transfer_time_begin();
    if (useWideMode())
    {
        // 16-bit bus width
        uint32_t i = 0;
        while (i < count)
        {
            uint16_t w = data[i++];
            if (i < count) w |= (uint16_t)data[i++] << 8;
            scsiWriteOneByte(w);
        }
    }
    else
    {
        // 8-bit bus width
        for (uint32_t i = 0; i < count; i++)
        {
            scsiWriteOneByte(data[i]);
        }
    }
    scsi_transfer_time_end();
#else
    scsi_accel_rp2040_startWrite(data, count, &scsiDev.resetFlag);
#endif
}

extern "C" bool scsiIsWriteFinished(const uint8_t *data)
{
#ifdef RP2MCU_DISABLE_SCSI_ACCEL
    return true;
#else
    return scsi_accel_rp2040_isWriteFinished(data);
#endif
}

extern "C" void scsiFinishWrite()
{
#ifdef RP2MCU_DISABLE_SCSI_ACCEL
#else
    scsi_accel_rp2040_finishWrite(&scsiDev.resetFlag);
#endif
}

/*********************/
/* Receive from host */
/*********************/

// Read one byte or halfword from SCSI host using the handshake mechanism.
static inline uint16_t scsiReadOneByte(int* parityError)
{
    SCSI_OUT(REQ, 1);
    SCSI_WAIT_ACTIVE(ACK);
    delay_100ns();
    uint32_t r = SCSI_IN_DATA();
    SCSI_OUT(REQ, 0);
    SCSI_WAIT_INACTIVE(ACK);

    bool parity;
#if PLATFORM_MAX_BUS_WIDTH > 0
    if (useWideMode())
    {
        parity = scsi_check_parity_16bit(r);
    }
    else
#endif
    {
        parity = scsi_check_parity(r);
    }

    if (parityError && !parity)
    {
        logmsg("Parity error in scsiReadOneByte(): ", (uint32_t)r);
        *parityError = 1;
    }

    return (uint16_t)r;
}

extern "C" uint8_t scsiReadByte(void)
{
    uint8_t r = scsiReadOneByte(NULL);
    scsiLogDataOut(&r, 1);
    return r;
}

extern "C" void scsiRead(uint8_t* data, uint32_t count, int* parityError)
{
    *parityError = 0;
    if (!(scsiDev.boardCfg.flags & S2S_CFG_ENABLE_PARITY)) { parityError = NULL; }

    scsiStartRead(data, count, parityError);
    scsiFinishRead(NULL, 0, parityError);
    scsiLogDataOut(data, count);
}

extern "C" void scsiStartRead(uint8_t* data, uint32_t count, int *parityError)
{
    if (!(scsiDev.boardCfg.flags & S2S_CFG_ENABLE_PARITY)) { parityError = NULL; }

    if (scsiDev.phase == DATA_OUT && scsiDev.target)
    {
        g_scsi_activity.add_write(scsiDev.target->targetId & S2S_CFG_TARGET_ID_BITS, count);
    }

#ifdef RP2MCU_DISABLE_SCSI_ACCEL
    scsi_transfer_time_begin();
    if (useWideMode())
    {
        // 16-bit bus width
        uint32_t i = 0;
        while (i < count)
        {
            uint16_t w = scsiReadOneByte(parityError);
            data[i++] = w & 0xFF;
            if (i < count) data[i++] = w >> 8;
        }
    }
    else
    {
        // 8-bit bus width
        for (uint32_t i = 0; i < count; i++)
        {
            data[i] = scsiReadOneByte(parityError);
        }
    }
    scsi_transfer_time_end();
#else
    scsi_accel_rp2040_startRead(data, count, parityError, &scsiDev.resetFlag);
#endif
}

extern "C" void scsiFinishRead(uint8_t* data, uint32_t count, int *parityError)
{
#ifdef RP2MCU_DISABLE_SCSI_ACCEL
#else
    if (!(scsiDev.boardCfg.flags & S2S_CFG_ENABLE_PARITY)) { parityError = NULL; }
    scsi_accel_rp2040_finishRead(data, count, parityError, &scsiDev.resetFlag);
#endif
    if (data != NULL)
        scsiLogDataOut(data, count);
}

extern "C" bool scsiIsReadFinished(const uint8_t *data)
{
#ifdef RP2MCU_DISABLE_SCSI_ACCEL
    return true;
#else
    return scsi_accel_rp2040_isReadFinished(data);
#endif
}
