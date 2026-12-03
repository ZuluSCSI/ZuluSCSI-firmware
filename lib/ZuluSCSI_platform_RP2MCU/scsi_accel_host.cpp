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

// Accelerated SCSI subroutines for SCSI initiator/host side communication

#include "scsi_accel_host.h"
#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_log.h"
#include <hardware/pio.h>
#include <hardware/dma.h>
#include <hardware/irq.h>
#include <hardware/structs/iobank0.h>
#include <hardware/sync.h>
#include <hardware/clocks.h>
#include <hardware/timer.h>

#ifdef PLATFORM_HAS_INITIATOR_MODE
# include "scsi_accel_host_RP2MCU.pio.h"

#define SCSI_PIO pio0
#define SCSI_SM 0

// State machines for synchronous transfers
// SCSI_SYNC_REQ_SM: Captures data on every REQ pulse, for memory
// SCSI_SYNC_ACK_SM: Generates one ACK pulse per word in its TX FIFO (scsi_host_sync_ack)
// SCSI_SYNC_TOKEN_SM: Captures data on every REQ pulse, for ACK generation and parity
#define SCSI_SYNC_REQ_SM 1
#define SCSI_SYNC_ACK_SM 2
#define SCSI_SYNC_TOKEN_SM 3
#define SCSI_SYNC_CAPTURE_SM_MASK ((1u << SCSI_SYNC_REQ_SM) | (1u << SCSI_SYNC_TOKEN_SM))

static struct {
    // PIO configurations
    uint32_t pio_offset_async_read;
    pio_sm_config pio_cfg_async_read;

    uint32_t pio_offset_sync_data;
    pio_sm_config pio_cfg_sync_data;

    uint32_t pio_offset_sync_token;
    pio_sm_config pio_cfg_sync_token;

    uint32_t pio_offset_sync_ack;
    pio_sm_config pio_cfg_sync_ack;

    // DMA channels for synchronous DATA IN, -1 if not available.
    // Claimed once and kept over reinitialization.
    bool dma_claimed;
    int dma_data;  // Data capture FIFO to memory
    int dma_token; // Token capture FIFO to ACK generator

    // Current synchronous transfer agreement, syncOffset 0 for asynchronous.
    // syncPeriod is the value the ACK program timing was last computed for.
    int syncPeriod;
    int syncOffset;

    // Is the REQ capture state machine running?
    bool sync_armed;

    // Handshake timing for synchronous DATA OUT, in system clock cycles
    uint32_t sync_setup_cycles;
    uint32_t sync_assert_cycles;
    uint32_t sync_negate_cycles;
} g_scsi_host;

enum scsidma_state_t { SCSIHOST_IDLE = 0,
                       SCSIHOST_READ };
static volatile scsidma_state_t g_scsi_host_state;

static void scsidma_set_data_gpio_func(uint32_t func, bool invert_data, bool wide)
{
    uint32_t invert = 0;

    // Invert input and output data in hardware to speed things up.
    if (invert_data) invert |= (1 << 16) | (1 << 12);

    for (int i = SCSI_IO_DB0; i <= SCSI_IO_DB7; i++)
    {
        iobank0_hw->io[i].ctrl  = func | invert;
    }
    iobank0_hw->io[SCSI_IO_DBP].ctrl  = func;

#ifdef ZULUSCSI_WIDE
    // In 8-bit mode we don't drive the upper bits
    if (wide)
    {
        for (int i = SCSI_IO_DB8; i <= SCSI_IO_DB15; i++)
        {
            iobank0_hw->io[i].ctrl  = func | invert;
        }
        iobank0_hw->io[SCSI_IO_DBP1].ctrl = func;
    }
    else
    {
        for (int i = SCSI_IO_DB8; i <= SCSI_IO_DB15; i++)
        {
            iobank0_hw->io[i].ctrl  = GPIO_FUNC_SIO | invert;
        }
        iobank0_hw->io[SCSI_IO_DBP1].ctrl = GPIO_FUNC_SIO;
    }
    #endif
}

static void scsi_accel_host_config_gpio(bool wide = false)
{
#ifdef ZULUSCSI_WIDE
    bool invert_data = true;
#else
    bool invert_data = false;
#endif
    if (g_scsi_host_state == SCSIHOST_IDLE)
    {
        scsidma_set_data_gpio_func(GPIO_FUNC_SIO, invert_data, wide);
        iobank0_hw->io[SCSI_IN_REQ].ctrl  = GPIO_FUNC_SIO;
        iobank0_hw->io[SCSI_OUT_ACK].ctrl = GPIO_FUNC_SIO;
    }
    else if (g_scsi_host_state == SCSIHOST_READ)
    {
        // Data bus and REQ as input, ACK pin as output
        pio_sm_set_pins(SCSI_PIO, SCSI_SM, SCSI_IO_DATA_MASK | 1 << SCSI_IN_REQ | 1 << SCSI_OUT_ACK);
        if (wide)
        {
            pio_sm_set_consecutive_pindirs(SCSI_PIO, SCSI_SM, SCSI_IO_DB0, 18, false);
        }
        else
        {
            pio_sm_set_consecutive_pindirs(SCSI_PIO, SCSI_SM, SCSI_IO_DB0, 9, false);
        }

        pio_sm_set_consecutive_pindirs(SCSI_PIO, SCSI_SM, SCSI_IN_REQ, 1, false);
        pio_sm_set_consecutive_pindirs(SCSI_PIO, SCSI_SM, SCSI_OUT_ACK, 1, true);

        scsidma_set_data_gpio_func(GPIO_FUNC_SIO, invert_data, wide);
        iobank0_hw->io[SCSI_IN_REQ].ctrl  = GPIO_FUNC_SIO;
        iobank0_hw->io[SCSI_OUT_ACK].ctrl = GPIO_FUNC_PIO0;
    }
}

