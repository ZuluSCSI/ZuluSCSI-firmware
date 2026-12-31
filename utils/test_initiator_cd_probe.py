#!/usr/bin/env python3
"""Compile and test the initiator mode CD probe against a fake CD-ROM drive.

The probe reads the table of contents and decides whether a disc is imaged as
.iso or as .bin/.cue. Addresses in the table of contents count logical blocks,
so the probe has to get the drive to use one block per CD sector first. These
tests cover drives that start up with 512 byte blocks, as the ones made for
Sun, DEC and SGI computers do, and drives where the block size cannot be read
or changed.

This is a host-side behavior harness, not an emulation of a SCSI bus. The
production code from the drive commands up to scsiInitiatorCDProbe() is
extracted verbatim and compiled against a fake drive that answers the SCSI
commands. A full PlatformIO build and a test with a real drive are still
required.
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/ZuluSCSI_initiator_cdrom.cpp"

# The extracted code starts at the constants and ends after scsiInitiatorCDProbe()
REGION_START = "#define CD_RAW_SECTOR"
REGION_END = "uint32_t scsiInitiatorCDTotalSectors()"

HARNESS_HEAD = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "ZuluSCSI_initiator_cdrom.h"

#define CONFIGFILE "zuluscsi.ini"

enum {
    RECOVERED_ERROR = 1,
    NOT_READY = 2,
    ILLEGAL_REQUEST = 5,
    UNIT_ATTENTION = 6
};

struct { uint8_t data[65536]; } scsiDev;

struct bytearray { bytearray(const uint8_t *, size_t) {} };
template<typename... T> void dbgmsg(T...) {}
template<typename... T> void logmsg(T...) {}

// Value of InitiatorCDBinCue in zuluscsi.ini, -1 when it is not set
static long g_ini_bincue = -1;
long ini_getl(const char *, const char *, long, const char *) { return g_ini_bincue; }

struct FakeTrack {
    uint8_t number;
    uint8_t control;    // 0x04 for data tracks, 0x00 for audio
    uint32_t start;     // In CD sectors
};

struct FakeDrive {
    // Drive and disc under test
    uint32_t blocklen = 2048;           // Block size the drive starts up with
    bool readcap_ok = true;             // READ CAPACITY works
    bool readcap_zero_blocklen = false; // READ CAPACITY reports a block size of 0
    bool mode_select_ok = true;         // MODE SELECT works
    bool ua_after_mode_select = false;  // UNIT ATTENTION follows a MODE SELECT
    std::vector<FakeTrack> tracks;
    uint32_t leadout = 0;               // In CD sectors

    // What the probe did
    bool unit_attention = false;
    uint8_t sense_key = 0;
    int commands = 0;
    int mode_selects = 0;
    int toc_reads = 0;
    int toc_reads_with_unit_attention = 0;

    // Blocks smaller than 2048 bytes split a CD sector into several blocks,
    // and every address the drive takes or reports counts those blocks.
    uint32_t blocksPerSector() const { return (blocklen < 2048) ? 2048 / blocklen : 1; }

    int check(uint8_t key) { sense_key = key; return 2; }

    const FakeTrack *trackAt(uint32_t sector) const
    {
        const FakeTrack *found = nullptr;
        for (const FakeTrack &t : tracks)
        {
            if (t.start <= sector) found = &t;
        }
        return (sector < leadout) ? found : nullptr;
    }

    int run(const uint8_t *cmd, uint8_t *in, size_t inlen, const uint8_t *out, size_t outlen)
    {
        commands++;
        uint8_t opcode = cmd[0];
        if (opcode == 0x43 && unit_attention) toc_reads_with_unit_attention++;
        if (unit_attention)
        {
            unit_attention = false;
            return check(UNIT_ATTENTION);
        }

        uint32_t lba = ((uint32_t)cmd[2] << 24) | ((uint32_t)cmd[3] << 16) | ((uint32_t)cmd[4] << 8) | cmd[5];
        const FakeTrack *track = trackAt(lba / blocksPerSector());

        switch (opcode)
        {
            case 0x00: // TEST UNIT READY
                return 0;

            case 0x25: // READ CAPACITY
            {
                if (!readcap_ok) return check(ILLEGAL_REQUEST);
                uint32_t last = leadout * blocksPerSector() - 1;
                uint32_t reported = readcap_zero_blocklen ? 0 : blocklen;
                uint8_t response[8] = {
                    (uint8_t)(last >> 24), (uint8_t)(last >> 16), (uint8_t)(last >> 8), (uint8_t)last,
                    (uint8_t)(reported >> 24), (uint8_t)(reported >> 16), (uint8_t)(reported >> 8), (uint8_t)reported
                };
                assert(inlen == sizeof(response));
                memcpy(in, response, sizeof(response));
                return 0;
            }

            case 0x15: // MODE SELECT(6) with a block descriptor
                mode_selects++;
                if (!mode_select_ok) return check(ILLEGAL_REQUEST);
                assert(outlen == 12 && out[3] == 8);
                blocklen = ((uint32_t)out[9] << 16) | ((uint32_t)out[10] << 8) | out[11];
                unit_attention = ua_after_mode_select;
                return 0;

            case 0x43: // READ TOC
            {
                uint8_t toc[4 + 8 * 100] = {0};
                size_t len = 4;
                if ((cmd[2] & 0x0F) == 1)
                {
                    // Session information: a single session
                    toc[2] = toc[3] = 1;
                    toc[6] = tracks.front().number;
                    len = 12;
                }
                else
                {
                    toc[2] = tracks.front().number;
                    toc[3] = tracks.back().number;
                    std::vector<FakeTrack> entries = tracks;
                    entries.push_back({0xAA, tracks.back().control, leadout});
                    for (const FakeTrack &t : entries)
                    {
                        uint32_t address = t.start * blocksPerSector();
                        toc[len + 1] = 0x10 | t.control;
                        toc[len + 2] = t.number;
                        toc[len + 4] = address >> 24;
                        toc[len + 5] = address >> 16;
                        toc[len + 6] = address >> 8;
                        toc[len + 7] = address;
                        len += 8;
                    }
                    toc_reads++;
                }
                toc[0] = (len - 2) >> 8;
                toc[1] = (len - 2);
                memcpy(in, toc, (inlen < len) ? inlen : len);
                return 0;
            }

            case 0xBE: // READ CD, raw 2352 byte sectors
                if (!track) return check(ILLEGAL_REQUEST);
                memset(in, 0, inlen);
                if (track->control & 0x04)
                {
                    memset(in + 1, 0xFF, 10); // Sync pattern of a data sector
                    in[15] = 1;               // Mode 1
                }
                return 0;

            case 0x28: // READ(10), only data tracks
                if (!track || !(track->control & 0x04)) return check(ILLEGAL_REQUEST);
                memset(in, 0, inlen);
                return 0;

            default:
                return check(ILLEGAL_REQUEST);
        }
    }
};

static FakeDrive *g_drive;

int scsiInitiatorRunCommand(int, const uint8_t *command, size_t,
                            uint8_t *bufIn, size_t bufInLen,
                            const uint8_t *bufOut, size_t bufOutLen)
{
    return g_drive->run(command, bufIn, bufInLen, bufOut, bufOutLen);
}

bool scsiRequestSense(int, uint8_t *sense_key, uint8_t *sense_asc = nullptr, uint8_t *sense_ascq = nullptr)
{
    if (sense_key) *sense_key = g_drive->sense_key;
    if (sense_asc) *sense_asc = 0;
    if (sense_ascq) *sense_ascq = 0;
    g_drive->sense_key = 0;
    return true;
}

// Like the function in ZuluSCSI_initiator.cpp, this leaves the results
// untouched when the drive answers with CHECK CONDITION.
bool scsiInitiatorReadCapacity(int target_id, uint32_t *sectorcount, uint32_t *sectorsize)
{
    uint8_t command[10] = {0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t response[8] = {0};
    int status = scsiInitiatorRunCommand(target_id, command, sizeof(command),
                                         response, sizeof(response), NULL, 0);
    if (status != 0)
    {
        uint8_t sense_key;
        scsiRequestSense(target_id, &sense_key);
        return false;
    }

    *sectorcount = (((uint32_t)response[0] << 24) | ((uint32_t)response[1] << 16)
                    | ((uint32_t)response[2] << 8) | response[3]) + 1;
    *sectorsize = ((uint32_t)response[4] << 24) | ((uint32_t)response[5] << 16)
                  | ((uint32_t)response[6] << 8) | response[7];
    return true;
}

bool scsiTestUnitReady(int target_id)
{
    for (int retries = 0; retries < 2; retries++)
    {
        uint8_t command[6] = {0x00, 0, 0, 0, 0, 0};
        if (scsiInitiatorRunCommand(target_id, command, sizeof(command), NULL, 0, NULL, 0) == 0)
        {
            return true;
        }
        uint8_t sense_key;
        scsiRequestSense(target_id, &sense_key);
    }
    return false;
}
"""

