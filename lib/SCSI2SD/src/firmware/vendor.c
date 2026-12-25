//	Copyright (C) 2016 Michael McMaster <michael@codesrc.com>
//	Copyright (C) 2024 Jokker <jokker@gmail.com>
//
//	This file is part of SCSI2SD.
//
//	SCSI2SD is free software: you can redistribute it and/or modify
//	it under the terms of the GNU General Public License as published by
//	the Free Software Foundation, either version 3 of the License, or
//	(at your option) any later version.
//
//	SCSI2SD is distributed in the hope that it will be useful,
//	but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//	GNU General Public License for more details.
//
//	You should have received a copy of the GNU General Public License
//	along with SCSI2SD.  If not, see <http://www.gnu.org/licenses/>.

#include "scsi.h"
#include "vendor.h"
#include "disk.h"
#include "diagnostic.h"
#include "toolbox.h"
#include <string.h>

// Callback after the DATA OUT phase is complete.
static void doAssignDiskParameters(void)
{
	if (scsiDev.status == GOOD)
	{
		scsiDev.phase = STATUS;
	}
}

// XEBEC specific commands
// http://www.bitsavers.org/pdf/xebec/104524C_S1410Man_Aug83.pdf
// WD100x seems to be identical to the Xebec but calls this command "Set Parameters"
// http://www.bitsavers.org/pdf/westernDigital/WD100x/79-000004_WD1002-SHD_OEM_Manual_Aug1984.pdf
static void doXebecInitializeDriveCharacteristics()
{
	if (scsiDev.status == GOOD)
	{
		scsiDev.phase = STATUS;
	}
}

static void doJazSetProtection()
{
	// A real Jaz 1GB answers a wrong password with ILLEGAL REQUEST, INVALID FIELD IN
	// PARAMETER LIST (measured). The other errors are guesses.
	int result = scsiDiskJazSetProtection(scsiDev.cdb[1], scsiDev.data, scsiDev.cdb[4]);
	if (result == 0)
	{
		scsiDev.status = GOOD;
		scsiDev.phase = STATUS;
	}
	else
	{
		scsiDev.status = CHECK_CONDITION;
		scsiDev.target->sense.code = ILLEGAL_REQUEST;
		scsiDev.target->sense.asc = result == 1 ? INVALID_FIELD_IN_PARAMETER_LIST : INVALID_FIELD_IN_CDB;
		scsiDev.phase = STATUS;
	}
}