uint32_t scsi_accel_host_read(uint8_t *buf, uint32_t count, int *parityError, int busWidth, volatile int *resetFlag)
{
    // Currently this method just reads from the PIO RX fifo directly in software loop.
    // The SD card access is parallelized using DMA, so there is limited benefit from using DMA here.
    g_scsi_host_state = SCSIHOST_READ;

    int cd_start = SCSI_IN(CD);
    int msg_start = SCSI_IN(MSG);

    pio_sm_init(SCSI_PIO, SCSI_SM, g_scsi_host.pio_offset_async_read, &g_scsi_host.pio_cfg_async_read);
    scsi_accel_host_config_gpio(busWidth);
    pio_sm_set_enabled(SCSI_PIO, SCSI_SM, true);

    // Set the number of bytes to read, must be divisible by 2.
    assert((count & 1) == 0);
    if (busWidth == 0)
    {
        // 8-bit bus
        pio_sm_put(SCSI_PIO, SCSI_SM, count - 1);
    }
    else
    {
        // 16-bit bus
        pio_sm_put(SCSI_PIO, SCSI_SM, count / 2 - 1);
    }

    // Read results from PIO RX FIFO
    uint8_t *dst = buf;
    uint8_t *end = buf + count;
    uint32_t paritycheck = 0xFFFFFFFF;
    uint32_t prev_rx_time = millis();
    while (dst < end)
    {
        uint32_t available = pio_sm_get_rx_fifo_level(SCSI_PIO, SCSI_SM);

        if (available == 0)
        {
            // No new data has been received by PIO, check if there is a need to abort

            bool abort = false;
            if (*resetFlag)
            {
                dbgmsg("scsi_accel_host_read: Aborting due to reset request");
                abort = true;
            }
            else if ((millis() - prev_rx_time) > 10000)
            {
                dbgmsg("scsi_accel_host_read: Aborting due to timeout");
                abort = true;
            }
            else if (pio_sm_get_rx_fifo_level(SCSI_PIO, SCSI_SM) > 0)
            {
                // Race: the PIO pushed the last word into the RX FIFO after 'available' was
                // sampled above, and a fast target has already moved on to STATUS phase.
                // Go back and drain the FIFO instead of treating this as an aborted transfer.
                continue;
            }
            else
            {
                // Some drives such as ST-296N may have glitches on phase signals in between
                // byte transfers. This is allowed by SCSI spec, and officially we should only
                // check the phase signals when REQ is active. However the PIO logic currently
                // does not do this. Instead, when we detect a phase change, wait for 10 milliseconds
                // to see if it is real.
                int debounce = 100;
                while (debounce > 0 && (!SCSI_IN(IO) || SCSI_IN(CD) != cd_start || SCSI_IN(MSG) != msg_start))
                {
                    debounce--;
                    delayMicroseconds(100);
                }

                if (debounce == 0 && pio_sm_get_rx_fifo_level(SCSI_PIO, SCSI_SM) > 0)
                {
                    // Data arrived while waiting for the debounce, keep reading
                    continue;
                }

                if (debounce == 0)
                {
                    dbgmsg("scsi_accel_host_read: aborting because target switched transfer phase (IO: ",
                        (int)SCSI_IN(IO), ", CD: ", (int)SCSI_IN(CD), ", MSG: ", (int)SCSI_IN(MSG), ")");
                    abort = true;
                }
            }

            if (abort)
            {
                count = dst - buf;
                break;
            }
        }

        if (busWidth == 0)
        {
            // 8-bit bus
            // For normal ZuluSCSI, there are two bytes per PIO word.
            // For wide ZuluSCSI, there is one byte per PIO word.

            while (available > 0)
            {
                available--;
                uint32_t word = pio_sm_get(SCSI_PIO, SCSI_SM);
                paritycheck ^= word;
#ifdef ZULUSCSI_WIDE
                *dst++ = word & 0xFF;
#else
                word = ~word;
                *dst++ = word & 0xFF;
                *dst++ = word >> 16;
#endif
            }
        }
        else
        {
            // 16-bit bus
            while (available > 0)
            {
                available--;
                uint32_t word = pio_sm_get(SCSI_PIO, SCSI_SM);
                paritycheck ^= word;

                *dst++ = word & 0xFF;
                *dst++ = (word >> 8) & 0xFF;
            }
        }
    }

    if (parityError)
    {
#ifdef ZULUSCSI_WIDE
        bool parity_ok;
        if (busWidth == 0)
            parity_ok = scsi_check_parity(paritycheck);
        else
            parity_ok = scsi_check_parity_16bit(paritycheck);
#else
        bool parity_ok = scsi_check_parity(paritycheck & 0xFFFF) && scsi_check_parity(paritycheck >> 16);
#endif

        // Check parity errors in whole block
        // This doesn't detect if there is even number of parity errors in block.
        if (!parity_ok)
        {
            logmsg("Parity error in scsi_accel_host_read(): ", paritycheck);
            *parityError = 1;
        }
    }
    g_scsi_host_state = SCSIHOST_IDLE;
    SCSI_RELEASE_DATA_REQ();
    scsi_accel_host_config_gpio(busWidth);
    pio_sm_set_enabled(SCSI_PIO, SCSI_SM, false);

    return count;
}

