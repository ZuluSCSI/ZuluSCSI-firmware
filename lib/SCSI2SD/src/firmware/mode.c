//	Copyright (C) 2013 Michael McMaster <michael@codesrc.com>
//  Copyright (C) 2014 Doug Brown <doug@downtowndougbrown.com>
//  Copyright (C) 2019 Landon Rodgers <g.landon.rodgers@gmail.com>
//	Copyright (c) 2024-2026 Rabbit Hole Computing™
//	Copyright (C) 2024 jokker <jokker@gmail.com>
//	Copyright (c) 2026 Eric Helgeson <erichelgeson@gmail.com>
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
#include "mode.h"
#include "disk.h"
#include "inquiry.h"
#include "ZuluSCSI_mode.h"
#include <ZuluSCSI_platform_config.h>
#include "toolbox.h"

#ifdef PLATFORM_AS400
#include <as400_values.h>
#include <custom_vendor_inquiry.h>
#endif

#include <string.h>

// "Vendor" defined page which was included by Seagate, and required for\r
// Amiga 500 using DKB SpitFire controller.\r
static const uint8_t OperatingPage[] =
{
0x00, // Page code
0x02, // Page length

// Bit 4 = unit attension (0 = on, 1 = off).
// Bit 7 = usage bit, EEPROM life exceeded warning = 1.
0x80, 

// Bit 7 = reserved.
// Bits 0:6: Device type qualifier, as per Inquiry data
0x00
};

static const uint8_t ReadWriteErrorRecoveryPage[] =
{
0x01, // Page code
0x0A, // Page length

// VMS 5.5-2 is very particular regarding the mode page values.
// The required values for a SCSI2/NoTCQ device are:
// AWRE=0 ARRE=0 TB=1 RC=0 EER=? PER=1 DTE=1 DCR=?
// See ftp://www.digiater.nl/openvms/decus/vms94b/net94b/scsi_params_dkdriver.txt
// X-Newsgroups: comp.os.vms
// Subject: Re: VMS 6.1 vs. Seagate Disk Drives
// Message-Id: <32g87h$8q@nntpd.lkg.dec.com>
// From: weber@evms.enet.dec.com (Ralph O. Weber -- OpenVMS AXP)
// Date: 12 Aug 1994 16:32:49 GMT
0x26,

0x00, // Don't try recovery algorithm during reads
0x00, // Correction span 0
0x00, // Head offset count 0,
0x00, // Data strobe offset count 0,
0x00, // Reserved
0x00, // Don't try recovery algorithm during writes
0x00, // Reserved
0x00, 0x00 // Recovery time limit 0 (use default)*/
};

static const uint8_t ReadWriteErrorRecoveryPage_SCSI1[] =
{
0x01, // Page code
0x06, // Page length
0x26,
0x00, // Don't try recovery algorithm during reads
0x00, // Correction span 0
0x00, // Head offset count 0,
0x00, // Data strobe offset count 0,
0xFF // Reserved
};

static const uint8_t DisconnectReconnectPage[] =
{
0x02, // Page code
0x0E, // Page length
0, // Buffer full ratio
0, // Buffer empty ratio
0x00, 10, // Bus inactivity limit, 100us increments. Allow 1ms.
0x00, 0x00, // Disconnect time limit
0x00, 0x00, // Connect time limit
0x00, 0x00, // Maximum burst size
0x00 ,// DTDC. Not used.
0x00, 0x00, 0x00 // Reserved
};

static const uint8_t DisconnectReconnectPage_SCSI1[] =
{
0x02, // Page code
0x0A, // Page length
0, // Buffer full ratio
0, // Buffer empty ratio
0x00, 10, // Bus inactivity limit, 100us increments. Allow 1ms.
0x00, 0x00, // Disconnect time limit
0x00, 0x00, // Connect time limit
0x00, 0x00 // Maximum burst size
};

static const uint8_t FormatDevicePage[] =
{
0x03 | 0x80, // Page code | PS (persist) bit.
0x16, // Page length
0x00, 0x00, // Single zone
0x00, 0x00, // No alternate sectors
0x00, 0x00, // No alternate tracks
0x00, 0x00, // No alternate tracks per lun
0x00, 0x00, // Sectors per track, configurable
0xFF, 0xFF, // Data bytes per physical sector. Configurable.
0x00, 0x01, // Interleave
0x00, 0x00, // Track skew factor
0x00, 0x00, // Cylinder skew factor
0xC0, // SSEC(set) HSEC(set) RMB SURF
0x00, 0x00, 0x00 // Reserved
};

static const uint8_t RigidDiskDriveGeometry[] =
{
0x04, // Page code
0x16, // Page length
0xFF, 0xFF, 0xFF, // Number of cylinders
0x00, // Number of heads (replaced by configured value)
0xFF, 0xFF, 0xFF, // Starting cylinder-write precompensation
0xFF, 0xFF, 0xFF, // Starting cylinder-reduced write current
0x00, 0x1, // Drive step rate (units of 100ns)
0x00, 0x00, 0x00, // Landing zone cylinder
0x00, // RPL
0x00, // Rotational offset
0x00, // Reserved
5400 >> 8, 5400 & 0xFF, // Medium rotation rate (RPM)
0x00, 0x00 // Reserved
};

static const uint8_t FlexibleDiskDriveGeometry[] =
{
0x05, // Page code
0x1E, // Page length
0x01, 0xF4, // Transfer Rate (500kbits)
0x02, // heads
18, // sectors per track
0x02,0x00, // bytes per sector
0x00, 80, // Cylinders
0x00, 0x80, // Write-precomp
0x00, 0x80, // reduced current,
0x00, 0x00, // Drive step rate
0x00, // pulse width
0x00, 0x00, // Head settle delay
0x00, // motor on delay
0x00,  // motor off delay
0x00,
0x00,
0x00,
0x00,
0x00,
0x00,
0x00,
0x00,
0x00,
0x00,
0x00
};