int scsiVendorCommand()
{
	int commandHandled = 1;

	uint8_t command = scsiDev.cdb[0];

	// iomega sense command of the Jaz. Responses were captured from a real
	// Jaz 1GB (J.83) with and without a cartridge, and from a Jaz 2GB (E.17)
	// without a cartridge and with a 1GB and a 2GB cartridge. The data of a 1GB
	// cartridge is the same in both drives, a 2GB cartridge has its own layout.
	if (command == 0x06 && S2S_CFG_IS_JAZ(scsiDev.target->cfg->deviceType))
	{
		static const uint8_t jazSense1[0x60] =
		{
			0x01, 0x5E, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0xD7, 0x00, 0x00, 0x11, 0xD7, 0x41, 0xAF,
			0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1D, 0x00, 0xEA, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
			0x00, 0x02, 0x0F, 0x1E, 0xE4, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF3, 0x00, 0xF3, 0x09, 0xFA, 0x09, 0xFA
		};
		static const uint8_t jazSense2Medium[0x48] =
		{
			0x02, 0x46, 0x00, 0x02, 0x00, 0x00, 0x1F, 0xE8, 0x29, 0x00, 0x00, 0x02, 0x00, 0xFF, 0xFF, 0x00,
			// byte 21 (low nibble): protection state as the Iomega driver 5.1
			// decodes it: 0 none, 2 write protected, 3 write protected with
			// password, 5 read/write protected, 10/11/13 = protection lifted
			// until eject. Filled in below from the state set by command 0C.
			0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00,
			// 22..39: serial number (a made-up value, not the one of a real drive)
			'Z', 'U', 'L', 'U', 'S', 'C', 'S', 'I', '0', '0', '0', '0', '0', '0', '0', '0', '0', '1',
			'J', 'A', 'Z', '1', ' ', ' ', ' ',
			'I', 'O', 'M', '0', '1', '0', '0', 'H',
			'v', '7', '4', ' ', ' ', ' ', ' ',
			0x01, 0x00,
			// 64..71: 67 = used part of the format life (0..255), 68/69 = remaining
			// spare blocks, filled in below. The values are taken from a real drive.
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x11
		};
		// Answers for a 2GB cartridge, captured from a real Jaz 2GB (E.17) drive.
		static const uint8_t jazSense1_2GB[0x60] =
		{
			0x01, 0x5E, 0x02, 0x00, 0x00, 0x07, 0x00, 0x00, 0x1B, 0xFA, 0x00, 0x00, 0x1B, 0x73, 0x60, 0x03,
			0x07, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0xAB, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x01, 0x0F, 0x18, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x1A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
			0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5F, 0xDD, 0x5F, 0xD5, 0x09, 0xEB, 0x09, 0xE9
		};
		static const uint8_t jazSense2Medium2GB[0x48] =
		{
			0x02, 0x46, 0x00, 0x02, 0x00, 0x00, 0x3B, 0xBF, 0x4F, 0x00, 0x00, 0x02, 0x00, 0x5F, 0xD5, 0x00,
			0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00,
			// 22..39: serial number (filled in below)
			'Z', 'U', 'L', 'U', 'S', 'C', 'S', 'I', '0', '0', '0', '0', '0', '0', '0', '0', '0', '1',
			'J', 'A', 'Z', '2', ' ', ' ', ' ',
			'I', 'O', 'M', '0', '3', '0', '0', 'E',
			'v', '1', '7', ' ', ' ', ' ', ' ',
			0x01, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x09, 0xE9, 0x00, 0x12
		};
		static const uint8_t jazSense2NoMedium[0x48] = {0x02, 0x46, 0x00, 0x04};

		int subcommand = scsiDev.cdb[2];
		uint8_t alloc_length = scsiDev.cdb[4];
		int mediumPresent = scsiDiskIsMediumPresent();
		// 3915600 blocks for a 2GB cartridge, 2091050 for a 1GB cartridge
		int is2GBMedium = scsiDev.target->cfg->scsiSectors > 3000000;

		if (subcommand == 0x1 && mediumPresent)
		{
			scsiDev.dataLen = alloc_length < sizeof(jazSense1) ? alloc_length : sizeof(jazSense1);
			memcpy(scsiDev.data, is2GBMedium ? jazSense1_2GB : jazSense1, scsiDev.dataLen);
			scsiDev.phase = DATA_IN;
		}
		else if (subcommand == 0x1)
		{
			// the real drive reports "medium not present" without a cartridge
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = NOT_READY;
			scsiDev.target->sense.asc = MEDIUM_NOT_PRESENT;
			scsiDev.phase = STATUS;
		}
		else if (subcommand == 0x2)
		{
			const uint8_t *src = mediumPresent ? (is2GBMedium ? jazSense2Medium2GB : jazSense2Medium) : jazSense2NoMedium;
			scsiDev.dataLen = alloc_length < sizeof(jazSense2Medium) ? alloc_length : sizeof(jazSense2Medium);
			memcpy(scsiDev.data, src, sizeof(jazSense2Medium));
			if (mediumPresent)
			{
				// Format life: byte 67 is the used part on a scale of 0..255
				// (a real drive with 80 % left reports 0x33 = 20 % of 255).
				// Disk life: bytes 68/69 are the remaining spare blocks. Measured
				// with the Iomega Tools 5.1 (blocks -> shown percentage):
				// 1280 -> 49, 2535 -> 98, 2551 -> 99 (real drive), 2560 -> 100,
				// above 2560 the tool wraps around. Between 1 % and 98 % about 25.6
				// blocks are one percent.
				int formatLife = scsiDiskJazFormatLife();
				int diskLife = scsiDiskJazDiskLife();
				uint16_t spare;
				if (diskLife >= 100) spare = 2560;
				else if (diskLife == 99) spare = 2551;
				else spare = (uint16_t)((256 * (diskLife + 1) + 9) / 10);
				// Bytes 6..8: address of the last block of the medium
				uint32_t lastLba = scsiDev.target->cfg->scsiSectors - 1;
				scsiDev.data[6] = (lastLba >> 16) & 0xFF;
				scsiDev.data[7] = (lastLba >> 8) & 0xFF;
				scsiDev.data[8] = lastLba & 0xFF;
				const char *serial = scsiDiskJazSerial();
				if (serial[0] != 0) memcpy(&scsiDev.data[22], serial, 18);
				scsiDev.data[21] = (scsiDev.data[21] & 0xF0) | (scsiDiskJazProtectionState() & 0x0F);
				scsiDev.data[67] = (uint8_t)(((100 - formatLife) * 255 + 50) / 100);
				scsiDev.data[68] = spare >> 8;
				scsiDev.data[69] = spare & 0xFF;
			}
			scsiDev.phase = DATA_IN;
		}
		else
		{
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
			scsiDev.phase = STATUS;
		}
	}
	else if (command == 0x0C && S2S_CFG_IS_JAZ(scsiDev.target->cfg->deviceType))
	{
		// Set protection, as sent by the Iomega driver 5.1 (read from the driver
		// code, the answers were measured on a real drive): byte 1 = requested state (0 none,
		// 2 write protected, 3 write protected with password, 5 read/write
		// protected with password, 8 lift the protection until eject), byte 4 =
		// length of the password, which follows as data out.
		uint8_t length = scsiDev.cdb[4];
		if (length > 32)
		{
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
			scsiDev.phase = STATUS;
		}
		else if (length > 0)
		{
			scsiDev.dataLen = length;
			scsiDev.phase = DATA_OUT;
			scsiDev.postDataOutHook = doJazSetProtection;
		}
		else
		{
			doJazSetProtection();
		}
	}
	// iomega sense command
	else if (command == 0x06 && scsiDev.target->cfg->deviceType == S2S_CFG_ZIP100)
	{
		int subcommand = scsiDev.cdb[2];
		uint8_t alloc_length = scsiDev.cdb[4];
		scsiDev.phase = DATA_IN;

		// byte 0 is the page
		scsiDev.data[0] = subcommand;

		if (subcommand == 0x1)
		{
			// page is 86 bytes in length
			scsiDev.dataLen = alloc_length < 0x58 ? alloc_length : 0x58;
			memset(&scsiDev.data[1], 0xff, scsiDev.dataLen);
			// byte 1 is the page length minus pagecode and length
			scsiDev.data[1] = scsiDev.dataLen - 2;

			scsiDev.data[2] = 1;
			scsiDev.data[3] = 0;
			scsiDev.data[4] = 0;
			scsiDev.data[5] = 0;
			scsiDev.data[6] = 0x5;
			scsiDev.data[7] = 0xdc;
			scsiDev.data[8] = 0x6;
			scsiDev.data[9] = 0xc;
			scsiDev.data[10] = 0x5;
			scsiDev.data[11] = 0xdc;
			scsiDev.data[12] = 0x6;
			scsiDev.data[13] = 0xc;
			scsiDev.data[14] = 0;
		}
		else if (subcommand == 0x2) {
			// page is 61 bytes in length
			scsiDev.dataLen = alloc_length < 0x3f ? alloc_length : 0x3f;
			memset(&scsiDev.data[1], 0, scsiDev.dataLen);
			// byte 1 is the page length minus pagecode and length
			scsiDev.data[1] = scsiDev.dataLen - 2;

			scsiDev.data[3] = 2;
			scsiDev.data[6] = 0x2;
			scsiDev.data[7] = 0xff;
			scsiDev.data[8] = 0xff;
			// this has something to do with the format/disk life
			// currently this makes it 100%
			scsiDev.data[14] = 0x7e;
			scsiDev.data[18] = 0x7e;

			// byte 21 is the read/write/password settings
			// 5 = password for R/W
			// 3 = password for W
			// 2 = RO
			// 0 = RW
			scsiDev.data[20] = 0;

			// set a serial number ABCDEFGHIJKLMNO
			// starts at byte 25 and is 15 bytes long
			for(int i = 0; i < 20; i++) {
				scsiDev.data[25 + i] = i + 0x41;
			}

			scsiDev.data[0x3e] = 1;
		}
		else
		{
			// anything else is an illegal command
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = LOGICAL_UNIT_NOT_SUPPORTED;
			scsiDev.phase = STATUS;
		}

	}
	else if (command == 0xC0)
	{
		// Define flexible disk format
		// OMTI-5204 controller
		// http://bitsavers.informatik.uni-stuttgart.de/pdf/sms/OMTI_5x00.pdf
		// Stub. Sectors-per-track should be configured by scsi2sd-util
	}
	else if (command == 0xC2)
	{
		// Assign Disk Parameters command
		// OMTI-5204 controller
		// http://bitsavers.informatik.uni-stuttgart.de/pdf/sms/OMTI_5x00.pdf
		// Stub to read and discard 10 bytes.
		scsiDev.dataLen = 10;
		scsiDev.phase = DATA_OUT;
		scsiDev.postDataOutHook = doAssignDiskParameters;
	}
	else if (command == 0x0C &&
		scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_XEBEC)
	{
		// XEBEC S1410: "Initialize Drive Characteristics"
		// WD100x: "Set Parameters"
		scsiDev.dataLen = 8;
		scsiDev.phase = DATA_OUT;
		scsiDev.postDataOutHook = doXebecInitializeDriveCharacteristics;
	}
	else if (command == 0x0F &&
		scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_XEBEC)
	{
		// XEBEC S1410, WD100x: "Write Sector Buffer"
		scsiDev.dataLen = scsiDev.target->liveCfg.bytesPerSector;
		scsiDev.phase = DATA_OUT;
		scsiDev.postDataOutHook = doWriteBuffer;
	}
	else if (command == 0xE0 && 
		scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_XEBEC)
	{
	  // RAM Diagnostic
	  // XEBEC S1410 controller
	  // http://bitsavers.informatik.uni-stuttgart.de/pdf/xebec/104524C_S1410Man_Aug83.pdf
	  // Stub, return success
	}
	else if (command == 0xE4 && 
		scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_XEBEC)
	{
	  // Drive Diagnostic
	  // XEBEC S1410 controller
	  // Stub, return success
	}   	
	else
	{
		commandHandled = 0;
	}

	return commandHandled;
}