/*********************************/
/* Synchronous transfer support  */
/*********************************/

static uint32_t ns_to_cycles(uint32_t ns)
{
    uint64_t hz = clock_get_hz(clk_sys);
    return (uint32_t)(((uint64_t)ns * hz + 999999999ULL) / 1000000000ULL);
}

// Compute the handshake timing for a synchronous transfer period, and patch
// it into the scsi_host_sync_ack program.
static void scsi_accel_host_setup_sync_timing(int syncPeriod)
{
    // Transfer period factor 12 means 50 ns in Fast-20 (SPI), others are factor * 4 ns.
    uint32_t period_ns = (syncPeriod == 12) ? 50 : syncPeriod * 4;

    // Minimum assertion and negation periods (SCSI-2 5.7 and 5.8, SPI for Fast-20),
    // and the data setup time before ACK on DATA OUT (deskew delay + cable skew delay).
    uint32_t assert_ns, negate_ns, setup_ns;
    if (period_ns < 100)
    {
        // Fast-20
        assert_ns = 15; negate_ns = 15; setup_ns = 12;
    }
    else if (period_ns < 200)
    {
        // Fast-10
        assert_ns = 30; negate_ns = 30; setup_ns = 25;
    }
    else
    {
        // Slow synchronous
        assert_ns = 90; negate_ns = 90; setup_ns = 55;
    }

    // Margin for buffer delays and bus rise time. The slow rise of a negated signal
    // shortens the negation period seen by the target, so it gets more margin.
    assert_ns += 10;
    negate_ns += 20;
    setup_ns += 10;

    uint32_t assert_cycles = ns_to_cycles(assert_ns);
    uint32_t negate_cycles = ns_to_cycles(negate_ns);
    uint32_t period_cycles = ns_to_cycles(period_ns);

    // Leading edges of successive ACK pulses must be at least one transfer period apart.
    if (assert_cycles + negate_cycles < period_cycles)
    {
        negate_cycles = period_cycles - assert_cycles;
    }

    g_scsi_host.sync_setup_cycles = ns_to_cycles(setup_ns);
    g_scsi_host.sync_assert_cycles = assert_cycles;
    g_scsi_host.sync_negate_cycles = negate_cycles;

    // Each instruction takes one cycle plus its delay. With one side-set bit the
    // delay is limited to 15, so long periods use the clock divider.
    uint32_t longest = (assert_cycles > negate_cycles) ? assert_cycles : negate_cycles;
    uint32_t clkdiv = (longest + 15) / 16;
    if (clkdiv < 1) clkdiv = 1;
    uint32_t assert_delay = (assert_cycles + clkdiv - 1) / clkdiv - 1;
    uint32_t negate_delay = (negate_cycles + clkdiv - 1) / clkdiv - 1;

    // The program delays in the .pio file must be 0 for this to work.
    // Instruction 0 negates ACK and waits for the next word, instruction 1 asserts ACK.
    uint32_t base = g_scsi_host.pio_offset_sync_ack;
    SCSI_PIO->instr_mem[base + 0] = scsi_host_sync_ack_program_instructions[0] | pio_encode_delay(negate_delay);
    SCSI_PIO->instr_mem[base + 1] = scsi_host_sync_ack_program_instructions[1] | pio_encode_delay(assert_delay);
    sm_config_set_clkdiv_int_frac(&g_scsi_host.pio_cfg_sync_ack, clkdiv, 0);

    dbgmsg("Synchronous transfer timing: period ", (int)period_ns, " ns, ACK assertion ",
           (int)assert_cycles, " + negation ", (int)negate_cycles, " cycles, clkdiv ", (int)clkdiv);
}