static const uint8_t RigidDiskDriveGeometry_SCSI1[] =
{
0x04, // Page code
0x12, // Page length
0xFF, 0xFF, 0xFF, // Number of cylinders
0x00, // Number of heads (replaced by configured value)
0xFF, 0xFF, 0xFF, // Starting cylinder-write precompensation
0xFF, 0xFF, 0xFF, // Starting cylinder-reduced write current
0x00, 0x1, // Drive step rate (units of 100ns)
0x00, 0x00, 0x00, // Landing zone cylinder
0x00, // RPL
0x00, // Rotational offset
0x00 // Reserved
};

static const uint8_t CachingPage[] =
{
0x08, // Page Code
0x0A, // Page length
0x01, // Read cache disable
0x00, // No useful rention policy.
0x00, 0x00, // Pre-fetch always disabled
0x00, 0x00, // Minimum pre-fetch
0x00, 0x00, // Maximum pre-fetch
0x00, 0x00, // Maximum pre-fetch ceiling
};

// Old CCS SCSI-1 cache page
static const uint8_t CCSCachingPage[] =
{
0x38, // Page Code
0x0E, // Page length
0x00, // Read cache disable
0x00, // Prefetch threshold
0x00, 0x00, // Max threshold / multiplier
0x00, 0x00, // Min threshold / multiplier
0x00, 0x00, // Reserved
0x00, 0x00,
0x00, 0x00,
0x00, 0x00,
};

static const uint8_t ControlModePage[] =
{
0x0A, // Page code
0x06, // Page length
0x00, // No logging
0x01, // Disable tagged queuing
0x00, // No async event notifications
0x00, // Reserved
0x00, 0x00 // AEN holdoff period.
};

// SCSI-2 section 9.3.3.8, Table 173
static const uint8_t VerifyErrorRecoveryPage[] =
{
0x07, // Page code
0x0A, // Page length
0x00, // EER=0, PER=0, DTE=0, DCR=0
0x01, // Verify retry count
0x00, // Verify correction span
0x00, 0x00, 0x00, 0x00, 0x00, // Reserved (bytes 5-9)
0x00, 0x00  // Verify recovery time limit (MSB, LSB)
};

// SCSI-2 section 9.3.3.5, Table 167
static const uint8_t NotchPage[] =
{
0x0C, // Page code
0x16, // Page length
0x00, 0x00, // ND=0 (not notched), LP=0
0x00, 0x00, // Maximum number of notches
0x00, 0x00, // Active notch
0x00, 0x00, 0x00, 0x00, // Starting boundary
0x00, 0x00, 0x00, 0x00, // Ending boundary
0x00, 0x00, 0x00, 0x00, // Pages notched (MSB)
0x00, 0x00, 0x00, 0x00  // Pages notched (LSB)
};

static const uint8_t SequentialDeviceConfigPage[] =
{
0x10, // page code
0x0E, // Page length
0x00, // CAP, CAF, Active Format
0x00, // Active partition
0x00, // Write buffer full ratio
0x00, // Read buffer empty ratio
0x00,0x01, // Write delay time, in 100ms units
0x00, // DBR, BIS, RSMK, AVC, SOCF, RBO, REW
0x00, // Default gap size
0x10, // auto-generation of default eod (end of data)
0x00,0x00,0x00, // buffer-size at early warning
0x00, // No data compression
0x00 // reserved
};

#ifdef PLATFORM_AS400
// The captured CISC tape drive's device configuration page as the real drive
// reports it with no cartridge loaded: page savable (PS bit), write-buffer-full
// and read-buffer-empty ratios 20, DBR/BIS/RSMK set, EOD defined with EOD
// generation and synchronize at early warning. Same bytes as in the captured
// all-pages response, and the changeable-values variant.
static const uint8_t AS400CISCTapeDeviceConfigPage[] =
{
0x90, 0x0E, 0x00, 0x00, 0x14, 0x14, 0x00, 0x00, 0xE0, 0x00, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00
};
static const uint8_t AS400CISCTapeDeviceConfigPageChangeable[] =
{
0x90, 0x0E, 0x40, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00
};
#endif

// Allow Apple 68k Drive Setup to format this drive.
// Code
static const uint8_t AppleVendorPage[] =
{
0x30, // Page code
0x16, // Page length
'A','P','P','L','E',' ','C','O','M','P','U','T','E','R',',',' ','I','N','C',' ',' ',' '
};

static const uint8_t ToolboxVendorPage[] =
{
0x31, // Page code
42,   // Page length
'Z','u','l','u','S','C','S','I',' ','i','s',' ','G','P','L','v','3',' ','F','T','W',
' ','R','a','b','b','i','t','H','o','l','e','C','o','m','p','u','t','i','n','g',0x00
};

static const uint8_t IomegaZip100VendorPage[] =
{
	0x2f, // Page Code
	4, // Page Length
	0x5c, 0xf, 0xff, 0xf
};

// Mode pages of a real Iomega Jaz 1GB (rev J.83), captured with FWB Hard Disk
// Toolkit ("Drive Saved Parameters"). The PS bit (0x80) is set in the page code
// of the savable pages exactly like on the real drive.
// Drive sleep time (second byte, in minutes) read from real drives: 30 minutes
// for a Jaz 1GB (J.83), 15 minutes for a Jaz 2GB (E.17). The changeable
// values are the same.
static const uint8_t IomegaJaz1GBVendorPageDefault[4] = {0x04, 0x1E, 0x00, 0x05};
static const uint8_t IomegaJaz2GBVendorPageDefault[4] = {0x04, 0x0F, 0x00, 0x05};

const uint8_t *scsiJazVendorPageDefault(int scsiId)
{
	return scsiDiskJazModelFor(scsiId) == 1 ? IomegaJaz1GBVendorPageDefault : IomegaJaz2GBVendorPageDefault;
}

static const uint8_t IomegaJazReadWriteErrorRecoveryPage[] =
{
	0x81, // Page Code (PS=1)
	0x0A, // Page Length
	0xC0, // AWRE, ARRE
	0x64, // Read retry count
	0x00, 0x00, 0x00, 0x00,
	0x64, // Write retry count
	0x00, 0x00, 0x00
};

