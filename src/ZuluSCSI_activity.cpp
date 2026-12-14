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

#include "ZuluSCSI_activity.h"
#include <string.h>

ScsiActivity g_scsi_activity;

ScsiActivity::ScsiActivity()
{
    memset(m_read_bytes, 0, sizeof(m_read_bytes));
    memset(m_write_bytes, 0, sizeof(m_write_bytes));
    memset(m_prev_read_bytes, 0, sizeof(m_prev_read_bytes));
    memset(m_prev_write_bytes, 0, sizeof(m_prev_write_bytes));
    memset(m_read_phase_bytes, 0, sizeof(m_read_phase_bytes));
    memset(m_write_phase_bytes, 0, sizeof(m_write_phase_bytes));
    memset(m_read_transfer_us, 0, sizeof(m_read_transfer_us));
    memset(m_write_transfer_us, 0, sizeof(m_write_transfer_us));
    memset(m_read_kBps, 0, sizeof(m_read_kBps));
    memset(m_write_kBps, 0, sizeof(m_write_kBps));
    memset(m_read_scsi_kBps, 0, sizeof(m_read_scsi_kBps));
    memset(m_write_scsi_kBps, 0, sizeof(m_write_scsi_kBps));
    m_phase_active = false;
    m_phase_read = false;
    m_phase_target = 0;
    m_phase_start_transfer_us = 0;
    m_phase_bytes = 0;
    m_sample_count = 0;
    m_last_sample_us = 0;
}

void ScsiActivity::begin_data_phase(int target, bool read, uint32_t transfer_us)
{
    end_data_phase(transfer_us);
    if ((unsigned)target >= NUM_TARGETS)
        return;

    m_phase_active = true;
    m_phase_read = read;
    m_phase_target = target;
    m_phase_bytes = 0;
    m_phase_start_transfer_us = transfer_us;
}

void ScsiActivity::end_data_phase(uint32_t transfer_us)
{
    if (!m_phase_active)
        return;

    m_phase_active = false;
    uint32_t moving_us = transfer_us - m_phase_start_transfer_us;

    if (m_phase_read)
    {
        m_read_phase_bytes[m_phase_target] += m_phase_bytes;
        m_read_transfer_us[m_phase_target] += moving_us;
    }
    else
    {
        m_write_phase_bytes[m_phase_target] += m_phase_bytes;
        m_write_transfer_us[m_phase_target] += moving_us;
    }
}

// Bytes per millisecond is the same as kB/s
static uint32_t rate_kBps(uint64_t bytes, uint64_t us)
{
    return us ? (uint32_t)(bytes * 1000 / us) : 0;
}

void ScsiActivity::poll()
{
    uint32_t now = micros();
    uint32_t elapsed_us = now - m_last_sample_us;
    if (elapsed_us < OUTPUT_INTERVAL_MS * 1000)
    {
        return;
    }

    uint64_t total_read = 0;
    uint64_t total_write = 0;
    uint64_t total_read_phase_bytes = 0;
    uint64_t total_write_phase_bytes = 0;
    uint64_t total_read_transfer_us = 0;
    uint64_t total_write_transfer_us = 0;

    for (int i = 0; i < NUM_TARGETS; i++)
    {
        uint64_t read = m_read_bytes[i] - m_prev_read_bytes[i];
        uint64_t write = m_write_bytes[i] - m_prev_write_bytes[i];
        m_prev_read_bytes[i] += read;
        m_prev_write_bytes[i] += write;
        total_read += read;
        total_write += write;

        m_read_kBps[i] = rate_kBps(read, elapsed_us);
        m_write_kBps[i] = rate_kBps(write, elapsed_us);

        m_read_scsi_kBps[i] = rate_kBps(m_read_phase_bytes[i], m_read_transfer_us[i]);
        m_write_scsi_kBps[i] = rate_kBps(m_write_phase_bytes[i], m_write_transfer_us[i]);

        total_read_phase_bytes += m_read_phase_bytes[i];
        total_write_phase_bytes += m_write_phase_bytes[i];
        total_read_transfer_us += m_read_transfer_us[i];
        total_write_transfer_us += m_write_transfer_us[i];
        m_read_phase_bytes[i] = 0;
        m_write_phase_bytes[i] = 0;
        m_read_transfer_us[i] = 0;
        m_write_transfer_us[i] = 0;
    }

    m_read_kBps[ALL_TARGETS] = rate_kBps(total_read, elapsed_us);
    m_write_kBps[ALL_TARGETS] = rate_kBps(total_write, elapsed_us);
    m_read_scsi_kBps[ALL_TARGETS] = rate_kBps(total_read_phase_bytes, total_read_transfer_us);
    m_write_scsi_kBps[ALL_TARGETS] = rate_kBps(total_write_phase_bytes, total_write_transfer_us);

    m_last_sample_us = now;
    m_sample_count++;
}

uint32_t ScsiActivity::read_kBps(int target) const
{
    return ((unsigned)target <= ALL_TARGETS) ? m_read_kBps[target] : 0;
}

uint32_t ScsiActivity::write_kBps(int target) const
{
    return ((unsigned)target <= ALL_TARGETS) ? m_write_kBps[target] : 0;
}

uint32_t ScsiActivity::combined_kBps(int target) const
{
    return read_kBps(target) + write_kBps(target);
}

uint32_t ScsiActivity::read_scsi_kBps(int target) const
{
    return ((unsigned)target <= ALL_TARGETS) ? m_read_scsi_kBps[target] : 0;
}

uint32_t ScsiActivity::write_scsi_kBps(int target) const
{
    return ((unsigned)target <= ALL_TARGETS) ? m_write_scsi_kBps[target] : 0;
}
