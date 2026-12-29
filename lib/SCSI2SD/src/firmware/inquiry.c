//	Copyright (C) 2013 Michael McMaster <michael@codesrc.com>
//	Copyright (C) 2019 Landon Rodgers  <g.landon.rodgers@gmail.com>
//	Copyright (c) 2023 joshua stein <jcs@jcs.org>
//	Copyright (c) 2024 Eric Helgeson <erichelgeson@gmail.com>
//	Copyright (c) 2025 Kevin Moonlight <me@yyzkevin.com>
//	Copyright (c) 2025 Rabbit Hole Computing™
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
//
// This work incorporates work from the following


#include "scsi.h"
#include "disk.h"
#include "config.h"
#include "inquiry.h"
#include <ZuluSCSI_config.h>
#include <custom_vendor_inquiry.h>
#include <string.h>
#include <ZuluSCSI_platform_config.h>
#include <ZuluSCSI_platform.h>
#ifdef PLATFORM_AS400
#include <as400_values.h>
#include <ZuluSCSI_unmap.h>
#endif

static uint8_t StandardResponse[] =
{
0x00, // "Direct-access device". AKA standard hard disk
0x00, // device type modifier
0x02, // Complies with ANSI SCSI-2.
0x01, // Response format is compatible with the old CCS format.
0x1f, // standard length.
0, 0, // Reserved
0x18 // Enable sync and linked commands
};
// Vendor, Product ID and Revision set by config


static const char IomegaJaz1GBFirmwareDate[] = "02/28/97"; // J.83
static const char IomegaJaz2GBFirmwareDate[] = "08/26/98"; // E.17
static const char IomegaJazCopyright[] = "(c) Copyright, Iomega Corporation, 1995.";
#define IOMEGA_JAZ_VENDOR_INQUIRY_SIZE 100 // bytes 36..135

static const uint8_t SupportedVitalPages[] =
{
0x00, // "Direct-access device". AKA standard hard disk
0x00, // Page Code
0x00, // Reserved
0x04, // Page length
0x00, // Support "Supported vital product data pages"
0x80, // Support "Unit serial number page"
0x81, // Support "Implemented operating definition page"
0x82 // Support "ASCII Implemented operating definition page"
};

static const uint8_t UnitSerialNumber[] =
{
0x00, // "Direct-access device". AKA standard hard disk
0x80, // Page Code
0x00, // Reserved
0x10, // Page length
'c','o','d','e','s','r','c','-','1','2','3','4','5','6','7','8'
};

static const uint8_t ImpOperatingDefinition[] =
{
0x00, // "Direct-access device". AKA standard hard disk
0x81, // Page Code
0x00, // Reserved
0x03, // Page length
0x03, // Current: SCSI-2 operating definition
0x03, // Default: SCSI-2 operating definition
0x03 // Supported (list): SCSI-2 operating definition.
};

static const uint8_t AscImpOperatingDefinition[] =
{
0x00, // "Direct-access device". AKA standard hard disk
0x82, // Page Code
0x00, // Reserved
0x07, // Page length
0x06, // Ascii length
'S','C','S','I','-','2'
};

static const uint8_t IomegaVendorInquiry[] =
{
'0', '8', '/', '2', '0', '/', '9', '6', 0x0, 0x0, 0x0, 0x0,
0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
'(', 'c', ')', ' ', 'C', 'o', 'p', 'y', 'r', 'i', 'g', 'h', 't', ' ', 'I', 'O',
'M', 'E', 'G', 'A', ' ', '1', '9', '9', '5', ' '
};