static const uint8_t IomegaJazDisconnectReconnectPage[] =
{
	0x82, // Page Code (PS=1)
	0x0E, // Page Length
	0x20, // Buffer full ratio
	0x20, // Buffer empty ratio
	0x00, 0x00, // Bus inactivity limit
	0x00, 0x00, // Disconnect time limit
	0x00, 0x00, // Connect time limit
	0x00, 0x00, // Maximum burst size
	0x00, // EMDP, DTDC
	0x00, 0x00, 0x00 // Reserved
};

static const uint8_t IomegaJazCachingPage[] =
{
	0x88, // Page Code (PS=1)
	0x0A, // Page Length
	0x04, // WCE
	0x00,
	0xFF, 0xFF, // Disable pre-fetch transfer length
	0x00, 0x00, // Minimum pre-fetch
	0xFF, 0xFF, // Maximum pre-fetch
	0xFF, 0xFF  // Maximum pre-fetch ceiling
};

#if 0
/* Note: not currently used anywhere */
static const uint8_t IomegaZip250VendorPage[] =
{
	0x2f, // Page Code
	4, // Page Length
	0x5c, 0xf, 0x3c, 0xf
};
#endif

static void pageIn(int pc, int dataIdx, const uint8_t* pageData, int pageLen)
{
	memcpy(&scsiDev.data[dataIdx], pageData, pageLen);

	if (pc == 0x01) // Mask out (un)changable values
	{
		memset(&scsiDev.data[dataIdx+2], 0, pageLen - 2);
	}
}

// MODE SENSE pages of the Iomega Jaz: the real drive reports exactly these
// pages (in this order) for an all-pages request, regardless of the host
// compatibility mode.
static int isJazModeSensePage(int pageCode)
{
	return pageCode == 0x3F || pageCode == 0x01 || pageCode == 0x02 ||
		pageCode == 0x08 || pageCode == 0x2F;
}

static int modeSenseJazPages(int pc, int idx, int pageCode)
{
	int start = idx;

	if (pageCode == 0x01 || pageCode == 0x3F)
	{
		pageIn(pc, idx, IomegaJazReadWriteErrorRecoveryPage, sizeof(IomegaJazReadWriteErrorRecoveryPage));
		idx += sizeof(IomegaJazReadWriteErrorRecoveryPage);
	}

	if (pageCode == 0x02 || pageCode == 0x3F)
	{
		pageIn(pc, idx, IomegaJazDisconnectReconnectPage, sizeof(IomegaJazDisconnectReconnectPage));
		idx += sizeof(IomegaJazDisconnectReconnectPage);
	}

	if (pageCode == 0x08 || pageCode == 0x3F)
	{
		pageIn(pc, idx, IomegaJazCachingPage, sizeof(IomegaJazCachingPage));
		idx += sizeof(IomegaJazCachingPage);
	}

	if (pageCode == 0x2F || pageCode == 0x3F)
	{
		scsiDev.data[idx] = 0x2F; // Page Code
		scsiDev.data[idx + 1] = 4; // Page Length
		if (pc == 0x01)
		{
			// Changeable values as reported by a real Jaz 1GB (J.83)
			scsiDev.data[idx + 2] = 0xFF;
			scsiDev.data[idx + 3] = 0xFF;
			scsiDev.data[idx + 4] = 0x00;
			scsiDev.data[idx + 5] = 0x0F;
		}
		else if (pc == 0x02)
		{
			memcpy(&scsiDev.data[idx + 2], scsiJazVendorPageDefault(scsiDev.target->targetId), 4);
		}
		else
		{
			// Current and saved values (kept in RAM only)
			memcpy(&scsiDev.data[idx + 2], scsiDev.target->liveCfg.jazVendorPage, 4);
		}
		idx += 6;
	}

	return idx - start;
}