void scsi_accel_host_set_sync_mode(int syncPeriod, int syncOffset)
{
    pio_set_sm_mask_enabled(SCSI_PIO, SCSI_SYNC_CAPTURE_SM_MASK | (1u << SCSI_SYNC_ACK_SM), false);
    g_scsi_host.sync_armed = false;

    if (syncOffset <= 0 || syncPeriod <= 0)
    {
        g_scsi_host.syncOffset = 0;
        return;
    }

    if (syncPeriod != g_scsi_host.syncPeriod)
    {
        g_scsi_host.syncPeriod = syncPeriod;
        scsi_accel_host_setup_sync_timing(syncPeriod);
    }

    g_scsi_host.syncOffset = syncOffset;
    pio_sm_init(SCSI_PIO, SCSI_SYNC_REQ_SM, g_scsi_host.pio_offset_sync_data, &g_scsi_host.pio_cfg_sync_data);
    pio_sm_init(SCSI_PIO, SCSI_SYNC_TOKEN_SM, g_scsi_host.pio_offset_sync_token, &g_scsi_host.pio_cfg_sync_token);
}

void scsi_accel_host_sync_arm()
{
    if (g_scsi_host.syncOffset == 0) return;

    // Both capture state machines must see the same REQ pulses, so restart them together
    pio_set_sm_mask_enabled(SCSI_PIO, SCSI_SYNC_CAPTURE_SM_MASK, false);
    pio_sm_clear_fifos(SCSI_PIO, SCSI_SYNC_REQ_SM);
    pio_sm_clear_fifos(SCSI_PIO, SCSI_SYNC_TOKEN_SM);
    pio_restart_sm_mask(SCSI_PIO, SCSI_SYNC_CAPTURE_SM_MASK);
    pio_sm_exec(SCSI_PIO, SCSI_SYNC_REQ_SM, pio_encode_jmp(g_scsi_host.pio_offset_sync_data));
    pio_sm_exec(SCSI_PIO, SCSI_SYNC_TOKEN_SM, pio_encode_jmp(g_scsi_host.pio_offset_sync_token));
    SCSI_PIO->fdebug = SCSI_SYNC_CAPTURE_SM_MASK << PIO_FDEBUG_RXSTALL_LSB;
    pio_set_sm_mask_enabled(SCSI_PIO, SCSI_SYNC_CAPTURE_SM_MASK, true);
    g_scsi_host.sync_armed = true;
}

bool scsi_accel_host_sync_req_pending()
{
    return g_scsi_host.sync_armed && !pio_sm_is_rx_fifo_empty(SCSI_PIO, SCSI_SYNC_REQ_SM);
}

// Stop REQ capture without discarding captured pulses.
// Returns false if capture was not running.
bool scsi_accel_host_sync_pause()
{
    if (!g_scsi_host.sync_armed) return false;
    pio_set_sm_mask_enabled(SCSI_PIO, SCSI_SYNC_CAPTURE_SM_MASK, false);
    return true;
}

// Continue REQ capture stopped by scsi_accel_host_sync_pause()
void scsi_accel_host_sync_resume()
{
    pio_set_sm_mask_enabled(SCSI_PIO, SCSI_SYNC_CAPTURE_SM_MASK, true);
}


// Hand the ACK pin over to the ACK pulse generator
static void scsi_accel_host_sync_ack_start()
{
    pio_sm_init(SCSI_PIO, SCSI_SYNC_ACK_SM, g_scsi_host.pio_offset_sync_ack, &g_scsi_host.pio_cfg_sync_ack);
    pio_sm_set_pins_with_mask(SCSI_PIO, SCSI_SYNC_ACK_SM, 1u << SCSI_OUT_ACK, 1u << SCSI_OUT_ACK);
    pio_sm_set_pindirs_with_mask(SCSI_PIO, SCSI_SYNC_ACK_SM, 1u << SCSI_OUT_ACK, 1u << SCSI_OUT_ACK);
    iobank0_hw->io[SCSI_OUT_ACK].ctrl = GPIO_FUNC_PIO0;
    pio_sm_set_enabled(SCSI_PIO, SCSI_SYNC_ACK_SM, true);
}

// Wait for the ACK pulses to finish and return the ACK pin to software control
static void scsi_accel_host_sync_ack_stop()
{
    // The TX stall flag gets set when the state machine is waiting on an empty FIFO,
    // i.e. it has generated all the pulses it was given.
    uint32_t stall_mask = 1u << (PIO_FDEBUG_TXSTALL_LSB + SCSI_SYNC_ACK_SM);
    SCSI_PIO->fdebug = stall_mask;
    uint32_t start = time_us_32();
    while (!(SCSI_PIO->fdebug & stall_mask))
    {
        if ((uint32_t)(time_us_32() - start) > 1000)
        {
            logmsg("scsi_accel_host_sync_read: timeout waiting for ACK pulses to finish");
            break;
        }
    }

    SCSI_OUT(ACK, 0);
    iobank0_hw->io[SCSI_OUT_ACK].ctrl = GPIO_FUNC_SIO;
    pio_sm_set_enabled(SCSI_PIO, SCSI_SYNC_ACK_SM, false);
}

// Phase signals for checking the data phase with a single GPIO read.
// The signals are active low, so a negated signal reads as 1.
static_assert(SCSI_IN_IO < 32 && SCSI_IN_CD < 32 && SCSI_IN_MSG < 32, "Phase signals must be in the low GPIO bank");
#define SCSI_PHASE_PINS_MASK ((1u << SCSI_IN_IO) | (1u << SCSI_IN_CD) | (1u << SCSI_IN_MSG))
#define SCSI_PHASE_PINS_DATA_IN ((1u << SCSI_IN_CD) | (1u << SCSI_IN_MSG))
#define SCSI_PHASE_PINS_DATA_OUT SCSI_PHASE_PINS_MASK