void s2s_scsiInquiry()
{
	uint8_t evpd = scsiDev.cdb[1] & 1; // enable vital product data.
	uint8_t pageCode = scsiDev.cdb[2];
	uint32_t allocationLength = scsiDev.cdb[4];

	// SASI standard, X3T9.3_185_RevE  states that 0 == 256 bytes
	// BUT SCSI 2 standard says 0 == 0.
	if (scsiDev.compatMode <= COMPAT_SCSI1) // excludes COMPAT_SCSI2_DISABLED
	{
		if (allocationLength == 0) allocationLength = 256;
	}

#ifdef PLATFORM_AS400
	// The captured CISC tape drive does not implement standard EVPD; it has its
	// own request form instead: byte 2 bit 7 selects a page, byte 3 is the page
	// number. The IOP uses it to read the drive's serial number (page 0x80) and
	// microcode level (page 0x03), and counts a failed request as a device error
	// (SRC 3010). Any other request is rejected with the drive's own sense: byte
	// 12 = 0, byte 13 = 0x02 (as observed for a standard EVPD request).
	uint8_t vendorForm = 0;
	if (isAS400CISCTapeIdentity(scsiDev.target->cfg->scsiId))
	{
		vendorForm = 1;
		uint8_t length = 0;
		if (!evpd && (pageCode & 0x80) &&
			getAS400CISCTapeVendorPage(scsiDev.target->cfg->scsiId, scsiDev.cdb[3], scsiDev.data, &length))
		{
			scsiDev.dataLen = length;
			scsiDev.phase = DATA_IN;
		}
		else if (evpd || pageCode)
		{
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = END_OF_PARTITION_MEDIUM_DETECTED; // 0x0002
			scsiDev.phase = STATUS;
		}
		else
		{
			vendorForm = 0; // plain INQUIRY, handled below
		}
	}

	if (vendorForm)
	{
		// answered above
	}
	else
#endif
	if (!evpd)
	{
		if (pageCode)
		{
			// error.
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
			scsiDev.phase = STATUS;
		}

		else
		{
			const S2S_TargetCfg* config = scsiDev.target->cfg;
			uint16_t customInquiryLen = 0;
			if (getCustomSPD(config->scsiId, scsiDev.data, &customInquiryLen))
			{
				scsiDev.dataLen = customInquiryLen;
			}
			else
			{
				scsiDev.dataLen =
					s2s_getStandardInquiry(
						config,
						scsiDev.data,
						sizeof(scsiDev.data));

				// Set removable bit
				switch (scsiDev.target->cfg->deviceType)
				{
				case S2S_CFG_OPTICAL:
					scsiDev.data[1] |= 0x80; // Removable bit.
					break;

				case S2S_CFG_SEQUENTIAL:
					scsiDev.data[1] |= 0x80; // Removable bit.
					break;

				case S2S_CFG_MO:
					scsiDev.data[1] |= 0x80; // Removable bit.
					break;

				case S2S_CFG_FLOPPY_14MB:
				case S2S_CFG_REMOVABLE:
				case S2S_CFG_ZIP100:
				case S2S_CFG_JAZ:
					scsiDev.data[1] |= 0x80; // Removable bit.
					break;

				case S2S_CFG_NETWORK:
				case S2S_CFG_AMIGAWIFI:
					scsiDev.data[2] = 0x01;  // ANSI SCSI version is SCSI 1.
					break;
				
				default:
					// Accept defaults for a fixed disk.
					break;
				}

#ifdef PLATFORM_AS400
				// A host only looks for the UNMAP / logical block provisioning
				// pages (see ZuluSCSI_unmap.h) of a device that claims SPC-3.
				if (scsiDev.target->cfg->deviceType == S2S_CFG_FIXED &&
					scsiDiskUnmapAdvertised(1))
				{
					scsiDev.data[2] = 5;
				}
#endif
			}
			scsiDev.phase = DATA_IN;
		}

	}
	else
	{
		// Check for custom VPD page data from INI configuration
		uint8_t customVpdLen = 0;
		if (getCustomVPD(scsiDev.target->cfg->scsiId, pageCode, scsiDev.data, &customVpdLen))
		{
			scsiDev.dataLen = customVpdLen;
			scsiDev.phase = DATA_IN;
		}
		else if (pageCode == 0x00)
		{
#ifdef PLATFORM_AS400
			int unmap = scsiDiskUnmapAdvertised(0); // may use scsiDev.data as scratch
#endif
			memcpy(scsiDev.data, SupportedVitalPages, sizeof(SupportedVitalPages));
			scsiDev.dataLen = sizeof(SupportedVitalPages);
#ifdef PLATFORM_AS400
			if (unmap)
			{
				// Block Limits and Logical Block Provisioning
				scsiDev.data[scsiDev.dataLen++] = 0xB0;
				scsiDev.data[scsiDev.dataLen++] = 0xB2;
				scsiDev.data[3] += 2;
			}
#endif
			scsiDev.phase = DATA_IN;
		}
#ifdef PLATFORM_AS400
		else if ((pageCode == 0xB0 || pageCode == 0xB2) &&
			(scsiDev.dataLen = scsiDiskUnmapVpdPage(pageCode, scsiDev.data)) > 0)
		{
			scsiDev.phase = DATA_IN;
		}
#endif
		else if (pageCode == 0x80)
		{
			// The serial is right aligned and space padded. A serial that fits in
			// 16 characters gets the same 16-byte page as earlier firmware.
			const S2S_TargetCfg* config = scsiDev.target->cfg;
			const char *serial = config->serial;
			uint8_t serialLen = sizeof(config->serial);
			while (serialLen > 16 && serial[0] == ' ')
			{
				serial++;
				serialLen--;
			}
			memcpy(scsiDev.data, UnitSerialNumber, 4);
			scsiDev.data[3] = serialLen; // Page length
			memcpy(&scsiDev.data[4], serial, serialLen);
			scsiDev.dataLen = 4 + serialLen;
			scsiDev.phase = DATA_IN;
		}
		else if (pageCode == 0x81)
		{
			memcpy(
				scsiDev.data,
				ImpOperatingDefinition,
				sizeof(ImpOperatingDefinition));
			scsiDev.dataLen = sizeof(ImpOperatingDefinition);
			scsiDev.phase = DATA_IN;
		}
		else if (pageCode == 0x82)
		{
			memcpy(
				scsiDev.data,
				AscImpOperatingDefinition,
				sizeof(AscImpOperatingDefinition));
			scsiDev.dataLen = sizeof(AscImpOperatingDefinition);
			scsiDev.phase = DATA_IN;
		}
		else
		{
			// error.
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
			scsiDev.phase = STATUS;
		}
	}

	if (scsiDev.phase == DATA_IN)
	{
		// VAX workaround
		if (allocationLength == 255 &&
			(scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_VMS))
		{
			allocationLength = 254;
		}
#ifdef PLATFORM_AS400
		if (scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_AS400 &&
			(scsiDev.target->cfg->deviceType == S2S_CFG_FIXED || scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL))
		{
			// AS400 send the exact number of byte in data length if it fits in
			// the allocationLength and does not send padded zeros. Applies to
			// tape too now (S2S_CFG_SEQUENTIAL) -- real captured AS/400 tape
			// drives respond this way as well, matching disk.
			if (allocationLength < scsiDev.dataLen)
				scsiDev.dataLen = allocationLength;
		}
		else
#endif
		{
			// "real" hard drives send back exactly allocationLength bytes, padded
			// with zeroes. This only seems to happen for Inquiry responses, and not
			// other commands that also supply an allocation length such as Mode Sense or
			// Request Sense.
			// (See below for exception to this rule when 0 allocation length)
			if (scsiDev.dataLen < allocationLength)
			{
				memset(
					&scsiDev.data[scsiDev.dataLen],
					0,
					allocationLength - scsiDev.dataLen);
			}
			// Spec 8.2.5 requires us to simply truncate the response if it's
			// too big.
			scsiDev.dataLen = allocationLength;
		}
		// Set the device type as needed.
		scsiDev.data[0] = getDeviceTypeQualifier();

	}

	// Set the first byte to indicate LUN presence.
	if (scsiDev.lun) // We only support lun 0
	{
		scsiDev.data[0] = 0x7F;
	}
}