HARNESS_TAIL = r"""
// 13 minute mixed mode disc. Counted in 512 byte blocks the lead-out is at
// 240000, which is still a possible position on a CD.
static FakeDrive mixedModeDisc()
{
    FakeDrive drive;
    drive.tracks = {{1, 0x04, 0}, {2, 0x00, 20000}, {3, 0x00, 40000}};
    drive.leadout = 60000;
    return drive;
}

// 74 minute audio disc. Counted in 512 byte blocks the lead-out is past
// the end of any CD.
static FakeDrive longAudioDisc()
{
    FakeDrive drive;
    drive.tracks = {{1, 0x00, 0}, {2, 0x00, 150000}};
    drive.leadout = 74 * 60 * 75 - 150;
    return drive;
}

static FakeDrive dataDisc(uint32_t leadout)
{
    FakeDrive drive;
    drive.tracks = {{1, 0x04, 0}};
    drive.leadout = leadout;
    return drive;
}

static initiator_cd_image_t probe(FakeDrive &drive, long ini_bincue = -1)
{
    g_drive = &drive;
    g_ini_bincue = ini_bincue;
    return scsiInitiatorCDProbe(3, "TOSHIBA ");
}

// The probe must have ended up with the track positions in CD sectors,
// whatever block size the drive started with.
static void assertTracksInSectors(const FakeDrive &drive)
{
    assert(g_cd.track_count == (int)drive.tracks.size());
    for (int i = 0; i < g_cd.track_count; i++)
    {
        assert(g_cd.tracks[i].number == drive.tracks[i].number);
        assert(g_cd.tracks[i].start == drive.tracks[i].start);
    }
    assert(g_cd.tracks[g_cd.track_count - 1].end == drive.leadout);
    assert(g_cd.leadout == drive.leadout);
}

static void test2048ByteDrive()
{
    // A drive that already uses 2048 byte blocks is not sent a MODE SELECT.
    FakeDrive drive = mixedModeDisc();
    assert(probe(drive) == INITIATOR_CD_IMAGE_BINCUE);
    assert(drive.mode_selects == 0);
    assertTracksInSectors(drive);

    // Discs up to 99 minutes are accepted.
    FakeDrive longest = longAudioDisc();
    longest.leadout = 99 * 60 * 75 - 150;
    assert(probe(longest) == INITIATOR_CD_IMAGE_BINCUE);
    assertTracksInSectors(longest);

    // A disc with a single data track is still imaged as .iso.
    FakeDrive data = dataDisc(300000);
    assert(probe(data) == INITIATOR_CD_IMAGE_ISO);
    assert(data.mode_selects == 0);
}

static void test512ByteDrive()
{
    // The drive is switched to 2048 byte blocks before the table of contents
    // is read. Without that every track would start at four times its sector
    // number, and on this short disc nothing else would show the mistake.
    FakeDrive drive = mixedModeDisc();
    drive.blocklen = 512;
    assert(probe(drive) == INITIATOR_CD_IMAGE_BINCUE);
    assert(drive.blocklen == 2048);
    assertTracksInSectors(drive);
    assert(g_cd.mode_changed);

    // The UNIT ATTENTION that follows the MODE SELECT on some drives is
    // cleared before the table of contents is read.
    FakeDrive attention = mixedModeDisc();
    attention.blocklen = 512;
    attention.ua_after_mode_select = true;
    assert(probe(attention) == INITIATOR_CD_IMAGE_BINCUE);
    assert(attention.toc_reads_with_unit_attention == 0);
    assertTracksInSectors(attention);

    // A data disc is imaged as .iso, and the drive is left with 2048 byte
    // blocks for the READ CAPACITY that the .iso imaging does next.
    FakeDrive data = dataDisc(300000);
    data.blocklen = 512;
    assert(probe(data) == INITIATOR_CD_IMAGE_ISO);
    assert(data.blocklen == 2048);

    // The same works when the block size cannot be read: 2048 byte blocks are
    // selected without knowing what the drive used before.
    FakeDrive unknown = mixedModeDisc();
    unknown.blocklen = 512;
    unknown.readcap_ok = false;
    assert(probe(unknown) == INITIATOR_CD_IMAGE_BINCUE);
    assert(unknown.blocklen == 2048);
    assertTracksInSectors(unknown);

    // InitiatorCDBinCue = 0 turns the probe off, the drive is not touched.
    FakeDrive off = mixedModeDisc();
    off.blocklen = 512;
    assert(probe(off, 0) == INITIATOR_CD_IMAGE_ISO);
    assert(off.commands == 0 && off.blocklen == 512);
}

static void testBlockSizeCannotBeChanged()
{
    // 512 byte blocks that cannot be changed: the table of contents is not
    // used at all and the disc is imaged as .iso, even when .bin/.cue is forced.
    FakeDrive fixed = mixedModeDisc();
    fixed.blocklen = 512;
    fixed.mode_select_ok = false;
    assert(probe(fixed) == INITIATOR_CD_IMAGE_ISO);
    assert(fixed.toc_reads == 0);
    assert(probe(fixed, 1) == INITIATOR_CD_IMAGE_ISO);
    assert(fixed.toc_reads == 0);

    // Block sizes larger than 2048 bytes still have one block per CD sector,
    // so the table of contents can be used as it is.
    FakeDrive raw = longAudioDisc();
    raw.blocklen = 2352;
    raw.mode_select_ok = false;
    assert(probe(raw) == INITIATOR_CD_IMAGE_BINCUE);
    assertTracksInSectors(raw);

    // A block size of 0 from READ CAPACITY says nothing about the addresses.
    FakeDrive zero = longAudioDisc();
    zero.readcap_zero_blocklen = true;
    zero.mode_select_ok = false;
    assert(probe(zero) == INITIATOR_CD_IMAGE_BINCUE);
    assertTracksInSectors(zero);

    // Neither READ CAPACITY nor MODE SELECT works on a drive with 2048 byte
    // blocks: the table of contents is used.
    FakeDrive plain = longAudioDisc();
    plain.readcap_ok = false;
    plain.mode_select_ok = false;
    assert(probe(plain) == INITIATOR_CD_IMAGE_BINCUE);
    assertTracksInSectors(plain);

    // The same drive with 512 byte blocks: the lead-out is past the end of
    // any CD, which shows that the addresses are not CD sectors.
    FakeDrive hidden = longAudioDisc();
    hidden.blocklen = 512;
    hidden.readcap_ok = false;
    hidden.mode_select_ok = false;
    assert(probe(hidden) == INITIATOR_CD_IMAGE_ISO);
    assert(hidden.toc_reads > 0);
}

static void testDiscLargerThanCD()
{
    // A DVD has its lead-out past the end of any CD. It is imaged as .iso
    // even when .bin/.cue is forced, because a .cue sheet cannot describe it.
    FakeDrive dvd = dataDisc(2295104);
    assert(probe(dvd) == INITIATOR_CD_IMAGE_ISO);
    assert(probe(dvd, 1) == INITIATOR_CD_IMAGE_ISO);
    assert(dvd.mode_selects == 0);
}

int main()
{
    test2048ByteDrive();
    test512ByteDrive();
    testBlockSizeCannotBeChanged();
    testDiscLargerThanCD();
    std::puts("PASS: initiator CD probe block size and table of contents checks");
    return 0;
}
"""


def extract_region(source, start_marker, end_marker):
    start = source.index(start_marker)
    return source[start:source.index(end_marker, start)]


def main():
    code = (
        HARNESS_HEAD
        + "\n"
        + extract_region(SOURCE.read_text(), REGION_START, REGION_END)
        + "\n"
        + HARNESS_TAIL
    )
    with tempfile.TemporaryDirectory(prefix="initiator-cd-probe-") as temp:
        sourcefile = Path(temp) / "test_initiator_cd_probe.cpp"
        exe = Path(temp) / "test_initiator_cd_probe"
        sourcefile.write_text(code)
        subprocess.run(
            [os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(ROOT / "src"),
             "-Wall", "-Wextra", "-Werror", str(sourcefile), "-o", str(exe)],
            check=True,
        )
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