// Called when there is nothing to transfer, or the bus is not in the expected phase.
// Waits for a short while if the phase signals look wrong, as some drives glitch them.
// Returns true if the transfer should be aborted.
static bool scsi_accel_host_sync_check_abort(const char *func, bool data_in, uint32_t start_time, volatile int *resetFlag)
{
    if (*resetFlag)
    {
        dbgmsg(func, ": Aborting due to reset request");
        return true;
    }

    if ((uint32_t)(millis() - start_time) > 10000)
    {
        dbgmsg(func, ": Aborting due to timeout");
        return true;
    }

    int debounce = 100;
    while (debounce > 0 && (SCSI_IN(IO) != (int)data_in || SCSI_IN(CD) || SCSI_IN(MSG)))
    {
        debounce--;
        delayMicroseconds(100);
    }

    if (debounce == 0)
    {
        dbgmsg(func, ": aborting because target switched transfer phase (IO: ",
            (int)SCSI_IN(IO), ", CD: ", (int)SCSI_IN(CD), ", MSG: ", (int)SCSI_IN(MSG), ")");
        return true;
    }

    return false;
}

// Synchronous DATA IN with DMA, see the description in scsi_accel_host_RP2MCU.pio.
// The CPU only waits for the transfer to finish, so the REQ/ACK handshake runs at
// the speed of the target and the negotiated timing.
static uint32_t scsi_accel_host_sync_read_dma(uint8_t *buf, uint32_t transfers, uint32_t bytes_per_transfer,
                                              int *parityError, volatile int *resetFlag)
{
    const int dma_data = g_scsi_host.dma_data;
    const int dma_token = g_scsi_host.dma_token;

    scsi_accel_host_sync_ack_start();

    // Data capture FIFO to memory. Bits 0-7 (8-bit bus) or 0-15 (16-bit bus)
    // of each word are the data with the correct polarity.
    dma_channel_config cfg = dma_channel_get_default_config(dma_data);
    channel_config_set_transfer_data_size(&cfg, (bytes_per_transfer == 2) ? DMA_SIZE_16 : DMA_SIZE_8);
    channel_config_set_read_increment(&cfg, false);
    channel_config_set_write_increment(&cfg, true);
    channel_config_set_dreq(&cfg, pio_get_dreq(SCSI_PIO, SCSI_SYNC_REQ_SM, false));
    channel_config_set_high_priority(&cfg, true);
    dma_channel_configure(dma_data, &cfg, buf, &SCSI_PIO->rxf[SCSI_SYNC_REQ_SM], transfers, true);

    // Token capture FIFO to the ACK generator, which sends one ACK per word.
    // The words are the raw data and parity bits as read from the pins. Each valid
    // transfer has an even number of 1 bits in each byte lane, so the XOR of all
    // the bits that the sniffer calculates is 0 if there are no parity errors.
    cfg = dma_channel_get_default_config(dma_token);
    channel_config_set_transfer_data_size(&cfg, DMA_SIZE_32);
    channel_config_set_read_increment(&cfg, false);
    channel_config_set_write_increment(&cfg, false);
    channel_config_set_dreq(&cfg, pio_get_dreq(SCSI_PIO, SCSI_SYNC_TOKEN_SM, false));
    channel_config_set_high_priority(&cfg, true);
    channel_config_set_sniff_enable(&cfg, true);
    dma_sniffer_set_data_accumulator(0);
    dma_sniffer_enable(dma_token, DMA_SNIFF_CTRL_CALC_VALUE_EVEN, false);
    dma_channel_configure(dma_token, &cfg, &SCSI_PIO->txf[SCSI_SYNC_ACK_SM],
                          &SCSI_PIO->rxf[SCSI_SYNC_TOKEN_SM], transfers, true);

    // Wait for the data to arrive. The target can only leave DATA IN phase after it
    // has received an ACK for every REQ, so the phase is checked only while the
    // transfer is not making progress.
    bool aborted = false;
    uint32_t prev_remaining = transfers;
    uint32_t last_progress = millis();
    while (dma_channel_is_busy(dma_data))
    {
        uint32_t remaining = dma_channel_hw_addr(dma_data)->transfer_count;
        if (remaining != prev_remaining)
        {
            prev_remaining = remaining;
            last_progress = millis();
        }
        else if (scsi_accel_host_sync_check_abort("scsi_accel_host_sync_read", true, last_progress, resetFlag))
        {
            aborted = true;
            break;
        }
    }

    if (!aborted)
    {
        // Both state machines capture the same REQ pulses, so the token
        // transfer finishes at the same time as the data transfer.
        uint32_t start = time_us_32();
        while (dma_channel_is_busy(dma_token))
        {
            if ((uint32_t)(time_us_32() - start) > 1000)
            {
                logmsg("scsi_accel_host_sync_read: token transfer did not finish");
                aborted = true;
                break;
            }
        }
    }

    if (aborted)
    {
        dma_channel_abort(dma_token);
        dma_channel_abort(dma_data);
    }

    uint32_t parity = dma_sniffer_get_data_accumulator();
    dma_sniffer_disable();
    scsi_accel_host_sync_ack_stop();

    uint32_t received = (uint8_t*)dma_channel_hw_addr(dma_data)->write_addr - buf;

    // The data capture FIFO can only fill up if the DMA falls far behind the bus.
    // The state machine would then stall and miss REQ pulses that still get an ACK.
    if (SCSI_PIO->fdebug & (1u << (PIO_FDEBUG_RXSTALL_LSB + SCSI_SYNC_REQ_SM)))
    {
        logmsg("scsi_accel_host_sync_read: data capture FIFO overflow");
        return 0;
    }

    // This doesn't detect if there is even number of parity errors in block.
    if (parityError && (parity & 1))
    {
        logmsg("Parity error in scsi_accel_host_sync_read()");
        *parityError = 1;
    }

    return received;
}