static void doModeSense(int sixByteCmd, int dbd, int pc, int pageCode, int allocLength)
{
#ifdef PLATFORM_AS400
	// The B10 SCSI-1 TDC 3600 supports its captured page-zero response,
	// not the newer IBM 4100 page 0x10 and all-pages convention.
	if (sixByteCmd && scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_AS400 &&
		scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL &&
		isAS400TDC3600TapeIdentity(scsiDev.target->cfg->scsiId) &&
		(pageCode == 0x00 || pageCode == 0x10 || pageCode == 0x3F))
	{
		if (pageCode == 0x00 && pc == 0x00)
		{
			uint16_t customLen = 0;
			if (getCustomModeSense(scsiDev.target->cfg->scsiId, scsiDev.data, &customLen))
			{
				scsiDev.dataLen = customLen > allocLength ? allocLength : customLen;
				scsiDev.phase = DATA_IN;
				return;
			}
		}
		scsiDev.status = CHECK_CONDITION;
		scsiDev.target->sense.code = ILLEGAL_REQUEST;
		scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
		scsiDev.phase = STATUS;
		return;
	}
	if (sixByteCmd && pageCode == 0x3F && scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_AS400 && scsiDev.target->cfg->deviceType == S2S_CFG_FIXED)
	{
		// A loaded AS/400 disk profile (see custom_vendor_inquiry.cpp) can
		// supply its own captured MODE SENSE response; fall back to the
		// single built-in capture if none is configured for this target.
		uint16_t customLen = 0;
		if (getCustomModeSense(scsiDev.target->cfg->scsiId, scsiDev.data, &customLen))
		{
			scsiDev.dataLen = customLen > allocLength ? allocLength : customLen;
		}
		else
		{
			scsiDev.dataLen = as400_mode_sense_all_pages_len > allocLength ? allocLength : as400_mode_sense_all_pages_len;
			memcpy(scsiDev.data, as400_mode_sense_all_pages, scsiDev.dataLen);
		}
		scsiDev.phase = DATA_IN;
		return;
	}

	if (sixByteCmd && pageCode == 0x3F && scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_AS400 && scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL)
	{
		// A captured AS/400 tape identity (see
		// custom_vendor_inquiry.cpp:loadAS400TapeDefaults()) supplies its
		// own MODE SENSE response, selected by this ID's Device=AS400_CISC/
		// AS400_PPC preset. Unlike the disk case above, there is no single
		// built-in fallback blob to serve if nothing was loaded (e.g. this
		// ID has the AS/400 quirk but no CISC/PPC preset set) -- fall
		// through to the generic per-page MODE SENSE logic below instead,
		// same as any other tape device.
		uint16_t customLen = 0;
		if (getCustomModeSense(scsiDev.target->cfg->scsiId, scsiDev.data, &customLen))
		{
			scsiDev.dataLen = customLen > allocLength ? allocLength : customLen;
			scsiDev.phase = DATA_IN;
			return;
		}
	}
#endif

	// Skip the Mode Data Length, we set that last.
	int idx = 1;
	if (!sixByteCmd) ++idx;

	uint8_t mediumType = 0;
	uint8_t deviceSpecificParam = 0;
	uint8_t density = 0;
	switch (scsiDev.target->cfg->deviceType)
	{
	case S2S_CFG_JAZ:
		mediumType = 0;
		// A real Jaz reports 0x10 here, plus the Write-Protect bit.
		deviceSpecificParam =
			0x10 | ((blockDev.state & DISK_WP) ? 0x80 : 0);
		density = 0; // reserved for direct access
		break;

	case S2S_CFG_FIXED:
	case S2S_CFG_REMOVABLE:
	case S2S_CFG_ZIP100:
		mediumType = 0; // We should support various floppy types here!
		// Contains cache bits (0) and a Write-Protect bit.
		deviceSpecificParam =
			(blockDev.state & DISK_WP) ? 0x80 : 0;
		density = 0; // reserved for direct access
		break;

	case S2S_CFG_FLOPPY_14MB:
		mediumType = 0x1E; // 90mm/3.5"
		deviceSpecificParam =
			(blockDev.state & DISK_WP) ? 0x80 : 0;
		density = 0; // reserved for direct access
		break;

	case S2S_CFG_OPTICAL:
		if (scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_APPLE)
		{
			mediumType = 0x00;
			deviceSpecificParam = 0;
			density = 0x00;
		}
		else
		{
			mediumType = 0x02; // 120mm CDROM, data only.
			deviceSpecificParam = 0;
			density = 0x01; // User data only, 2048bytes per sector.
		}
		break;

	case S2S_CFG_SEQUENTIAL:
		mediumType = 0x00; // reserved
		deviceSpecificParam =
			((blockDev.state & DISK_WP) ? 0x80 : 0) |
			((scsiDev.target->liveCfg.tapeBufferedMode & 0x7) << 4);
		density = scsiDev.target->liveCfg.tapeDensity;
		break;

	case S2S_CFG_MO:
        mediumType = 0x03; // Optical reversible or erasable medium
		deviceSpecificParam =
			(blockDev.state & DISK_WP) ? 0x80 : 0;
		density = 0x00; // Default
		break;

	};
	if (scsiDev.target->cfg->mediumType >= 0)
		mediumType = scsiDev.target->cfg->mediumType;

#ifdef PLATFORM_AS400
	if (scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL)
	{
		// Captured AS/400 tape identity: its default Medium Type (and 0x00
		// while ejected) must reach direct page requests too, not only the
		// all-pages response served above.
		int identityMediumType = getAS400TapeMediumType(scsiDev.target->cfg->scsiId);
		if (identityMediumType >= 0)
			mediumType = (uint8_t)identityMediumType;
	}
#endif

	scsiDev.data[idx++] = mediumType;
	scsiDev.data[idx++] = deviceSpecificParam;

	if (sixByteCmd)
	{
		if (dbd)
		{
			scsiDev.data[idx++] = 0; // No block descriptor
		}
		else
		{
			// One block descriptor of length 8 bytes.
			scsiDev.data[idx++] = 8;
		}
	}
	else
	{
		scsiDev.data[idx++] = 0; // Reserved
		scsiDev.data[idx++] = 0; // Reserved
		if (dbd)
		{
			scsiDev.data[idx++] = 0; // No block descriptor
			scsiDev.data[idx++] = 0; // No block descriptor
		}
		else
		{
			// One block descriptor of length 8 bytes.
			scsiDev.data[idx++] = 0;
			scsiDev.data[idx++] = 8;
		}
	}

	// The PC-9801-55 SCSI-1 controller, and its first party derivatives
	// will ask for all pages (0x3F), expecting only these pages back:
	// 0x01 - Read-write error recovery page
	// 0x03 - Format device page
	// 0x04 - Rigid disk geometry page
	// This quirk is expected to be used with SCSI-1 mode only
	int oldNecHddMode = scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_PC98_55;

	////////////// Block Descriptor
	////////////////////////////////////
	if (!dbd)
	{
		scsiDev.data[idx++] = density;
		// Number of blocks
		// Zero == all remaining blocks shall have the medium
		// characteristics specified.
		uint32_t blocks = 0;
		if (oldNecHddMode)
		{
			// NEC PC-9801-55 does not detect the drive without an
			// explicit block count. Only 3 bytes are available, so
			// clamp instead of truncating capacities above 8GB.
			blocks = getScsiCapacity(
				scsiDev.target->cfg->sdSectorStart,
				scsiDev.target->liveCfg.bytesPerSector,
				scsiDev.target->cfg->scsiSectors);
			if (blocks > 0xFFFFFF)
			{
				blocks = 0xFFFFFF;
			}
		}
		scsiDev.data[idx++] = blocks >> 16;
		scsiDev.data[idx++] = blocks >> 8;
		scsiDev.data[idx++] = blocks & 0xFF;

		scsiDev.data[idx++] = 0; // reserved

		// Block length
		uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
		scsiDev.data[idx++] = bytesPerSector >> 16;
		scsiDev.data[idx++] = bytesPerSector >> 8;
		scsiDev.data[idx++] = bytesPerSector & 0xFF;
	}

	int pageFound = 0;

	if (S2S_CFG_IS_JAZ(scsiDev.target->cfg->deviceType) && isJazModeSensePage(pageCode))
	{
		pageFound = 1;
		idx += modeSenseJazPages(pc, idx, pageCode);
		goto modeSenseFinish;
	}

	if (pageCode == 0x01 || pageCode == 0x3F)
	{
		pageFound = 1;
		if ((scsiDev.compatMode >= COMPAT_SCSI2))
		{
			pageIn(pc, idx, ReadWriteErrorRecoveryPage, sizeof(ReadWriteErrorRecoveryPage));
			idx += sizeof(ReadWriteErrorRecoveryPage);
		}
		else
		{
			pageIn(pc, idx, ReadWriteErrorRecoveryPage_SCSI1, sizeof(ReadWriteErrorRecoveryPage_SCSI1));
			idx += sizeof(ReadWriteErrorRecoveryPage_SCSI1);
		}
	}

	if (!oldNecHddMode && (pageCode == 0x02 || pageCode == 0x3F))
	{
		pageFound = 1;
		if ((scsiDev.compatMode >= COMPAT_SCSI2))
		{
			pageIn(pc, idx, DisconnectReconnectPage, sizeof(DisconnectReconnectPage));
			idx += sizeof(DisconnectReconnectPage);
		}
		else
		{
			pageIn(pc, idx, DisconnectReconnectPage_SCSI1, sizeof(DisconnectReconnectPage_SCSI1));
			idx += sizeof(DisconnectReconnectPage_SCSI1);
		}
	}

	if ((pageCode == 0x03 || pageCode == 0x3F) &&
		(scsiDev.target->cfg->deviceType != S2S_CFG_OPTICAL))
	{
		pageFound = 1;
		pageIn(pc, idx, FormatDevicePage, sizeof(FormatDevicePage));
		if (pc != 0x01)
		{
			if (oldNecHddMode)
			{
				// This mimics ArdSCSino-stm32 behavior, setting
				// "Tracks per zone" to the heads per cylinder value.
				// If left as 0, PC-9801FA doesn't detect the drive
				// properly.
				scsiDev.data[idx+2] = 0x00;
				scsiDev.data[idx+3] = scsiDev.target->cfg->headsPerCylinder;
				// Interleave field
				scsiDev.data[idx+15] = 0x00;
			}

			uint16_t sectorsPerTrack = scsiDev.target->cfg->sectorsPerTrack;
			scsiDev.data[idx+10] = sectorsPerTrack >> 8;
			scsiDev.data[idx+11] = sectorsPerTrack & 0xFF;

			// Fill out the configured bytes-per-sector
			uint32_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;
			scsiDev.data[idx+12] = bytesPerSector >> 8;
			scsiDev.data[idx+13] = bytesPerSector & 0xFF;
		}
		else
		{
			// Set a mask for the changeable values.
			scsiDev.data[idx+12] = 0xFF;
			scsiDev.data[idx+13] = 0xFF;
		}

		idx += sizeof(FormatDevicePage);
	}

	if ((pageCode == 0x04 || pageCode == 0x3F) &&
		(scsiDev.target->cfg->deviceType != S2S_CFG_OPTICAL))
	{
		pageFound = 1;
		if ((scsiDev.compatMode >= COMPAT_SCSI2))
		{
			pageIn(pc, idx, RigidDiskDriveGeometry, sizeof(RigidDiskDriveGeometry));
		}
		else
		{
			pageIn(pc, idx, RigidDiskDriveGeometry_SCSI1, sizeof(RigidDiskDriveGeometry_SCSI1));
		}

		if (pc != 0x01)
		{
			// Need to fill out the number of cylinders.
			uint32_t cyl;
			uint8_t head;
			uint32_t sector;
			LBA2CHS(
				getScsiCapacity(
					scsiDev.target->cfg->sdSectorStart,
					scsiDev.target->liveCfg.bytesPerSector,
					scsiDev.target->cfg->scsiSectors),
				&cyl,
				&head,
				&sector,
				scsiDev.target->cfg->headsPerCylinder,
				scsiDev.target->cfg->sectorsPerTrack);

			scsiDev.data[idx+2] = cyl >> 16;
			scsiDev.data[idx+3] = cyl >> 8;
			scsiDev.data[idx+4] = cyl;

			memcpy(&scsiDev.data[idx+6], &scsiDev.data[idx+2], 3);
			memcpy(&scsiDev.data[idx+9], &scsiDev.data[idx+2], 3);

			scsiDev.data[idx+5] = scsiDev.target->cfg->headsPerCylinder;
		}

		if ((scsiDev.compatMode >= COMPAT_SCSI2))
		{
			idx += sizeof(RigidDiskDriveGeometry);
		}
		else
		{
			idx += sizeof(RigidDiskDriveGeometry_SCSI1);
		}
	}

	if ((pageCode == 0x05 || pageCode == 0x3F) &&
		(scsiDev.target->cfg->deviceType == S2S_CFG_FLOPPY_14MB))
	{
		pageFound = 1;
		pageIn(pc, idx, FlexibleDiskDriveGeometry, sizeof(FlexibleDiskDriveGeometry));
		if (pc != 0x01)
		{
			uint16_t heads = scsiDev.target->cfg->headsPerCylinder;
			uint16_t sectorsPerTrack = scsiDev.target->cfg->sectorsPerTrack;
			uint16_t bytesPerSector = scsiDev.target->liveCfg.bytesPerSector;

			if (heads == 0) heads = 2;
			if (heads > 0xFF) heads = 0xFF;
			if (sectorsPerTrack == 0) sectorsPerTrack = 18;
			if (sectorsPerTrack > 0xFF) sectorsPerTrack = 0xFF;

			uint32_t sectorsPerCylinder = (uint32_t)heads * sectorsPerTrack;
			uint32_t capacity = getScsiCapacity(
				scsiDev.target->cfg->sdSectorStart,
				bytesPerSector,
				scsiDev.target->cfg->scsiSectors);
			uint32_t cylinders = sectorsPerCylinder ?
				(capacity + sectorsPerCylinder - 1) / sectorsPerCylinder : 0;
			if (cylinders > 0xFFFF) cylinders = 0xFFFF;

			scsiDev.data[idx+4] = heads;
			scsiDev.data[idx+5] = sectorsPerTrack;
			scsiDev.data[idx+6] = bytesPerSector >> 8;
			scsiDev.data[idx+7] = bytesPerSector & 0xFF;
			scsiDev.data[idx+8] = cylinders >> 8;
			scsiDev.data[idx+9] = cylinders & 0xFF;
		}
		idx += sizeof(FlexibleDiskDriveGeometry);
	}

	// DON'T output the following pages for SCSI1 hosts. They get upset when
	// we have more data to send than the allocation length provided.
	// (ie. Try not to output any more pages below this comment)


	if ((scsiDev.compatMode >= COMPAT_SCSI2) &&
		(pageCode == 0x07 || pageCode == 0x3F))
	{
		pageFound = 1;
		pageIn(pc, idx, VerifyErrorRecoveryPage, sizeof(VerifyErrorRecoveryPage));
		idx += sizeof(VerifyErrorRecoveryPage);
	}

	if ((scsiDev.compatMode >= COMPAT_SCSI2) &&
		(pageCode == 0x08 || pageCode == 0x3F))
	{
		pageFound = 1;
		pageIn(pc, idx, CachingPage, sizeof(CachingPage));
		idx += sizeof(CachingPage);
	}

	if ((scsiDev.compatMode >= COMPAT_SCSI2)
		&& (pageCode == 0x0A || pageCode == 0x3F))
	{
		pageFound = 1;
		pageIn(pc, idx, ControlModePage, sizeof(ControlModePage));
		idx += sizeof(ControlModePage);
	}

	if ((scsiDev.compatMode >= COMPAT_SCSI2) &&
		(pageCode == 0x0C || pageCode == 0x3F) &&
		(scsiDev.target->cfg->deviceType != S2S_CFG_OPTICAL) &&
		(scsiDev.target->cfg->deviceType != S2S_CFG_SEQUENTIAL))
	{
		pageFound = 1;
		pageIn(pc, idx, NotchPage, sizeof(NotchPage));
		idx += sizeof(NotchPage);
	}

	idx += modeSenseCDDevicePage(pc, idx, pageCode, &pageFound);
	idx += modeSenseCDAudioControlPage(pc, idx, pageCode, &pageFound);

	
	if ((scsiDev.target->cfg->deviceType == S2S_CFG_ZIP100) &&
		(pageCode == 0x2f || pageCode == 0x3f))
	{
		pageFound = 1;
		pageIn(pc, idx, IomegaZip100VendorPage, sizeof(IomegaZip100VendorPage));
		idx += sizeof(IomegaZip100VendorPage);
	}

	if ((scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL) &&
		(pageCode == 0x10 || pageCode == 0x3F))
	{
		pageFound = 1;
#ifdef PLATFORM_AS400
		if (isAS400CISCTapeIdentity(scsiDev.target->cfg->scsiId))
		{
			const uint8_t *page = (pc == 0x01) ? AS400CISCTapeDeviceConfigPageChangeable : AS400CISCTapeDeviceConfigPage;
			memcpy(&scsiDev.data[idx], page, sizeof(AS400CISCTapeDeviceConfigPage));
			idx += sizeof(AS400CISCTapeDeviceConfigPage);
		}
		else
#endif
		{
			pageIn(
				pc,
				idx,
				SequentialDeviceConfigPage,
				sizeof(SequentialDeviceConfigPage));
			idx += sizeof(SequentialDeviceConfigPage);
		}
	}

	idx += modeSenseCDCapabilitiesPage(pc, idx, pageCode, &pageFound);

	if ((scsiDev.target->cfg->quirks == S2S_CFG_QUIRKS_APPLE) &&
		(pageCode == 0x30 || pageCode == 0x3F))
	{
		pageFound = 1;
		pageIn(pc, idx, AppleVendorPage, sizeof(AppleVendorPage));
		idx += sizeof(AppleVendorPage);
	}

	// Hide the toolbox vendor page from all-pages responses under the
	// PC-9801-55 quirk, but still answer a client probing for it directly.
	if (scsiToolboxEnabled() &&
		(pageCode == 0x31 || (pageCode == 0x3F && !oldNecHddMode)))
	{
		pageFound = 1;
		pageIn(pc, idx, ToolboxVendorPage, sizeof(ToolboxVendorPage));
		idx += sizeof(ToolboxVendorPage);
	}

	if (pageCode == 0x38) // Don't send unless requested
	{
		pageFound = 1;
		pageIn(pc, idx, CCSCachingPage, sizeof(CCSCachingPage));
		idx += sizeof(CCSCachingPage);
	}

	// SCSI 2 standard says page 0 is always last.
	if (!oldNecHddMode && (pageCode == 0x00 || pageCode == 0x3F))
	{
		pageFound = 1;
		if (scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL)
		{
			// Don't use a operating page
		}
		else
		{
			pageIn(pc, idx, OperatingPage, sizeof(OperatingPage));

			// Note inverted logic for the flag.
			scsiDev.data[idx+2] =
				(scsiDev.boardCfg.flags & S2S_CFG_ENABLE_UNIT_ATTENTION) ? 0x80 : 0x90;

			scsiDev.data[idx+3] = getDeviceTypeQualifier();
			idx += sizeof(OperatingPage);
		}

	}

modeSenseFinish:
	if (!pageFound)
	{
		// Unknown Page Code
		pageFound = 0;
		scsiDev.status = CHECK_CONDITION;
		scsiDev.target->sense.code = ILLEGAL_REQUEST;
		scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
		scsiDev.phase = STATUS;
	}
	else
	{
		// Go back and fill out the mode data length
		if (sixByteCmd)
		{
			// Cannot currently exceed limits. yay
			scsiDev.data[0] = idx - 1;
		}
		else
		{
			scsiDev.data[0] = ((idx - 2) >> 8);
			scsiDev.data[1] = (idx - 2);
		}

		scsiDev.dataLen = idx > allocLength ? allocLength : idx;
		scsiDev.phase = DATA_IN;
	}
}