void scsiVendorCommandSetLen(uint8_t command, uint8_t* command_length)
{
	// The Iomega driver 5.1 sends E3 (set protection) to a Jaz as a 10 byte
	// command, although the opcode belongs to the 6 byte group 7.
	if (command == 0xE3 && S2S_CFG_IS_JAZ(scsiDev.target->cfg->deviceType))
	{
		*command_length = 10;
	}
	if (scsiToolboxEnabled())
	{
		// Conflicts with Apple CD-ROM audio over SCSI bus and Plextor CD-ROM D8 extension
		// Will override those commands if enabled
		if (0xD0 <= command && command <= 0xDA)
		{
			*command_length = 10;
		}
	}
	else if (scsiDev.target->cfg->deviceType == S2S_CFG_OPTICAL)
	{
		// Apple CD-ROM with CD audio over the SCSI bus
		if (scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_APPLE && (command == 0xD8 || command == 0xD9))
		{
			*command_length =  12;
		}
		// Plextor CD-ROM vendor extensions 0xD8
		else if (unlikely(scsiDev.target->cfg->vendorExtensions & VENDOR_EXTENSION_OPTICAL_PLEXTOR) && command == 0xD8)
		{
			*command_length =  12;
		}
	}
	if (scsiDev.target->cfg->deviceType == S2S_CFG_FIXED && scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_AS400)
	{
		if (command == 0xEA || command == 0xE8) // EA=SkipWrite10, E8=SkipRead10
		{
			*command_length = 10;
		}
	}
#ifdef ENABLE_AUDIO_STREAM
	// Host PCM audio opcodes (0xC3-0xC5) are group 6. Linux's COMMAND_SIZE()
	// forces group-6 vendor opcodes to 10-byte CDBs, so the host always sends 10;
	// match that here (default group-6 length is 6) or the COMMAND phase desyncs.
	if (scsiDev.target->cfg->deviceType == S2S_CFG_AUDIO &&
		command >= 0xC3 && command <= 0xC5)
	{
		*command_length = 10;
	}
#endif
}