// Synchronous DATA IN with the CPU copying the data and handing words to the ACK generator.
// Used when the DMA path can't handle the transfer.
static uint32_t scsi_accel_host_sync_read_cpu(uint8_t *buf, uint32_t count, int *parityError, int busWidth, volatile int *resetFlag)
{
#ifdef ZULUSCSI_WIDE
    const uint32_t bytes_per_transfer = (busWidth == 0) ? 1 : 2;
#else
    const uint32_t bytes_per_transfer = 1;
    (void)busWidth;
#endif
    const uint32_t transfers = (count + bytes_per_transfer - 1) / bytes_per_transfer;

    // The parity check functions take the inverted XOR of the raw words
    uint32_t paritycheck = 0xFFFFFFFF;

    scsi_accel_host_sync_ack_start();

    uint8_t *dst = buf;
#ifdef ZULUSCSI_WIDE
    uint8_t *end = buf + count;
#endif
    uint32_t done = 0;
    uint32_t idle_polls = 0;
    uint32_t start_time = millis();
    while (done < transfers)
    {
        // The phase is checked after reading the FIFO levels. The target can only leave
        // DATA IN phase after it has received an ACK for every REQ, so if the phase
        // is still DATA IN, all the captured words belong to this data phase.
        uint32_t available = pio_sm_get_rx_fifo_level(SCSI_PIO, SCSI_SYNC_REQ_SM);
        uint32_t tokens = pio_sm_get_rx_fifo_level(SCSI_PIO, SCSI_SYNC_TOKEN_SM);
        if (tokens < available) available = tokens;
        if (available == 0 || (sio_hw->gpio_in & SCSI_PHASE_PINS_MASK) != SCSI_PHASE_PINS_DATA_IN)
        {
            // Check the slower abort conditions only occasionally, to keep the
            // delay from a REQ to its ACK short when the target is waiting for it.
            if (++idle_polls >= 64)
            {
                idle_polls = 0;
                if (scsi_accel_host_sync_check_abort("scsi_accel_host_sync_read", true, start_time, resetFlag))
                {
                    break;
                }
            }
            continue;
        }

        if (available > transfers - done)
        {
            // Leave any extra transfers unacknowledged in the FIFOs
            available = transfers - done;
        }

        for (uint32_t i = 0; i < available; i++)
        {
            uint32_t word = pio_sm_get(SCSI_PIO, SCSI_SYNC_REQ_SM);
            paritycheck ^= pio_sm_get(SCSI_PIO, SCSI_SYNC_TOKEN_SM);
            // The data capture has already corrected the bus polarity
            *dst++ = (uint8_t)word;
#ifdef ZULUSCSI_WIDE
            if (bytes_per_transfer == 2 && dst < end)
            {
                *dst++ = (uint8_t)(word >> 8);
            }
#endif
        }

        // The words have left the FIFOs, so they have room for the REQs that these ACKs allow
        for (uint32_t i = 0; i < available; i++)
        {
            pio_sm_put_blocking(SCSI_PIO, SCSI_SYNC_ACK_SM, 0);
        }
        done += available;
    }

    scsi_accel_host_sync_ack_stop();

    if (parityError)
    {
#ifdef ZULUSCSI_WIDE
        bool parity_ok;
        if (busWidth == 0)
            parity_ok = scsi_check_parity(paritycheck);
        else
            parity_ok = scsi_check_parity_16bit(paritycheck);
#else
        // Words have the data in bits 0-8 and the rest is zero
        bool parity_ok = scsi_check_parity(paritycheck & 0xFFFF);
#endif

        // This doesn't detect if there is even number of parity errors in block.
        if (!parity_ok)
        {
            logmsg("Parity error in scsi_accel_host_sync_read(): ", paritycheck);
            *parityError = 1;
        }
    }

    return dst - buf;
}

