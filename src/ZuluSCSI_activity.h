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

// Tracks SCSI data transfer throughput for each target and for all targets combined.
//
// "Read" is data sent to the host in the DATA IN phase (host reads from the device),
// "write" is data received from the host in the DATA OUT phase (host writes to the
// device), and "combined" is read + write. Rates are in kB/s (1000 bytes per second),
// averaged over OUTPUT_INTERVAL_MS.
//
// The byte counters are updated by the platform's SCSI PHY code when a data transfer
// starts. poll() turns them into rates and must be called regularly from the main loop.
//
// The PHY code also marks the start and end of each DATA IN and DATA OUT phase,
// passing a running total of microseconds the SCSI DMA spent moving data. That
// gives the "SCSI" rate for the data phases that ended in the interval: bytes
// divided by the time the DMA was actually transferring. It leaves out command,
// status and message phases, the time between commands and the time a data phase
// waited for the SD card.

#pragma once

#include <stdint.h>
#include "ZuluSCSI_platform.h"

extern "C" {
#include <scsi2sd.h>
}

class ScsiActivity
{
public:
    static constexpr int NUM_TARGETS = S2S_MAX_TARGETS;
    // Pass as target to the getters for all targets combined
    static constexpr int ALL_TARGETS = NUM_TARGETS;

    // Interval over which rates are averaged
    static constexpr uint32_t OUTPUT_INTERVAL_MS = 1000;

    ScsiActivity();

    // Count bytes sent to the host in the DATA IN phase
    inline void add_read(int target, uint32_t bytes)
    {
        if ((unsigned)target < NUM_TARGETS) m_read_bytes[target] += bytes;
        m_phase_bytes += bytes;
    }

    // Count bytes received from the host in the DATA OUT phase
    inline void add_write(int target, uint32_t bytes)
    {
        if ((unsigned)target < NUM_TARGETS) m_write_bytes[target] += bytes;
        m_phase_bytes += bytes;
    }

    // A DATA IN (read == true) or DATA OUT phase started for target. Ends any
    // phase still open. transfer_us is the PHY's running total of transfer time.
    void begin_data_phase(int target, bool read, uint32_t transfer_us);

    // The current data phase, if any, ended
    void end_data_phase(uint32_t transfer_us);

    // Recalculate the rates once the output interval has elapsed
    void poll();

    // Latest overall rates in kB/s. target is a SCSI ID or ALL_TARGETS.
    uint32_t read_kBps(int target = ALL_TARGETS) const;
    uint32_t write_kBps(int target = ALL_TARGETS) const;
    uint32_t combined_kBps(int target = ALL_TARGETS) const;

    // Latest rates in kB/s while the SCSI DMA was transferring, 0 if there was none
    uint32_t read_scsi_kBps(int target = ALL_TARGETS) const;
    uint32_t write_scsi_kBps(int target = ALL_TARGETS) const;

    // Incremented each time poll() computes new rates
    uint32_t sample_count() const { return m_sample_count; }

private:
    uint64_t m_read_bytes[NUM_TARGETS];
    uint64_t m_write_bytes[NUM_TARGETS];
    uint64_t m_prev_read_bytes[NUM_TARGETS];
    uint64_t m_prev_write_bytes[NUM_TARGETS];

    // Bytes and transfer microseconds of completed data phases since the last poll()
    uint64_t m_read_phase_bytes[NUM_TARGETS];
    uint64_t m_write_phase_bytes[NUM_TARGETS];
    uint64_t m_read_transfer_us[NUM_TARGETS];
    uint64_t m_write_transfer_us[NUM_TARGETS];

    // Data phase in progress
    bool     m_phase_active;
    bool     m_phase_read;
    int      m_phase_target;
    uint32_t m_phase_start_transfer_us;
    uint32_t m_phase_bytes;

    uint32_t m_read_kBps[NUM_TARGETS + 1];
    uint32_t m_write_kBps[NUM_TARGETS + 1];
    uint32_t m_read_scsi_kBps[NUM_TARGETS + 1];
    uint32_t m_write_scsi_kBps[NUM_TARGETS + 1];
    uint32_t m_sample_count;
    uint32_t m_last_sample_us;
};

extern ScsiActivity g_scsi_activity;
