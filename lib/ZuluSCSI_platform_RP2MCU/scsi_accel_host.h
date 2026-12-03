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

#pragma once

#include <stdint.h>

void scsi_accel_host_init();

// Read data from SCSI bus using asynchronous handshake.
// Number of bytes to read must be divisible by two.
uint32_t scsi_accel_host_read(uint8_t *buf, uint32_t count, int *parityError, int busWidth, volatile int *resetFlag);

// Largest REQ/ACK offset that the synchronous transfer logic can handle.
// It is limited by the depth of the joined PIO RX FIFO.
#define SCSI_HOST_MAX_SYNC_OFFSET 8

// Configure the synchronous transfer agreement used for data phases with
// the currently selected target. syncOffset 0 selects asynchronous mode.
// syncPeriod is the transfer period factor from the SDTR message (period / 4 ns).
// Also stops any REQ capture that is in progress.
void scsi_accel_host_set_sync_mode(int syncPeriod, int syncOffset);

// (Re)start capturing REQ pulses, discarding any previously captured.
// In synchronous mode the target can send REQ pulses as soon as it enters a
// data phase, so this must be called before ACK is negated on the last byte
// of the preceding asynchronous phase.
void scsi_accel_host_sync_arm();

// Returns true if REQ pulses have been captured that have not been processed yet.
bool scsi_accel_host_sync_req_pending();

// Stop and continue REQ capture, keeping the pulses captured so far.
// Used while the REQ input does not show the bus state.
// Pause returns false if capture was not running.
bool scsi_accel_host_sync_pause();
void scsi_accel_host_sync_resume();

// Receive data in synchronous DATA IN phase.
// Returns number of bytes received.
uint32_t scsi_accel_host_sync_read(uint8_t *buf, uint32_t count, int *parityError, int busWidth, volatile int *resetFlag);

// Send data in synchronous DATA OUT phase.
// Returns number of bytes sent.
uint32_t scsi_accel_host_sync_write(const uint8_t *buf, uint32_t count, int busWidth, volatile int *resetFlag);