uint32_t s2s_getStandardInquiry(
	const S2S_TargetCfg* cfg, uint8_t* out, uint32_t maxlen
	)
{
	uint32_t size = 0;
	uint32_t buflen = sizeof(StandardResponse);
	if (buflen > maxlen) buflen = maxlen;

	memcpy(out, StandardResponse, buflen);
	out[1] = cfg->deviceTypeModifier;

	if (!(scsiDev.boardCfg.flags & S2S_CFG_ENABLE_SCSI2))
	{
		out[2] = 1; // Report only SCSI 1 compliance version
	}

	if (scsiDev.compatMode >= COMPAT_SCSI2)
	{
		out[3] = 2; // SCSI 2 response format.
	}

	if (S2S_CFG_IS_JAZ(cfg->deviceType))
	{
		// A real Iomega Jaz always reports the SCSI-2 response data format,
		// even to hosts that select without ATN (e.g. classic Mac OS), which
		// are otherwise treated as SCSI-1 initiators above.
		out[3] = 2;
	}
	memcpy(&out[8], cfg->vendor, sizeof(cfg->vendor));
	memcpy(&out[16], cfg->prodId, sizeof(cfg->prodId));
	memcpy(&out[32], cfg->revision, sizeof(cfg->revision));
	size =  sizeof(StandardResponse) +
		sizeof(cfg->vendor) +
		sizeof(cfg->prodId) +
		sizeof(cfg->revision);

	if (scsiDev.boardCfg.busWidth == 2)
	{
		out[7] |= 0x60;
	}
	else if (scsiDev.boardCfg.busWidth == 1)
	{
		out[7] |= 0x20;
	}

	if(cfg->deviceType == S2S_CFG_ZIP100)
	{
		memcpy(&out[size], IomegaVendorInquiry, sizeof(IomegaVendorInquiry));
		size += sizeof(IomegaVendorInquiry);
		out[7] = 0x00; // Disable sync and linked commands
		out[4] = 0x75; // 117 length
	}
	if(S2S_CFG_IS_JAZ(cfg->deviceType))
	{
		// Vendor specific part of the INQUIRY data of a real Iomega Jaz (the
		// layout was captured from a Jaz 1GB rev J.83 with FWB Hard Disk Toolkit,
		// the Jaz 2GB rev E.17 uses the same layout with the firmware date
		// 08/26/98, the Jaz 1GB has 02/28/97): firmware date at byte 36, zeros up to byte 95 and a copyright notice at byte 96.
		// The Iomega tools request the first 45 bytes of the INQUIRY data.
		memset(&out[size], 0, IOMEGA_JAZ_VENDOR_INQUIRY_SIZE);
		memcpy(&out[size], scsiDiskJazModelFor(cfg->scsiId & S2S_CFG_TARGET_ID_BITS) == 1 ?
			IomegaJaz1GBFirmwareDate : IomegaJaz2GBFirmwareDate, 8);
		memcpy(&out[size + 60], IomegaJazCopyright, sizeof(IomegaJazCopyright) - 1);
		size += IOMEGA_JAZ_VENDOR_INQUIRY_SIZE;
		out[4] = 0x83; // 131, total length 136
	}
	// Iomega already has a vendor inquiry
	if(cfg->deviceType != S2S_CFG_NETWORK && cfg->deviceType != S2S_CFG_ZIP100 &&
		!S2S_CFG_IS_JAZ(cfg->deviceType)) {
		memcpy(&out[size], INQUIRY_NAME, sizeof(INQUIRY_NAME) - 1);
		size += sizeof(INQUIRY_NAME) - 1;
		out[size++] = TOOLBOX_API;
		out[4] = 0x1f + (sizeof(INQUIRY_NAME) - 1)
		              + 1; // PLATFORM_TOOLBOX_API
	}
	return size;
}

uint8_t getDeviceTypeQualifier()
{
	// Set the device type as needed.
	switch (scsiDev.target->cfg->deviceType)
	{
	case S2S_CFG_OPTICAL:
		return 0x05;
		break;

	case S2S_CFG_SEQUENTIAL:
		return 0x01;
		break;

	case S2S_CFG_MO:
		return 0x07;
		break;

	case S2S_CFG_FLOPPY_14MB:
	case S2S_CFG_REMOVABLE:
	case S2S_CFG_ZIP100:
	case S2S_CFG_JAZ:
		return 0;
		break;

	case S2S_CFG_NETWORK:
	case S2S_CFG_AMIGAWIFI:
	case S2S_CFG_AUDIO:
		// processor device
		return 0x03;
		break;

	default:
		// Accept defaults for a fixed disk.
		return 0;
	}
}