// Callback after the DATA OUT phase is complete.
static void doModeSelect(void)
{
	if (scsiDev.status == GOOD) // skip if we've already encountered an error
	{
		// scsiDev.dataLen bytes are in scsiDev.data

		int idx;
		int blockDescLen;

		// SCSI2 8.2.8: the command shall be terminated with CHECK CONDITION
		// if the parameter list length truncates the mode parameter header,
		// the block descriptor(s), or a mode page.
		int headerLen = (scsiDev.cdb[0] == 0x55) ? 8 : 4;
		if (scsiDev.dataLen < headerLen) goto badLength;

		if (scsiDev.cdb[0] == 0x55)
		{
			blockDescLen =
				(((uint16_t)scsiDev.data[6]) << 8) |scsiDev.data[7];
			idx = 8;
		}
		else
		{
			blockDescLen = scsiDev.data[3];
			idx = 4;
		}
		// Validate the whole parameter list before changing live settings.
		// The block descriptor must fit, and each page length must be read
		// from the page currently being checked (not from the descriptor).
		if (blockDescLen > scsiDev.dataLen - idx) goto badLength;
		int idx_check = idx + blockDescLen;
		while (idx_check < scsiDev.dataLen)
		{
			// A vendor-specific page-code zero terminates parsing below.
			if ((scsiDev.data[idx_check] & 0x3F) == 0) break;
			if (idx_check + 2 > scsiDev.dataLen) goto badLength;
			int pageLen = scsiDev.data[idx_check + 1];
			if (pageLen > scsiDev.dataLen - idx_check - 2) goto badLength;
			idx_check += 2 + pageLen;
		}

		// Store device-specific parameter byte (byte 2 for 6-byte, byte 3 for 10-byte)
		// For sequential devices this contains buffered mode in bits 6-4
		if (scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL)
		{
			uint8_t devSpecific = (scsiDev.cdb[0] == 0x55) ? scsiDev.data[3] : scsiDev.data[2];
			scsiDev.target->liveCfg.tapeBufferedMode = (devSpecific >> 4) & 0x7;
		}

		// The unwritten rule.  Blocksizes are normally set using the
		// block descriptor value, not by changing page 0x03.
		if (blockDescLen >= 8)
		{
			// Store density code for sequential devices
			if (scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL)
			{
				scsiDev.target->liveCfg.tapeDensity = scsiDev.data[idx];
			}

			uint32_t bytesPerSector =
				(((uint32_t)scsiDev.data[idx+5]) << 16) |
				(((uint32_t)scsiDev.data[idx+6]) << 8) |
				scsiDev.data[idx+7];

			// Sane values only, ok ?
			if (scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL && bytesPerSector == 0)
			{
				// value okay, setting to variable length transfers for tape
			}
			else if ((bytesPerSector < modeMinSectorSize()) ||
					(bytesPerSector > modeMaxSectorSize()))
			{
				goto bad;
			}

			scsiDev.target->liveCfg.bytesPerSector = bytesPerSector;
			if (bytesPerSector != scsiDev.target->cfg->bytesPerSector)
			{
				s2s_configSave(scsiDev.target->targetId, bytesPerSector);
			}
		}
		idx += blockDescLen;

		while (idx < scsiDev.dataLen)
		{
			// Change from SCSI2SD: if code page is 0x0 (vendor-specific) it
			// will not follow the normal page mode format and cannot be
			// parsed, but isn't necessarily an error. Instead, just treat it
			// as an 'end of data' field and allow normal command completion.
			int pageCode = scsiDev.data[idx] & 0x3F;
			if (pageCode == 0) goto out;

			int pageLen = scsiDev.data[idx + 1];

			switch (pageCode)
			{
			case 0x02: // Disconnect-Reconnect Page
			{
#ifdef PLATFORM_AS400
				// IBM 0671S15 CISC disks use a captured two-byte form of
				// mode page 0x02 (01 80), not the standard 14-byte SCSI-2
				// Disconnect-Reconnect page. A B10 sends it with PF=1, SP=1
				// during LIC installation; rejecting it with ASC/ASCQ 26/00
				// leads to repeated MODE SELECT retries and SRC 6100/3100.
				// Only accept the captured form on a profiled 520-byte AS/400
				// fixed disk; leave standard parsing unchanged everywhere else.
				if (pageLen == 0x02 &&
					scsiDev.target->cfg->deviceType == S2S_CFG_FIXED &&
					scsiDev.data[idx+2] == 0x01 &&
					scsiDev.data[idx+3] == 0x80)
				{
					uint32_t as400BlockSize = 0, as400Sectors = 0;
					if (getAS400ProfileCapacity(scsiDev.target->targetId,
						&as400BlockSize, &as400Sectors) &&
						as400BlockSize == 520)
					{
						break; // IBM-specific page has no standard disconnect fields.
					}
				}
#endif
				if (pageLen != 0x0E) goto bad;

				uint16_t disconnectTimeLimit =
					(((uint16_t)scsiDev.data[idx+6]) << 8) |
					scsiDev.data[idx+7];
				uint16_t maxBurstSize =
					(((uint16_t)scsiDev.data[idx+10]) << 8) |
					scsiDev.data[idx+11];
				uint8_t dtdc = scsiDev.data[idx+12] & 0x03;

				// SCSI-2 8.3.3.2: if DTDC is non-zero and maximum burst
				// size is non-zero, the target shall return CHECK
				// CONDITION / ILLEGAL REQUEST / INVALID FIELD IN
				// PARAMETER LIST.
				if (dtdc != 0 && maxBurstSize != 0) goto bad;

				// SCSI-2 6.6.6: honored as the negotiated half of "a
				// disconnection delay (table 7) or the disconnect time
				// limit mode parameter, whichever is greater" -- see
				// scsiReconnect(). Units are 100us increments; zero
				// means no additional limit beyond table 7's fixed
				// floor. The other fields on this page (buffer full/
				// empty ratio, bus inactivity limit, connect time
				// limit, DTDC itself) have no consumer yet -- nothing
				// currently decides *when* to disconnect based on them.
				scsiDev.target->liveCfg.disconnectTimeLimit = disconnectTimeLimit;
			}
			break;
			case 0x03: // Format Device Page
			{
				if (pageLen != 0x16) goto bad;

				// Fill out the configured bytes-per-sector
				uint16_t bytesPerSector =
					(((uint16_t)scsiDev.data[idx+12]) << 8) |
					scsiDev.data[idx+13];

				// Sane values only, ok ?
				if (scsiDev.target->cfg->deviceType == S2S_CFG_SEQUENTIAL && bytesPerSector == 0)
				{
					// value okay, setting to variable length transfers for tape
				}
				else if ((bytesPerSector < modeMinSectorSize()) ||
					(bytesPerSector > modeMaxSectorSize()))
				{
					goto bad;
				}

				scsiDev.target->liveCfg.bytesPerSector = bytesPerSector;
				if (scsiDev.cdb[1] & 1) // SP Save Pages flag
				{
					s2s_configSave(scsiDev.target->targetId, bytesPerSector);
				}
			}
			break;
			case 0x0E: // CD audio control page
			{
				if (!modeSelectCDAudioControlPage(pageLen, idx)) goto bad;
			}
			break;
			case 0x2F: // Iomega vendor page (Jaz: drive sleep time)
			{
				if (!S2S_CFG_IS_JAZ(scsiDev.target->cfg->deviceType)) break;
				if (pageLen != 4) goto bad;
				memcpy(scsiDev.target->liveCfg.jazVendorPage, &scsiDev.data[idx + 2], 4);
			}
			break;
			//default:

				// Easiest to just ignore for now. We'll get here when changing
				// the SCSI block size via the descriptor header.
			}
			idx += 2 + pageLen;
		}
	}

	goto out;

// SCSI2 8.2.8 separates a parameter list that is too short for what it
// describes (1Ah) from one whose contents are unsupported (26h).
badLength:
	scsiDev.status = CHECK_CONDITION;
	scsiDev.target->sense.code = ILLEGAL_REQUEST;
	scsiDev.target->sense.asc = PARAMETER_LIST_LENGTH_ERROR;
	goto out;

bad:
	scsiDev.status = CHECK_CONDITION;
	scsiDev.target->sense.code = ILLEGAL_REQUEST;
	scsiDev.target->sense.asc = INVALID_FIELD_IN_PARAMETER_LIST;

out:
	scsiDev.phase = STATUS;
}