uint32_t scsi_accel_host_sync_read(uint8_t *buf, uint32_t count, int *parityError, int busWidth, volatile int *resetFlag)
{
    if (!g_scsi_host.sync_armed)
    {
        // Any REQ pulses sent before this point would have been missed
        logmsg("scsi_accel_host_sync_read: REQ capture was not running");
        return 0;
    }

    if (count == 0)
    {
        return 0;
    }

#ifdef ZULUSCSI_WIDE
    // DMA handles 16-bit transfers of whole words. On an 8-bit transfer the parity
    // check must ignore the unused upper byte lane, which is done in software.
    const uint32_t bytes_per_transfer = 2;
    bool use_dma = (busWidth != 0 && (count & 1) == 0 && ((uint32_t)buf & 1) == 0);
#else
    const uint32_t bytes_per_transfer = 1;
    bool use_dma = true;
#endif

    if (use_dma && g_scsi_host.dma_data >= 0 && g_scsi_host.dma_token >= 0)
    {
        return scsi_accel_host_sync_read_dma(buf, count / bytes_per_transfer, bytes_per_transfer, parityError, resetFlag);
    }
    else
    {
        return scsi_accel_host_sync_read_cpu(buf, count, parityError, busWidth, resetFlag);
    }
}

uint32_t scsi_accel_host_sync_write(const uint8_t *buf, uint32_t count, int busWidth, volatile int *resetFlag)
{
    if (!g_scsi_host.sync_armed)
    {
        // Any REQ pulses sent before this point would have been missed
        logmsg("scsi_accel_host_sync_write: REQ capture was not running");
        return 0;
    }

    const uint32_t setup_cycles = g_scsi_host.sync_setup_cycles;
    const uint32_t assert_cycles = g_scsi_host.sync_assert_cycles;
    const uint32_t negate_cycles = g_scsi_host.sync_negate_cycles;

    uint32_t i = 0;
    uint32_t idle_polls = 0;
    uint32_t start_time = millis();
    while (i < count)
    {
        // Each captured word is one REQ pulse, which is answered with one transfer.
        // The data words sampled by the capture state machines are not used, but
        // both FIFOs are emptied to keep them in step for a following DATA IN phase.
        // As in scsi_accel_host_sync_read(), the phase is checked after the FIFOs.
        bool have_req = !pio_sm_is_rx_fifo_empty(SCSI_PIO, SCSI_SYNC_REQ_SM) &&
                        !pio_sm_is_rx_fifo_empty(SCSI_PIO, SCSI_SYNC_TOKEN_SM);
        if (!have_req || (sio_hw->gpio_in & SCSI_PHASE_PINS_MASK) != SCSI_PHASE_PINS_DATA_OUT)
        {
            if (++idle_polls >= 64)
            {
                idle_polls = 0;
                if (scsi_accel_host_sync_check_abort("scsi_accel_host_sync_write", false, start_time, resetFlag))
                {
                    break;
                }
            }
            continue;
        }

        (void)pio_sm_get(SCSI_PIO, SCSI_SYNC_REQ_SM);
        (void)pio_sm_get(SCSI_PIO, SCSI_SYNC_TOKEN_SM);

        uint32_t value = buf[i++];
#ifdef ZULUSCSI_WIDE
        if (busWidth != 0)
        {
            if (i < count) value |= (uint32_t)buf[i] << 8;
            i++;
        }
#else
        (void)busWidth;
#endif

        // Drive the data, wait for deskew + cable skew, then pulse ACK.
        // The data stays on the bus until the next transfer, which is at least
        // one transfer period later, so the hold time is met.
        SCSI_OUT_DATA(value);
        busy_wait_at_least_cycles(setup_cycles);
        SCSI_OUT(ACK, 1);
        busy_wait_at_least_cycles(assert_cycles);
        SCSI_OUT(ACK, 0);
        busy_wait_at_least_cycles(negate_cycles);
    }

    SCSI_RELEASE_DATA_REQ();

    return (i > count) ? count : i;
}

