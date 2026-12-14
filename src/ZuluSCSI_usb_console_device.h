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

// USB serial console device information submenu.
// Lists every configured SCSI device, shows basic information about a selected
// device, and shows live transfer throughput for one or all devices.
// Driven by the platform's usb_input_poll() / serial_menu() machinery.

#pragma once

// Returns true while the device submenu is active.
// The platform serial_menu() checks this to route incoming characters here
// instead of processing them as top-level console commands.
bool serialDeviceMenuActive();

// Feed one character received from the USB serial port into the submenu.
// Only called when serialDeviceMenuActive() returns true.
void serialDeviceMenuProcess(char c);

// Enter the device submenu. Called by serial_menu() after the user confirms
// the command with 'y'.
void serialDeviceMenuEnter();

// Update the throughput line while it is shown. Never waits for the USB serial
// port, so it can be called from the main loop and during SCSI transfers.
void serialDeviceMenuPoll();