int scsiModeCommand()
{
	int commandHandled = 1;

	uint8_t command = scsiDev.cdb[0];

	// We don't currently support the setting of any parameters.
	// (ie. no MODE SELECT(6) or MODE SELECT(10) commands)

	if (command == 0x1A)
	{
		// MODE SENSE(6)
		int dbd = scsiDev.cdb[1] & 0x08; // Disable block descriptors
		int pc = scsiDev.cdb[2] >> 6; // Page Control
		int pageCode = scsiDev.cdb[2] & 0x3F;
		int allocLength = scsiDev.cdb[4];

		// SCSI1 standard: (CCS X3T9.2/86-52)
		// "An Allocation Length of zero indicates that no MODE SENSE data shall
		// be transferred. This condition shall not be considered as an error."
		
		// SCSI-2 sections 8.2.10/8.2.11: CDB byte 3 is Reserved.
		// SPC-3+ redefines it as SUBPAGE CODE. Reject non-zero.
		if (scsiDev.cdb[3] != 0)
		{
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
			scsiDev.phase = STATUS;
		}
		else
		{
			doModeSense(1, dbd, pc, pageCode, allocLength);
		}
	}
	else if (command == 0x5A)
	{
		// MODE SENSE(10)
		int dbd = scsiDev.cdb[1] & 0x08; // Disable block descriptors
		int pc = scsiDev.cdb[2] >> 6; // Page Control
		int pageCode = scsiDev.cdb[2] & 0x3F;
		int allocLength =
			(((uint16_t) scsiDev.cdb[7]) << 8) +
			scsiDev.cdb[8];
		doModeSense(0, dbd, pc, pageCode, allocLength);
		if (scsiDev.cdb[3] != 0)
		{
			scsiDev.status = CHECK_CONDITION;
			scsiDev.target->sense.code = ILLEGAL_REQUEST;
			scsiDev.target->sense.asc = INVALID_FIELD_IN_CDB;
			scsiDev.phase = STATUS;
		}
		else
		{
			doModeSense(0, dbd, pc, pageCode, allocLength);
		}
	}
	else if (command == 0x15)
	{
		// MODE SELECT(6)
		int len = scsiDev.cdb[4];
		if (len == 0)
		{
			// If len == 0, then transfer no data. From the SCSI 2 standard:
			//      A parameter list length of zero indicates that no data shall
			//      be transferred. This condition shall not be considered as an
			//		error.
			scsiDev.phase = STATUS;
		}
		else
		{
			scsiDev.dataLen = len;
			scsiDev.phase = DATA_OUT;
			scsiDev.postDataOutHook = doModeSelect;
		}
	}
	else if (command == 0x55)
	{
		// MODE SELECT(10)
		int allocLength = (((uint16_t) scsiDev.cdb[7]) << 8) + scsiDev.cdb[8];
		if (allocLength == 0)
		{
			// If len == 0, then transfer no data. From the SCSI 2 standard:
			//      A parameter list length of zero indicates that no data shall
			//      be transferred. This condition shall not be considered as an
			//		error.
			scsiDev.phase = STATUS;
		}
		else
		{
			scsiDev.dataLen = allocLength;
			scsiDev.phase = DATA_OUT;
			scsiDev.postDataOutHook = doModeSelect;
		}
	}
	else
	{
		commandHandled = 0;
	}

	return commandHandled;
}