void scsi_accel_host_init()
{
    // Stop the state machines before reloading the programs
    pio_set_sm_mask_enabled(SCSI_PIO, (1u << SCSI_SM) | SCSI_SYNC_CAPTURE_SM_MASK | (1u << SCSI_SYNC_ACK_SM), false);
    g_scsi_host.syncPeriod = 0;
    g_scsi_host.syncOffset = 0;
    g_scsi_host.sync_armed = false;

    g_scsi_host_state = SCSIHOST_IDLE;
    scsi_accel_host_config_gpio();

    if (!g_scsi_host.dma_claimed)
    {
        g_scsi_host.dma_data = dma_claim_unused_channel(false);
        g_scsi_host.dma_token = dma_claim_unused_channel(false);
        g_scsi_host.dma_claimed = true;
        if (g_scsi_host.dma_data < 0 || g_scsi_host.dma_token < 0)
        {
            logmsg("scsi_accel_host_init: no free DMA channels, synchronous reads will be slower");
        }
    }

    // Load PIO programs
    pio_clear_instruction_memory(SCSI_PIO);

#ifdef ZULUSCSI_WIDE
    // Asynchronous SCSI read
    const pio_program_t *program = &scsi_host_async_read_wide_program;
    // Synchronous REQ capture. GPIO input inversion corrects the data polarity,
    // so the same program works for both the data and the tokens.
    const pio_program_t *sync_token_program = &scsi_host_sync_read_wide_program;
    const uint sync_token_bits = 18;
#else
    // Asynchronous SCSI read
    const pio_program_t *program = &scsi_host_async_read_program;
    // Synchronous REQ capture, raw for tokens and inverted for data
    const pio_program_t *sync_token_program = &scsi_host_sync_read_program;
    const uint sync_token_bits = 9;
#endif

    g_scsi_host.pio_offset_async_read = pio_add_program(SCSI_PIO, program);

    // Rewrite REQ pin based on IO assignment
    //    wait 0 gpio REQ             side 1  ; Wait for REQ low
    uint16_t instr = pio_encode_wait_gpio(false, SCSI_IN_REQ) | pio_encode_sideset(1, 1);
    SCSI_PIO->instr_mem[g_scsi_host.pio_offset_async_read + 2] = instr;
    instr =   pio_encode_wait_gpio(true, SCSI_IN_REQ) | pio_encode_sideset(1, 0);
    SCSI_PIO->instr_mem[g_scsi_host.pio_offset_async_read + 5] = instr;

    g_scsi_host.pio_cfg_async_read = scsi_host_async_read_program_get_default_config(g_scsi_host.pio_offset_async_read);
    sm_config_set_in_pins(&g_scsi_host.pio_cfg_async_read, SCSI_IO_DB0);
    sm_config_set_sideset_pins(&g_scsi_host.pio_cfg_async_read, SCSI_OUT_ACK);
    sm_config_set_out_shift(&g_scsi_host.pio_cfg_async_read, true, false, 32);
    sm_config_set_in_shift(&g_scsi_host.pio_cfg_async_read, true, true, 32);

    // Synchronous REQ capture, one FIFO word per transfer with data in the low bits.
    // The joined RX FIFOs are 8 words deep, which limits the REQ/ACK offset.
    static_assert(SCSI_HOST_MAX_SYNC_OFFSET <= 8, "REQ/ACK offset must fit in the RX FIFO");
    g_scsi_host.pio_offset_sync_token = pio_add_program(SCSI_PIO, sync_token_program);
    SCSI_PIO->instr_mem[g_scsi_host.pio_offset_sync_token + 0] = pio_encode_wait_gpio(false, SCSI_IN_REQ);
    SCSI_PIO->instr_mem[g_scsi_host.pio_offset_sync_token + 2] = pio_encode_wait_gpio(true, SCSI_IN_REQ);
    g_scsi_host.pio_cfg_sync_token = scsi_host_sync_read_program_get_default_config(g_scsi_host.pio_offset_sync_token);
    sm_config_set_in_pins(&g_scsi_host.pio_cfg_sync_token, SCSI_IO_DB0);
    sm_config_set_in_shift(&g_scsi_host.pio_cfg_sync_token, false, true, sync_token_bits);
    sm_config_set_fifo_join(&g_scsi_host.pio_cfg_sync_token, PIO_FIFO_JOIN_RX);

#ifdef ZULUSCSI_WIDE
    g_scsi_host.pio_offset_sync_data = g_scsi_host.pio_offset_sync_token;
    g_scsi_host.pio_cfg_sync_data = g_scsi_host.pio_cfg_sync_token;
#else
    g_scsi_host.pio_offset_sync_data = pio_add_program(SCSI_PIO, &scsi_host_sync_read_inv_program);
    SCSI_PIO->instr_mem[g_scsi_host.pio_offset_sync_data + 0] = pio_encode_wait_gpio(false, SCSI_IN_REQ);
    SCSI_PIO->instr_mem[g_scsi_host.pio_offset_sync_data + 3] = pio_encode_wait_gpio(true, SCSI_IN_REQ);
    g_scsi_host.pio_cfg_sync_data = scsi_host_sync_read_inv_program_get_default_config(g_scsi_host.pio_offset_sync_data);
    sm_config_set_in_pins(&g_scsi_host.pio_cfg_sync_data, SCSI_IO_DB0);
    sm_config_set_in_shift(&g_scsi_host.pio_cfg_sync_data, false, false, 32);
    sm_config_set_fifo_join(&g_scsi_host.pio_cfg_sync_data, PIO_FIFO_JOIN_RX);
#endif

    // ACK pulse generator for synchronous DATA IN.
    // The joined TX FIFO holds all words that can be waiting for an ACK.
    g_scsi_host.pio_offset_sync_ack = pio_add_program(SCSI_PIO, &scsi_host_sync_ack_program);
    g_scsi_host.pio_cfg_sync_ack = scsi_host_sync_ack_program_get_default_config(g_scsi_host.pio_offset_sync_ack);
    sm_config_set_sideset_pins(&g_scsi_host.pio_cfg_sync_ack, SCSI_OUT_ACK);
    sm_config_set_out_shift(&g_scsi_host.pio_cfg_sync_ack, true, false, 32);
    sm_config_set_fifo_join(&g_scsi_host.pio_cfg_sync_ack, PIO_FIFO_JOIN_TX);
}

#endif // PLATFORM_HAS_INITIATOR_MODE
