#!/usr/bin/env python3
"""Compile and test the initiator mode CD imaging against a fake CD-ROM drive.

Initiator mode images discs with audio or several tracks into a .bin file and
a .cue sheet. These tests run the production code from
src/ZuluSCSI_initiator_cdrom.cpp against a fake drive and a fake SD card, the
same way ZuluSCSI_initiator.cpp runs it: probe the disc, image it step by step
and write the cue sheet. They cover

  - the block size of the drive and the checks on the table of contents,
  - how the method for reading audio and data tracks is chosen,
  - multisession discs,
  - read errors, retries and unreadable areas at the end of a track,
  - the contents of the .bin file and the .cue sheet.

Every imaging test ends by checking the image as a whole: each track in the
cue sheet has to be at its position on the disc, and each sector stored in the
.bin file has to be the disc sector that the cue sheet says it is.

This is a host-side behavior harness, not an emulation of a SCSI bus. The
production code is extracted verbatim, from the constants to the end of the
file. A full PlatformIO build and a test with a real drive are still required.

The cue sheets can also be read back with the CUEParser library that the CD-ROM
emulation uses, to check that the emulation finds every track where the
initiator stored it:

    python3 utils/test_initiator_cdrom.py --cueparser .pio/libdeps/ZuluSCSI_RP2040/CUEParser/src

That check is not on by default because it depends on the version of the
library, see the comment at checkWithCUEParser() below.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/ZuluSCSI_initiator_cdrom.cpp"

# The extracted code starts at the constants and ends at the closing #endif
REGION_START = "#define CD_RAW_SECTOR"
REGION_END = "#endif"

HARNESS_HEAD = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ZuluSCSI_initiator_cdrom.h"

#ifdef WITH_CUEPARSER
#include "CUEParser.h"
#endif

#define CONFIGFILE "zuluscsi.ini"

enum {
    RECOVERED_ERROR = 1,
    NOT_READY = 2,
    MEDIUM_ERROR = 3,
    ILLEGAL_REQUEST = 5,
    UNIT_ATTENTION = 6
};

// Same size as the buffer in the firmware: 27 raw sectors or 32 data sectors per read
struct { uint8_t data[65536]; } scsiDev;

struct bytearray { bytearray(const uint8_t *, size_t) {} };
template<typename... T> void dbgmsg(T...) {}
template<typename... T> void logmsg(T...) {}

static uint32_t g_millis;
uint32_t millis() { return g_millis += 10; }

// The retry and error counters on the display
static uint32_t g_ui_retries, g_ui_errors;
void UIInitiatorRetry(uint8_t) { g_ui_retries++; }
void UIInitiatorSkippedSector(uint8_t) { g_ui_errors++; }

// Value of InitiatorCDBinCue in zuluscsi.ini, -1 when it is not set
static long g_ini_bincue = -1;
long ini_getl(const char *, const char *, long, const char *) { return g_ini_bincue; }

/*************************************
 * Test results                      *
 *************************************/

static int g_failures;
static const char *g_test = "";

static void reportFailure(int line, const std::string &what)
{
    std::printf("FAIL: %s, line %d: %s\n", g_test, line, what.c_str());
    g_failures++;
}

template<typename A, typename B>
static void checkEqual(int line, const char *expr, A value, B expected)
{
    if ((long long)value != (long long)expected)
    {
        reportFailure(line, std::string(expr) + " is " + std::to_string((long long)value)
                            + ", expected " + std::to_string((long long)expected));
    }
}

#define CHECK(cond) do { if (!(cond)) reportFailure(__LINE__, #cond); } while (0)
#define CHECK_EQ(value, expected) checkEqual(__LINE__, #value, (value), (expected))
#define CHECK_TEXT(value, expected) do { \
        if (std::string(value) != std::string(expected)) \
            reportFailure(__LINE__, std::string(#value) + " is\n" + std::string(value) \
                                    + "\nexpected\n" + std::string(expected)); \
    } while (0)

/*************************************
 * Fake SD card                      *
 *************************************/

#define O_WRONLY 0x01
#define O_CREAT  0x02
#define O_TRUNC  0x04

#define BIN_NAME "CD3-imaged.bin"
#define CUE_NAME "CD3-imaged.cue"

static struct {
    std::map<std::string, std::string> files;
    uint64_t bin_capacity = UINT64_MAX; // Writes that grow the .bin file past this fail
    bool fail_truncate = false;
    bool fail_cue_open = false;
} g_sd;

class FsFile
{
public:
    bool isOpen() const { return m_data != nullptr; }
    void close() { m_data = nullptr; }
    void flush() {}
    uint64_t curPosition() const { return m_pos; }

    size_t write(const void *buf, size_t len)
    {
        if (m_is_bin && m_pos + len > g_sd.bin_capacity) return 0;
        m_data->resize(m_pos);
        m_data->append((const char*)buf, len);
        m_pos += len;
        return len;
    }

    bool truncate(uint64_t size)
    {
        if (g_sd.fail_truncate || size > m_data->size()) return false;
        m_data->resize(size);
        return true;
    }

    bool seek(uint64_t pos)
    {
        if (pos > m_data->size()) return false;
        m_pos = pos;
        return true;
    }

    std::string *m_data = nullptr;
    uint64_t m_pos = 0;
    bool m_is_bin = false;
};

struct SdFs {
    FsFile open(const char *name, int)
    {
        FsFile file;
        file.m_is_bin = (std::string(name) == BIN_NAME);
        if (file.m_is_bin || !g_sd.fail_cue_open)
        {
            file.m_data = &g_sd.files[name];
            file.m_data->clear();
        }
        return file;
    }
} SD;

/*************************************
 * Fake CD-ROM drive                 *
 *************************************/

#define NO_SECTOR 0xFFFFFFFF

struct FakeTrack {
    uint8_t number;
    uint8_t control;    // 0x04 for data tracks, other bits are the audio flags
    uint32_t start;     // In CD sectors
    uint8_t mode = 1;   // Mode of a data track, 1 or 2

    bool audio() const { return (control & 0x04) == 0; }
};

struct FakeRead {
    uint32_t sector;
    uint32_t count;
    bool ok;
};

struct FakeDrive {
    // The disc
    std::vector<FakeTrack> tracks;
    uint32_t leadout = 0;                   // In CD sectors
    int sessions = 1;
    uint8_t first_track_last_session = 1;
    std::vector<std::pair<uint32_t, uint32_t>> unreadable; // Ranges of sectors, end not included
    std::map<uint32_t, int> flaky;          // Sector -> number of reads that still fail
    std::map<uint32_t, bool> recovered;     // Sectors that read with RECOVERED ERROR

    // The drive
    uint32_t blocklen = 2048;               // Block size the drive starts up with
    uint8_t density = 0;
    bool readcap_ok = true;                 // READ CAPACITY works
    bool readcap_zero_blocklen = false;     // READ CAPACITY reports a block size of 0
    bool mode_select_ok = true;             // MODE SELECT works
    bool mode_select_no_pf = false;         // ... but only without the page format bit
    bool ua_after_mode_select = false;      // UNIT ATTENTION follows a MODE SELECT
    bool toc_needs_first_track = false;     // READ TOC does not accept starting track 0
    bool session_info_ok = true;            // READ TOC knows the session information format
    bool read_cd = true;                    // READ CD (0xBE) reads audio
    bool read_cd_data = true;               // READ CD (0xBE) reads raw data sectors
    bool read_cd_data_sync = true;          // ... and they start with the sync pattern
    bool read_d8 = false;                   // READ CDDA (0xD8) reads audio
    bool read_d4 = false;                   // NEC READ CDDA (0xD4) reads audio
    bool select_density_82 = false;         // MODE SELECT accepts density code 0x82
    bool select_2352 = false;               // MODE SELECT accepts 2352 byte blocks with density 0
    bool read10_audio = false;              // READ(10) reads audio once 2352 byte blocks are selected
    bool read10_data = true;                // READ(10) reads data with 2048 byte blocks
    uint32_t dies_at = NO_SECTOR;           // Drive stops responding when this sector is read
    uint32_t attention_at = NO_SECTOR;      // UNIT ATTENTION once when this sector is read
    uint32_t ejected_at = NO_SECTOR;        // The disc is ejected when this sector is read
    bool not_ready_for_damage = false;      // Unreadable sectors are reported with NOT READY

    // What the firmware did
    bool dead = false;
    bool ejected = false;
    int commands_without_disc = 0;          // MODE SELECT not counted
    bool unit_attention = false;
    uint8_t sense_key = 0;
    int commands = 0;
    int mode_selects = 0;
    int toc_reads = 0;
    int toc_reads_with_unit_attention = 0;
    std::map<uint8_t, int> opcodes;         // Opcode -> number of commands
    std::vector<FakeRead> reads;

    // Blocks smaller than 2048 bytes split a CD sector into several blocks,
    // and every address the drive takes or reports counts those blocks.
    uint32_t blocksPerSector() const { return (blocklen > 0 && blocklen < 2048) ? 2048 / blocklen : 1; }

    int check(uint8_t key) { sense_key = key; return 2; }

    void damage(uint32_t sector, uint32_t count) { unreadable.push_back({sector, sector + count}); }

    bool isUnreadable(uint32_t sector) const
    {
        for (const auto &range : unreadable)
        {
            if (sector >= range.first && sector < range.second) return true;
        }
        return false;
    }

    const FakeTrack *track(int number) const
    {
        for (const FakeTrack &t : tracks)
        {
            if (t.number == number) return &t;
        }
        return nullptr;
    }

    const FakeTrack *trackAt(uint32_t sector) const
    {
        const FakeTrack *found = nullptr;
        for (const FakeTrack &t : tracks)
        {
            if (t.start <= sector) found = &t;
        }
        return (sector < leadout) ? found : nullptr;
    }

    int failedReads() const
    {
        int count = 0;
        for (const FakeRead &r : reads)
        {
            if (!r.ok) count++;
        }
        return count;
    }

    // Every sector carries its own number, so that the tests can tell where
    // each sector of the image came from. Raw sectors have it after the
    // header, where the user data of a data sector starts.
    void fillSector(uint8_t *p, uint32_t sector, uint32_t size, const FakeTrack &t) const
    {
        memset(p, 0xA5, size);
        if (size == 2352)
        {
            if (!t.audio())
            {
                memset(p, 0xFF, 12);
                p[0] = p[11] = read_cd_data_sync ? 0x00 : 0xFF;
                p[12] = p[13] = p[14] = 0;
                p[15] = t.mode;
            }
            p += 16;
        }
        uint32_t marker[2] = {sector, ~sector};
        for (int i = 0; i < 8; i++)
        {
            p[i] = marker[i / 4] >> (24 - 8 * (i % 4));
        }
    }

    enum read_kind_t { READ_ANY, READ_AUDIO, READ_DATA };

    int readSectors(uint32_t lba, uint32_t count, uint32_t size, read_kind_t kind, uint8_t *in, size_t inlen)
    {
        assert(inlen == (size_t)count * size);
        uint32_t first = lba / blocksPerSector();
        bool bad = false, with_recovery = false;

        for (uint32_t sector = first; sector < first + count; sector++)
        {
            const FakeTrack *t = trackAt(sector);
            if (!t) return check(ILLEGAL_REQUEST);
            if (kind == READ_AUDIO && !t->audio()) return check(ILLEGAL_REQUEST);
            if (kind == READ_DATA && t->audio()) return check(ILLEGAL_REQUEST);

            if (sector == dies_at)
            {
                dead = true;
                return -1;
            }
            if (sector == attention_at)
            {
                attention_at = NO_SECTOR;
                return check(UNIT_ATTENTION);
            }
            if (sector == ejected_at)
            {
                ejected = true;
                return check(NOT_READY);
            }

            if (isUnreadable(sector)) bad = true;
            auto f = flaky.find(sector);
            if (f != flaky.end() && f->second > 0)
            {
                f->second--;
                bad = true;
            }
            if (recovered.count(sector)) with_recovery = true;
        }

        reads.push_back({first, count, !bad});
        if (bad) return check(not_ready_for_damage ? NOT_READY : MEDIUM_ERROR);

        for (uint32_t i = 0; i < count; i++)
        {
            fillSector(in + (size_t)i * size, first + i, size, *trackAt(first + i));
        }
        return with_recovery ? check(RECOVERED_ERROR) : 0;
    }

    int modeSelect(const uint8_t *cmd, const uint8_t *out, size_t outlen)
    {
        mode_selects++;
        if (!mode_select_ok) return check(ILLEGAL_REQUEST);
        if (mode_select_no_pf && (cmd[1] & 0x10)) return check(ILLEGAL_REQUEST);

        // Mode parameter header followed by one block descriptor
        assert(outlen == 12 && out[3] == 8);
        uint8_t new_density = out[4];
        uint32_t new_blocklen = ((uint32_t)out[9] << 16) | ((uint32_t)out[10] << 8) | out[11];
        bool accepted;
        if (new_density == 0x82)
            accepted = select_density_82 && new_blocklen == 2352;
        else if (new_density != 0)
            accepted = false;
        else if (new_blocklen == 2352)
            accepted = select_2352;
        else
            accepted = (new_blocklen == 2048 || new_blocklen == 512);

        if (!accepted) return check(ILLEGAL_REQUEST);
        density = new_density;
        blocklen = new_blocklen;
        unit_attention = ua_after_mode_select;
        return 0;
    }

    int readTOC(const uint8_t *cmd, uint8_t *in, size_t inlen)
    {
        assert((cmd[1] & 0x02) == 0); // Addresses as LBA, not MSF
        uint8_t toc[4 + 8 * 100] = {0};
        size_t len = 4;
        bool session_info = (cmd[2] & 0x0F) == 1 && session_info_ok;
        if (!session_info && cmd[6] == 0 && toc_needs_first_track) return check(ILLEGAL_REQUEST);

        if (session_info)
        {
            const FakeTrack *t = (sessions > 1) ? track(first_track_last_session) : &tracks.front();
            uint32_t address = t->start * blocksPerSector();
            toc[2] = 1;
            toc[3] = sessions;
            toc[5] = 0x10 | t->control;
            toc[6] = t->number;
            toc[8] = address >> 24;
            toc[9] = address >> 16;
            toc[10] = address >> 8;
            toc[11] = address;
            len = 12;
        }
        else
        {
            toc[2] = tracks.front().number;
            toc[3] = tracks.back().number;
            std::vector<FakeTrack> entries = tracks;
            if (leadout > 0) entries.push_back({0xAA, tracks.back().control, leadout});
            for (const FakeTrack &t : entries)
            {
                if (t.number < cmd[6]) continue;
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

    int run(const uint8_t *cmd, uint8_t *in, size_t inlen, const uint8_t *out, size_t outlen)
    {
        if (dead) return -1;

        commands++;
        opcodes[cmd[0]]++;
        if (unit_attention)
        {
            if (cmd[0] == 0x43) toc_reads_with_unit_attention++;
            unit_attention = false;
            return check(UNIT_ATTENTION);
        }

        // Without a disc the drive still takes MODE SELECT, nothing else
        if (ejected && cmd[0] != 0x15)
        {
            commands_without_disc++;
            return check(NOT_READY);
        }

        uint32_t lba = ((uint32_t)cmd[2] << 24) | ((uint32_t)cmd[3] << 16) | ((uint32_t)cmd[4] << 8) | cmd[5];

        switch (cmd[0])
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

            case 0x15: // MODE SELECT(6)
                return modeSelect(cmd, out, outlen);

            case 0x43: // READ TOC
                return readTOC(cmd, in, inlen);

            case 0xBE: // READ CD
            {
                // Expected sector type CD-DA with only user data, or any type with
                // sync, headers, user data and EDC/ECC. Both are 2352 bytes.
                bool cdda = ((cmd[1] >> 2) & 0x07) == 1;
                assert(cmd[9] == (cdda ? 0x10 : 0xF8));
                uint32_t count = ((uint32_t)cmd[6] << 16) | ((uint32_t)cmd[7] << 8) | cmd[8];
                const FakeTrack *t = trackAt(lba / blocksPerSector());
                if (!read_cd || (t && !t->audio() && !read_cd_data)) return check(ILLEGAL_REQUEST);
                return readSectors(lba, count, 2352, cdda ? READ_AUDIO : READ_ANY, in, inlen);
            }

            case 0xD8: // READ CDDA
            {
                if (!read_d8) return check(ILLEGAL_REQUEST);
                uint32_t count = ((uint32_t)cmd[6] << 24) | ((uint32_t)cmd[7] << 16) | ((uint32_t)cmd[8] << 8) | cmd[9];
                return readSectors(lba, count, 2352, READ_AUDIO, in, inlen);
            }

            case 0xD4: // NEC READ CDDA
            {
                if (!read_d4) return check(ILLEGAL_REQUEST);
                uint32_t count = ((uint32_t)cmd[7] << 8) | cmd[8];
                return readSectors(lba, count, 2352, READ_AUDIO, in, inlen);
            }

            case 0x28: // READ(10)
            {
                uint32_t count = ((uint32_t)cmd[7] << 8) | cmd[8];
                if (blocklen == 2048 && read10_data)
                    return readSectors(lba, count, 2048, READ_DATA, in, inlen);
                if (blocklen == 2352 && read10_audio)
                    return readSectors(lba, count, 2352, READ_AUDIO, in, inlen);
                return check(ILLEGAL_REQUEST);
            }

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
    return !g_drive->dead;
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
/*************************************
 * Running the firmware code         *
 *************************************/

static initiator_cd_image_t probe(FakeDrive &drive, long ini_bincue = -1, const char *vendor = "TOSHIBA ")
{
    g_drive = &drive;
    g_ini_bincue = ini_bincue;
    return scsiInitiatorCDProbe(3, vendor);
}

struct Imaging {
    initiator_cd_image_t image = INITIATOR_CD_IMAGE_SKIP;
    initiator_cd_step_t result = INITIATOR_CD_FAILED;
    uint32_t bad_sectors = 0;
    uint32_t total_sectors = 0;
    uint64_t total_bytes = 0;
};

// Probe and image a disc with the calls that ZuluSCSI_initiator.cpp makes
static Imaging imageDisc(FakeDrive &drive, uint8_t max_retry = 5, long ini_bincue = -1,
                         const char *vendor = "TOSHIBA ", const char *bin_name = BIN_NAME)
{
    Imaging imaging;
    g_sd.files.clear();
    imaging.image = probe(drive, ini_bincue, vendor);
    if (imaging.image != INITIATOR_CD_IMAGE_BINCUE)
    {
        return imaging;
    }

    imaging.total_sectors = scsiInitiatorCDTotalSectors();
    imaging.total_bytes = scsiInitiatorCDTotalBytes();
    drive.reads.clear(); // Count only the reads that imaging makes

    FsFile bin = SD.open(BIN_NAME, O_WRONLY | O_CREAT | O_TRUNC);
    scsiInitiatorCDBegin(&bin, bin_name, max_retry);
    g_ui_retries = g_ui_errors = 0;

    // The progress never goes backwards or past the total, and imaging ends.
    // The display never counts more errors than there are bad sectors, so the
    // unreadable sectors of a gap are never shown as errors.
    uint32_t previous = 0;
    for (int steps = 0; ; steps++)
    {
        uint32_t sectors_done = 0, sectors_in_batch = 0;
        imaging.result = scsiInitiatorCDStep(&sectors_done, &sectors_in_batch);
        CHECK(sectors_done >= previous && sectors_done <= imaging.total_sectors);
        CHECK(g_ui_errors <= g_cd.bad_sectors);
        previous = sectors_done;
        if (imaging.result != INITIATOR_CD_CONTINUE)
        {
            break;
        }
        if (steps > 2000000)
        {
            CHECK(!"imaging does not end");
            break;
        }
    }

    if (imaging.result == INITIATOR_CD_DONE)
    {
        CHECK_EQ(previous, imaging.total_sectors);
    }

    // When imaging ends the display has counted every bad sector
    imaging.bad_sectors = scsiInitiatorCDEnd();
    CHECK_EQ(g_ui_errors, imaging.bad_sectors);
    bin.close();
    return imaging;
}

/*************************************
 * Checking the image                *
 *************************************/

struct CueTrack {
    int number = 0;
    std::string mode;
    std::string flags;
    uint32_t pregap = 0;    // In frames
    uint32_t index = 0;     // In frames

    uint32_t sectorSize() const { return (mode == "MODE1/2048") ? 2048 : 2352; }
};

struct Cue {
    std::string file;
    std::vector<CueTrack> tracks;
};

static uint32_t parseMSF(const char *text)
{
    unsigned m = 0, s = 0, f = 0;
    CHECK(std::sscanf(text, "%2u:%2u:%2u", &m, &s, &f) == 3 && std::strlen(text) == 8);
    CHECK(s < 60 && f < 75);
    return (m * 60 + s) * 75 + f;
}

// Reads the cue sheets that the firmware writes, which have one line each for
// FILE, TRACK, FLAGS, PREGAP and INDEX 01, and nothing else.
static Cue parseCue(const std::string &text)
{
    Cue cue;
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t end = text.find("\r\n", pos);
        if (end == std::string::npos)
        {
            CHECK(!"cue sheet line does not end with CR LF");
            break;
        }
        std::string line = text.substr(pos, end - pos);
        pos = end + 2;

        char word[32] = "";
        int number = 0;
        if (line.rfind("FILE \"", 0) == 0)
        {
            size_t quote = line.find('"', 6);
            cue.file = line.substr(6, quote - 6);
            CHECK(cue.tracks.empty() && line.substr(quote) == "\" BINARY");
        }
        else if (std::sscanf(line.c_str(), "  TRACK %2d %31s", &number, word) == 2)
        {
            cue.tracks.push_back(CueTrack());
            cue.tracks.back().number = number;
            cue.tracks.back().mode = word;
        }
        else if (!cue.tracks.empty() && line.rfind("    FLAGS ", 0) == 0)
        {
            cue.tracks.back().flags = line.substr(10);
        }
        else if (!cue.tracks.empty() && line.rfind("    PREGAP ", 0) == 0)
        {
            cue.tracks.back().pregap = parseMSF(line.c_str() + 11);
        }
        else if (!cue.tracks.empty() && line.rfind("    INDEX 01 ", 0) == 0)
        {
            cue.tracks.back().index = parseMSF(line.c_str() + 13);
        }
        else
        {
            reportFailure(__LINE__, "unexpected line in cue sheet: " + line);
        }
    }
    return cue;
}

#define ZERO_SECTOR 0xFFFFFFFE

// Disc sector number of a sector stored in the .bin file, ZERO_SECTOR if it
// is filled with zeros and NO_SECTOR if it is something else.
static uint32_t storedSector(const std::string &bin, uint64_t offset, uint32_t size)
{
    if (offset + size > bin.size()) return NO_SECTOR;

    const uint8_t *p = (const uint8_t*)bin.data() + offset;
    bool zeros = true;
    for (uint32_t i = 0; i < size && zeros; i++)
    {
        zeros = (p[i] == 0);
    }
    if (zeros) return ZERO_SECTOR;

    p += (size == 2352) ? 16 : 0;
    uint32_t sector = readBE32(p);
    return (readBE32(p + 4) == ~sector) ? sector : NO_SECTOR;
}

struct ImageStats {
    int tracks = 0;
    uint32_t stored = 0;    // Sectors in the .bin file
    uint32_t zeros = 0;     // Sectors in the .bin file that are filled with zeros
};

#ifdef WITH_CUEPARSER
// Read the cue sheet with the CUEParser library, as the CD-ROM emulation
// does. The emulation reads a sector of a track from
//     file_offset + sector_length * (lba - data_start)
// so data_start has to be the position of the track on the disc, and the
// first sector of the track has to be stored at file_offset.
//
// Two versions of the library fail this for different images:
//   - v2026.03.13, which the firmware uses now. After a track with PREGAP and
//     no INDEX 00, file_offset is right for the next track and then too small
//     by the length of the PREGAP for all tracks after that one. On a mixed
//     mode disc with an unreadable pregap, audio tracks from track 4 on are
//     read two seconds early.
//   - v2026.03.24 fixes that, but takes INDEX 01 of every track in sectors of
//     that track's own size. In an image with MODE1/2048 data followed by
//     audio it then looks for the audio at the wrong place in the .bin file.
static void checkWithCUEParser(const FakeDrive &drive, const std::string &bin, const std::string &cue_text)
{
    CUEParser parser(cue_text.c_str());
    const CUETrackInfo *info;
    while ((info = parser.next_track()) != nullptr)
    {
        const FakeTrack *t = drive.track(info->track_number);
        if (!t)
        {
            CHECK(!"CUEParser found a track that is not on the disc");
            continue;
        }
        CHECK_EQ(info->data_start, t->start);
        uint32_t stored = storedSector(bin, info->file_offset, info->sector_length);
        if (stored != ZERO_SECTOR || !drive.isUnreadable(t->start))
        {
            CHECK_EQ(stored, t->start);
        }
    }
}
#endif

// Check the .bin file and the cue sheet as a whole against the disc:
//   - every track in the cue sheet is at its position on the disc, counting
//     the sectors in the file before it and all PREGAPs up to it,
//   - every sector in the .bin file is the disc sector that the cue sheet
//     says it is. Zeros are accepted only where the disc cannot be read.
//   - the .bin file has nothing else in it.
// The file offset of a track is the sum of the earlier tracks, each with its
// own sector size.
static ImageStats checkImage(const FakeDrive &drive)
{
    ImageStats stats;
    const std::string &bin = g_sd.files[BIN_NAME];
    Cue cue = parseCue(g_sd.files[CUE_NAME]);
    CHECK_TEXT(cue.file, BIN_NAME);

    uint64_t offset = 0;
    uint32_t unstored = 0;
    for (size_t i = 0; i < cue.tracks.size(); i++)
    {
        const CueTrack &c = cue.tracks[i];
        const FakeTrack *t = drive.track(c.number);
        if (!t)
        {
            CHECK(!"cue sheet has a track that is not on the disc");
            break;
        }

        if (t->audio())
            CHECK_TEXT(c.mode, "AUDIO");
        else if (c.sectorSize() == 2352)
            CHECK_TEXT(c.mode, t->mode == 2 ? "MODE2/2352" : "MODE1/2352");

        unstored += c.pregap;
        CHECK_EQ(c.index + unstored, t->start);

        uint32_t size = c.sectorSize();
        uint32_t frames;
        if (i + 1 < cue.tracks.size())
        {
            CHECK(cue.tracks[i + 1].index >= c.index);
            frames = cue.tracks[i + 1].index - c.index;
        }
        else
        {
            CHECK_EQ((bin.size() - offset) % size, 0);
            frames = (bin.size() - offset) / size;
        }

        uint32_t wrong = 0;
        for (uint32_t frame = 0; frame < frames; frame++)
        {
            uint32_t sector = t->start + frame;
            uint32_t stored = storedSector(bin, offset + (uint64_t)frame * size, size);
            if (stored == ZERO_SECTOR)
            {
                stats.zeros++;
                if (!drive.isUnreadable(sector)) wrong++;
            }
            else if (stored != sector)
            {
                wrong++;
            }
        }
        CHECK_EQ(wrong, 0);

        offset += (uint64_t)frames * size;
        stats.stored += frames;
        stats.tracks++;
    }

    CHECK_EQ(offset, bin.size());

#ifdef WITH_CUEPARSER
    checkWithCUEParser(drive, bin, g_sd.files[CUE_NAME]);
#endif
    return stats;
}

// Image the disc, expect imaging to complete and check the image
static ImageStats imageAndCheck(FakeDrive &drive, uint32_t expected_bad_sectors = 0, uint8_t max_retry = 5,
                                const char *vendor = "TOSHIBA ")
{
    Imaging imaging = imageDisc(drive, max_retry, -1, vendor);
    CHECK_EQ(imaging.image, INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(imaging.result, INITIATOR_CD_DONE);
    CHECK_EQ(imaging.bad_sectors, expected_bad_sectors);
    ImageStats stats = checkImage(drive);
    CHECK_EQ(stats.zeros, expected_bad_sectors);
    return stats;
}

/*************************************
 * Discs                             *
 *************************************/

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

// The discs below are short, so that they can be imaged in full

// One audio track of 400 sectors
static FakeDrive shortAudioDisc()
{
    FakeDrive drive;
    drive.tracks = {{1, 0x00, 0}};
    drive.leadout = 400;
    return drive;
}

// Mixed mode: a data track of 1000 sectors and two audio tracks
static FakeDrive shortMixedDisc()
{
    FakeDrive drive;
    drive.tracks = {{1, 0x04, 0}, {2, 0x00, 1000}, {3, 0x00, 1600}};
    drive.leadout = 2400;
    return drive;
}

// Mixed mode disc where the last 150 sectors of the data track cannot be
// read. They are the pregap of the first audio track.
static FakeDrive shortMixedDiscWithPregap()
{
    FakeDrive drive = shortMixedDisc();
    drive.damage(850, 150);
    return drive;
}

// A longer mixed mode disc, as game discs are: a data track and four audio
// tracks, again with the pregap of the first audio track unreadable. Tracks
// that follow a track with PREGAP are where cue sheet readers go wrong.
static FakeDrive gameDisc()
{
    FakeDrive drive;
    drive.tracks = {{1, 0x04, 0}, {2, 0x00, 1000}, {3, 0x00, 1600}, {4, 0x00, 2000}, {5, 0x00, 2900}};
    drive.leadout = 3300;
    drive.damage(850, 150);
    return drive;
}

// CD-Extra: two audio tracks in the first session and a mode 2 data track in
// the second. The 11400 sectors before the data track are the gap between
// the sessions and cannot be read.
static FakeDrive cdExtraDisc()
{
    FakeDrive drive;
    drive.tracks = {{1, 0x00, 0}, {2, 0x00, 2000}, {3, 0x04, 16000, 2}};
    drive.leadout = 17000;
    drive.sessions = 2;
    drive.first_track_last_session = 3;
    drive.damage(16000 - 11400, 11400);
    return drive;
}

// The tracks that the probe found have to match the disc, with the
// positions in CD sectors whatever block size the drive started with.
static void checkTracksInSectors(const FakeDrive &drive)
{
    CHECK_EQ(g_cd.track_count, drive.tracks.size());
    for (int i = 0; i < g_cd.track_count && i < (int)drive.tracks.size(); i++)
    {
        CHECK_EQ(g_cd.tracks[i].number, drive.tracks[i].number);
        CHECK_EQ(g_cd.tracks[i].start, drive.tracks[i].start);
    }
    CHECK_EQ(g_cd.tracks[g_cd.track_count - 1].end, drive.leadout);
    CHECK_EQ(g_cd.leadout, drive.leadout);
}

/*************************************
 * Block size of the drive           *
 *************************************/

static void test2048ByteDrive()
{
    // A drive that already uses 2048 byte blocks is not sent a MODE SELECT.
    FakeDrive drive = mixedModeDisc();
    CHECK_EQ(probe(drive), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(drive.mode_selects, 0);
    checkTracksInSectors(drive);

    // Discs up to 99 minutes are accepted.
    FakeDrive longest = longAudioDisc();
    longest.leadout = 99 * 60 * 75 - 150;
    CHECK_EQ(probe(longest), INITIATOR_CD_IMAGE_BINCUE);
    checkTracksInSectors(longest);

    // A disc with a single data track is still imaged as .iso.
    FakeDrive data = dataDisc(300000);
    CHECK_EQ(probe(data), INITIATOR_CD_IMAGE_ISO);
    CHECK_EQ(data.mode_selects, 0);
}

static void test512ByteDrive()
{
    // The drive is switched to 2048 byte blocks before the table of contents
    // is read. Without that every track would start at four times its sector
    // number, and on this short disc nothing else would show the mistake.
    FakeDrive drive = mixedModeDisc();
    drive.blocklen = 512;
    CHECK_EQ(probe(drive), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(drive.blocklen, 2048);
    checkTracksInSectors(drive);
    CHECK(g_cd.mode_changed);

    // The UNIT ATTENTION that follows the MODE SELECT on some drives is
    // cleared before the table of contents is read.
    FakeDrive attention = mixedModeDisc();
    attention.blocklen = 512;
    attention.ua_after_mode_select = true;
    CHECK_EQ(probe(attention), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(attention.toc_reads_with_unit_attention, 0);
    checkTracksInSectors(attention);

    // A data disc is imaged as .iso, and the drive is left with 2048 byte
    // blocks for the READ CAPACITY that the .iso imaging does next.
    FakeDrive data = dataDisc(300000);
    data.blocklen = 512;
    CHECK_EQ(probe(data), INITIATOR_CD_IMAGE_ISO);
    CHECK_EQ(data.blocklen, 2048);

    // The same works when the block size cannot be read: 2048 byte blocks are
    // selected without knowing what the drive used before.
    FakeDrive unknown = mixedModeDisc();
    unknown.blocklen = 512;
    unknown.readcap_ok = false;
    CHECK_EQ(probe(unknown), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(unknown.blocklen, 2048);
    checkTracksInSectors(unknown);

    // Some drives take MODE SELECT only without the page format bit.
    FakeDrive no_pf = mixedModeDisc();
    no_pf.blocklen = 512;
    no_pf.mode_select_no_pf = true;
    CHECK_EQ(probe(no_pf), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(no_pf.blocklen, 2048);
    checkTracksInSectors(no_pf);

    // InitiatorCDBinCue = 0 turns the probe off, the drive is not touched.
    FakeDrive off = mixedModeDisc();
    off.blocklen = 512;
    CHECK_EQ(probe(off, 0), INITIATOR_CD_IMAGE_ISO);
    CHECK(off.commands == 0 && off.blocklen == 512);

    // The whole disc images correctly on a drive that started with 512 byte blocks.
    FakeDrive imaged = shortMixedDisc();
    imaged.blocklen = 512;
    CHECK_EQ(imageAndCheck(imaged).tracks, 3);
}

static void testBlockSizeCannotBeChanged()
{
    // 512 byte blocks that cannot be changed: the table of contents is not
    // used at all and the disc is imaged as .iso, even when .bin/.cue is forced.
    FakeDrive fixed = mixedModeDisc();
    fixed.blocklen = 512;
    fixed.mode_select_ok = false;
    CHECK_EQ(probe(fixed), INITIATOR_CD_IMAGE_ISO);
    CHECK_EQ(fixed.toc_reads, 0);
    CHECK_EQ(probe(fixed, 1), INITIATOR_CD_IMAGE_ISO);
    CHECK_EQ(fixed.toc_reads, 0);

    // Block sizes larger than 2048 bytes still have one block per CD sector,
    // so the table of contents can be used as it is.
    FakeDrive raw = longAudioDisc();
    raw.blocklen = 2352;
    raw.mode_select_ok = false;
    CHECK_EQ(probe(raw), INITIATOR_CD_IMAGE_BINCUE);
    checkTracksInSectors(raw);

    // A block size of 0 from READ CAPACITY says nothing about the addresses.
    FakeDrive zero = longAudioDisc();
    zero.readcap_zero_blocklen = true;
    zero.mode_select_ok = false;
    CHECK_EQ(probe(zero), INITIATOR_CD_IMAGE_BINCUE);
    checkTracksInSectors(zero);

    // Neither READ CAPACITY nor MODE SELECT works on a drive with 2048 byte
    // blocks: the table of contents is used.
    FakeDrive plain = longAudioDisc();
    plain.readcap_ok = false;
    plain.mode_select_ok = false;
    CHECK_EQ(probe(plain), INITIATOR_CD_IMAGE_BINCUE);
    checkTracksInSectors(plain);

    // The same drive with 512 byte blocks: the lead-out is past the end of
    // any CD, which shows that the addresses are not CD sectors.
    FakeDrive hidden = longAudioDisc();
    hidden.blocklen = 512;
    hidden.readcap_ok = false;
    hidden.mode_select_ok = false;
    CHECK_EQ(probe(hidden), INITIATOR_CD_IMAGE_ISO);
    CHECK(hidden.toc_reads > 0);
}

/*************************************
 * Table of contents                 *
 *************************************/

static void testTableOfContents()
{
    // A DVD has its lead-out past the end of any CD. It is imaged as .iso
    // even when .bin/.cue is forced, because a .cue sheet cannot describe it.
    FakeDrive dvd = dataDisc(2295104);
    CHECK_EQ(probe(dvd), INITIATOR_CD_IMAGE_ISO);
    CHECK_EQ(probe(dvd, 1), INITIATOR_CD_IMAGE_ISO);
    CHECK_EQ(dvd.mode_selects, 0);

    // Older drives want the number of the first track instead of 0.
    FakeDrive older = shortMixedDisc();
    older.toc_needs_first_track = true;
    CHECK_EQ(probe(older), INITIATOR_CD_IMAGE_BINCUE);
    checkTracksInSectors(older);

    // The first track does not have to be track 1.
    FakeDrive from5 = shortMixedDisc();
    from5.tracks = {{5, 0x04, 0}, {6, 0x00, 1000}, {7, 0x00, 1600}};
    CHECK_EQ(imageAndCheck(from5).tracks, 3);

    // A table of contents that cannot be right is not used.
    FakeDrive no_leadout = shortMixedDisc();
    no_leadout.leadout = 0;
    CHECK_EQ(probe(no_leadout), INITIATOR_CD_IMAGE_ISO);

    FakeDrive backwards = shortMixedDisc();
    backwards.tracks[2].start = 900;
    CHECK_EQ(probe(backwards), INITIATOR_CD_IMAGE_ISO);

    FakeDrive past_leadout = shortMixedDisc();
    past_leadout.tracks[2].start = 2400;
    CHECK_EQ(probe(past_leadout), INITIATOR_CD_IMAGE_ISO);

    // A disc with 99 tracks
    FakeDrive full;
    for (int i = 0; i < 99; i++)
    {
        full.tracks.push_back({(uint8_t)(i + 1), 0x00, (uint32_t)i * 30});
    }
    full.leadout = 99 * 30;
    CHECK_EQ(imageAndCheck(full).tracks, 99);

    // Several data tracks and no audio: an .iso cannot hold the tracks, so
    // the disc is imaged as .bin/.cue
    FakeDrive two_data;
    two_data.tracks = {{1, 0x04, 0}, {2, 0x04, 700, 2}};
    two_data.leadout = 1200;
    CHECK_EQ(imageAndCheck(two_data).tracks, 2);

    // InitiatorCDBinCue = 1 images a disc with a single data track as .bin/.cue
    FakeDrive forced = dataDisc(500);
    CHECK_EQ(probe(forced), INITIATOR_CD_IMAGE_ISO);
    Imaging imaging = imageDisc(forced, 5, 1);
    CHECK_EQ(imaging.image, INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(imaging.result, INITIATOR_CD_DONE);
    CHECK_EQ(checkImage(forced).stored, 500);
}

/*************************************
 * Read methods                      *
 *************************************/

static void testAudioMethods()
{
    // READ CD is used when the drive has it
    FakeDrive mmc = shortAudioDisc();
    mmc.read_d8 = true;
    imageAndCheck(mmc);
    CHECK_EQ(g_cd.audio_method, CD_READ_READCD);
    CHECK_EQ(mmc.opcodes[0xD8], 0);

    // READ CDDA (0xD8) on Plextor and Sony drives
    FakeDrive plextor = shortAudioDisc();
    plextor.read_cd = false;
    plextor.read_d8 = true;
    imageAndCheck(plextor, 0, 5, "PLEXTOR ");
    CHECK_EQ(g_cd.audio_method, CD_READ_D8);

    // READ CDDA (0xD4) on NEC drives
    FakeDrive nec = shortAudioDisc();
    nec.read_cd = false;
    nec.read_d4 = true;
    imageAndCheck(nec, 0, 5, "NEC     ");
    CHECK_EQ(g_cd.audio_method, CD_READ_D4_NEC);

    // Opcode 0xD4 is not sent to drives from other vendors, where it means
    // something else. The disc cannot be imaged then.
    FakeDrive other = shortAudioDisc();
    other.read_cd = false;
    other.read_d4 = true;
    CHECK_EQ(probe(other, -1, "SONY    "), INITIATOR_CD_IMAGE_SKIP);
    CHECK_EQ(other.opcodes[0xD4], 0);

    // READ(10) after selecting density code 0x82 on Toshiba drives
    FakeDrive toshiba = shortAudioDisc();
    toshiba.read_cd = false;
    toshiba.select_density_82 = true;
    toshiba.read10_audio = true;
    imageAndCheck(toshiba);
    CHECK_EQ(g_cd.audio_method, CD_READ_10_D82);

    // READ(10) after selecting a 2352 byte block size
    FakeDrive blocks = shortAudioDisc();
    blocks.read_cd = false;
    blocks.select_2352 = true;
    blocks.read10_audio = true;
    imageAndCheck(blocks);
    CHECK_EQ(g_cd.audio_method, CD_READ_10_2352);

    // The drive is set back to 2048 byte blocks when imaging ends
    CHECK(toshiba.blocklen == 2048 && toshiba.density == 0);
    CHECK(blocks.blocklen == 2048 && blocks.density == 0);

    // The UNIT ATTENTION that follows MODE SELECT on some drives does not make
    // the read that comes after it look like it failed
    FakeDrive attention = shortAudioDisc();
    attention.read_cd = false;
    attention.select_density_82 = true;
    attention.read10_audio = true;
    attention.ua_after_mode_select = true;
    imageAndCheck(attention);
    CHECK_EQ(g_cd.audio_method, CD_READ_10_D82);

    // A drive that cannot read audio at all: an audio disc is skipped, and the
    // drive is not left with the 2352 byte blocks that the probe tried.
    FakeDrive deaf = shortAudioDisc();
    deaf.read_cd = false;
    deaf.select_2352 = true;
    CHECK_EQ(probe(deaf), INITIATOR_CD_IMAGE_SKIP);
    CHECK_EQ(deaf.blocklen, 2048);

    // An unreadable sector where the probe reads does not make the drive look
    // like it cannot read audio: the audio tracks are still imaged.
    FakeDrive scratched = shortMixedDisc();
    scratched.damage(1000 + 16, 1);
    CHECK_EQ(imageAndCheck(scratched, 1).tracks, 3);
    CHECK_EQ(g_cd.audio_method, CD_READ_READCD);

    // On a mixed mode disc the audio tracks are left out and the data track is imaged
    FakeDrive data_only = shortMixedDisc();
    data_only.read_cd = false;
    ImageStats stats = imageAndCheck(data_only);
    CHECK_EQ(stats.tracks, 1);
    CHECK_EQ(stats.stored, 1000);
    CHECK_EQ(g_cd.data_method, CD_READ_10_2048);
}

static void testDataMethods()
{
    // READ CD gives raw sectors, mode 1 and mode 2
    FakeDrive mode1 = shortMixedDisc();
    imageAndCheck(mode1);
    CHECK_EQ(g_cd.data_method, CD_READ_READCD);
    CHECK_TEXT(parseCue(g_sd.files[CUE_NAME]).tracks[0].mode, "MODE1/2352");

    FakeDrive mode2 = shortMixedDisc();
    mode2.tracks[0].mode = 2;
    imageAndCheck(mode2);
    CHECK_TEXT(parseCue(g_sd.files[CUE_NAME]).tracks[0].mode, "MODE2/2352");

    // The mode is known even if the first sector of the track cannot be read
    FakeDrive mode2_bad_start = shortMixedDisc();
    mode2_bad_start.tracks[0].mode = 2;
    mode2_bad_start.damage(0, 1);
    imageAndCheck(mode2_bad_start, 1);
    CHECK_TEXT(parseCue(g_sd.files[CUE_NAME]).tracks[0].mode, "MODE2/2352");

    // An unreadable sector where the probe reads does not stop raw sectors
    // from being used, or the data track from being imaged at all
    FakeDrive scratched = shortMixedDisc();
    scratched.damage(16, 1);
    CHECK_EQ(imageAndCheck(scratched, 1).tracks, 3);
    CHECK_EQ(g_cd.data_method, CD_READ_READCD);

    // READ CD that reads audio but not data: READ(10) with 2048 byte blocks
    FakeDrive audio_only = shortMixedDisc();
    audio_only.read_cd_data = false;
    imageAndCheck(audio_only);
    CHECK_EQ(g_cd.data_method, CD_READ_10_2048);
    CHECK_TEXT(parseCue(g_sd.files[CUE_NAME]).tracks[0].mode, "MODE1/2048");
    CHECK_EQ(g_sd.files[BIN_NAME].size(), 1000 * 2048 + 1400 * 2352);

    // READ CD that returns something else than raw sectors is not used for data
    FakeDrive no_sync = shortMixedDisc();
    no_sync.read_cd_data_sync = false;
    CHECK_EQ(probe(no_sync), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(g_cd.data_method, CD_READ_10_2048);

    // A drive without MODE SELECT that uses 2048 byte blocks reads data with READ(10)
    FakeDrive no_mode_select = shortMixedDisc();
    no_mode_select.read_cd_data = false;
    no_mode_select.mode_select_ok = false;
    imageAndCheck(no_mode_select);
    CHECK_EQ(g_cd.data_method, CD_READ_10_2048);

    // Data that cannot be read is left out, the audio tracks keep their positions
    FakeDrive no_data = shortMixedDisc();
    no_data.read_cd_data = false;
    no_data.read10_data = false;
    ImageStats stats = imageAndCheck(no_data);
    CHECK_EQ(stats.tracks, 2);
    CHECK_EQ(stats.stored, 1400);
    Cue cue = parseCue(g_sd.files[CUE_NAME]);
    CHECK_EQ(cue.tracks[0].number, 2);
    CHECK_EQ(cue.tracks[0].pregap, 1000);

    // Nothing on the disc can be read
    FakeDrive nothing = shortMixedDisc();
    nothing.read_cd = false;
    nothing.read10_data = false;
    CHECK_EQ(probe(nothing), INITIATOR_CD_IMAGE_SKIP);
}

static void testMixedSectorSizes()
{
    // A Toshiba drive without READ CD: data with 2048 byte blocks, audio with
    // 2352 byte blocks after density code 0x82. The block size is changed
    // between the tracks and set back at the end.
    FakeDrive drive = shortMixedDisc();
    drive.read_cd = false;
    drive.select_density_82 = true;
    drive.read10_audio = true;
    Imaging imaging = imageDisc(drive);
    CHECK_EQ(imaging.result, INITIATOR_CD_DONE);
    CHECK_EQ(imaging.total_sectors, 2400);
    CHECK_EQ(imaging.total_bytes, 1000 * 2048 + 1400 * 2352);
    CHECK_EQ(checkImage(drive).tracks, 3);
    CHECK(drive.blocklen == 2048 && drive.density == 0);

    // MODE SELECT is sent only when the block size has to change: once in each
    // of the two probes, once before the audio tracks and once at the end
    CHECK_EQ(drive.mode_selects, 4);

    // INDEX 01 counts the sectors stored before the track, whatever their size
    CHECK_TEXT(g_sd.files[CUE_NAME],
        "FILE \"CD3-imaged.bin\" BINARY\r\n"
        "  TRACK 01 MODE1/2048\r\n"
        "    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n"
        "    INDEX 01 00:13:25\r\n"
        "  TRACK 03 AUDIO\r\n"
        "    INDEX 01 00:21:25\r\n");
}

/*************************************
 * Multisession discs                *
 *************************************/

static void testSessions()
{
    // CD-Extra: the gap before the second session is known from the session
    // information and is not read at all.
    FakeDrive extra = cdExtraDisc();
    CHECK_EQ(probe(extra), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(g_cd.tracks[1].end, 4600);
    CHECK_EQ(scsiInitiatorCDTotalSectors(), 4600 + 1000);

    ImageStats stats = imageAndCheck(extra);
    CHECK_EQ(extra.failedReads(), 0);
    CHECK_EQ(stats.stored, 4600 + 1000);
    CHECK_EQ(g_cd.skipped_sectors, 0);
    CHECK_TEXT(g_sd.files[CUE_NAME],
        "FILE \"CD3-imaged.bin\" BINARY\r\n"
        "  TRACK 01 AUDIO\r\n"
        "    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n"
        "    INDEX 01 00:26:50\r\n"
        "  TRACK 03 MODE2/2352\r\n"
        "    PREGAP 02:32:00\r\n"
        "    INDEX 01 01:01:25\r\n");
    std::string known_gap_cue = g_sd.files[CUE_NAME];

    // A drive without session information finds the same gap by its read
    // errors, and writes the same image.
    FakeDrive no_info = cdExtraDisc();
    no_info.session_info_ok = false;
    stats = imageAndCheck(no_info);
    CHECK_EQ(stats.stored, 4600 + 1000);
    CHECK_EQ(g_cd.skipped_sectors, 11400);
    CHECK_TEXT(g_sd.files[CUE_NAME], known_gap_cue);

    // Three sessions: the gap before the last session is 6900 sectors and is
    // known, the gap before the second session is found by its read errors.
    FakeDrive three;
    three.tracks = {{1, 0x00, 0}, {2, 0x04, 12000}, {3, 0x04, 20000}};
    three.leadout = 20500;
    three.sessions = 3;
    three.first_track_last_session = 3;
    three.damage(12000 - 11400, 11400);
    three.damage(20000 - 6900, 6900);
    CHECK_EQ(probe(three), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(g_cd.tracks[0].end, 12000);
    CHECK_EQ(g_cd.tracks[1].end, 20000 - 6900);
    stats = imageAndCheck(three);
    CHECK_EQ(stats.stored, 600 + 1100 + 500);
    Cue cue = parseCue(g_sd.files[CUE_NAME]);
    CHECK_EQ(cue.tracks[1].pregap, 11400);
    CHECK_EQ(cue.tracks[2].pregap, 6900);

    // A track that is not longer than the gap is left as it is
    FakeDrive tiny = cdExtraDisc();
    tiny.tracks = {{1, 0x00, 0}, {2, 0x04, 11400, 2}};
    tiny.leadout = 12000;
    tiny.first_track_last_session = 2;
    tiny.unreadable.clear();
    CHECK_EQ(probe(tiny), INITIATOR_CD_IMAGE_BINCUE);
    CHECK_EQ(g_cd.tracks[0].end, 11400);
}

/*************************************
 * Read errors                       *
 *************************************/

static void testRetries()
{
    // A read that fails once is repeated, nothing is lost
    FakeDrive once = shortAudioDisc();
    once.flaky[100] = 1;
    imageAndCheck(once);
    CHECK_EQ(once.failedReads(), 1);

    // After two failures the sectors of the failed read are read one by one,
    // and then reading goes on with full reads. Sector 100 is in the read of
    // 27 sectors that starts at sector 81.
    FakeDrive twice = shortAudioDisc();
    twice.flaky[100] = 2;
    imageAndCheck(twice);
    CHECK_EQ(twice.failedReads(), 2);
    CHECK_EQ(g_ui_retries, 2);
    int single = 0;
    for (const FakeRead &r : twice.reads)
    {
        if (r.count == 1)
        {
            CHECK(r.sector >= 81 && r.sector < 108);
            single++;
        }
    }
    CHECK_EQ(single, 27);
    CHECK_EQ(twice.reads.size(), 2 + 27 + 14);

    // A sector that reads on the last retry is not lost
    FakeDrive last_try = shortAudioDisc();
    last_try.flaky[100] = 5;
    imageAndCheck(last_try);

    // A sector that never reads is filled with zeros and counted. It gets the
    // configured number of retries, and the sectors around it are not lost.
    FakeDrive bad = shortAudioDisc();
    bad.damage(100, 1);
    ImageStats stats = imageAndCheck(bad, 1);
    CHECK_EQ(stats.stored, 400);
    int attempts = 0;
    for (const FakeRead &r : bad.reads)
    {
        if (r.sector == 100 && r.count == 1) attempts++;
    }
    CHECK_EQ(attempts, 1 + 5);

    // Several unreadable sectors in different places
    FakeDrive scattered = shortAudioDisc();
    scattered.damage(0, 1);
    scattered.damage(26, 2);
    scattered.damage(399, 1);
    imageAndCheck(scattered, 4);

    // A long unreadable area in the middle of a track stays in the image as zeros
    FakeDrive scratch = shortAudioDisc();
    scratch.damage(100, 40);
    stats = imageAndCheck(scratch, 40);
    CHECK_EQ(stats.stored, 400);

    // With one retry or none, still only the unreadable sector is lost: a
    // failed read of several sectors does not tell which of them is bad.
    for (uint8_t max_retry = 0; max_retry <= 2; max_retry++)
    {
        FakeDrive few = shortAudioDisc();
        few.damage(100, 1);
        imageAndCheck(few, 1, max_retry);

        FakeDrive few_data = shortMixedDisc();
        few_data.damage(500, 1);
        imageAndCheck(few_data, 1, max_retry);
    }

    // Data that the drive returns with RECOVERED ERROR is used
    FakeDrive recovered = shortAudioDisc();
    recovered.recovered[100] = true;
    imageAndCheck(recovered);

    // A UNIT ATTENTION in the middle of imaging does not count as a read error
    FakeDrive attention = shortAudioDisc();
    attention.attention_at = 100;
    imageAndCheck(attention);
    CHECK_EQ(attention.failedReads(), 0);
}

static void testUnreadableTrackEnd()
{
    // The pregap of the first audio track cannot be read as part of the data
    // track. It is left out of the .bin file and becomes PREGAP in the cue
    // sheet, so that the audio tracks keep their positions. Nothing is counted
    // as a bad sector.
    FakeDrive mixed = shortMixedDiscWithPregap();
    ImageStats stats = imageAndCheck(mixed);
    CHECK_EQ(stats.stored, 2400 - 150);
    CHECK_EQ(g_cd.skipped_sectors, 150);
    CHECK_EQ(g_sd.files[BIN_NAME].size(), (2400 - 150) * 2352);
    CHECK_TEXT(g_sd.files[CUE_NAME],
        "FILE \"CD3-imaged.bin\" BINARY\r\n"
        "  TRACK 01 MODE1/2352\r\n"
        "    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n"
        "    PREGAP 00:02:00\r\n"
        "    INDEX 01 00:11:25\r\n"
        "  TRACK 03 AUDIO\r\n"
        "    INDEX 01 00:19:25\r\n");

    // A disc with more tracks after the PREGAP
    FakeDrive game = gameDisc();
    stats = imageAndCheck(game);
    CHECK_EQ(stats.tracks, 5);
    CHECK_EQ(stats.stored, 3300 - 150);

    // The gap is found the same way with fewer retries or none
    for (uint8_t max_retry = 0; max_retry <= 2; max_retry++)
    {
        FakeDrive few_retries = gameDisc();
        stats = imageAndCheck(few_retries, 0, max_retry);
        CHECK_EQ(stats.stored, 3300 - 150);
    }

    // A scratch near the end of the data track is damage, the pregap behind
    // it is a gap. The readable sectors between the two are not lost.
    FakeDrive scratch_and_gap = shortMixedDiscWithPregap();
    scratch_and_gap.damage(600, 20);
    stats = imageAndCheck(scratch_and_gap, 20);
    CHECK_EQ(stats.stored, 2400 - 150);
    CHECK_EQ(parseCue(g_sd.files[CUE_NAME]).tracks[1].pregap, 150);

    // The same with a drive that reads data with 2048 byte blocks
    FakeDrive mixed_2048 = shortMixedDiscWithPregap();
    mixed_2048.read_cd = false;
    mixed_2048.select_density_82 = true;
    mixed_2048.read10_audio = true;
    stats = imageAndCheck(mixed_2048);
    CHECK_EQ(stats.stored, 2400 - 150);
    CHECK_EQ(g_sd.files[BIN_NAME].size(), 850 * 2048 + 1400 * 2352);

    // A pregap after every track
    FakeDrive gaps = shortMixedDisc();
    gaps.damage(850, 150);
    gaps.damage(1450, 150);
    stats = imageAndCheck(gaps);
    CHECK_EQ(stats.stored, 2400 - 300);
    Cue cue = parseCue(g_sd.files[CUE_NAME]);
    CHECK_EQ(cue.tracks[1].pregap, 150);
    CHECK_EQ(cue.tracks[2].pregap, 150);

    // Fewer unreadable sectors at the end of a track than it takes to check
    // for a gap are filled with zeros and counted
    FakeDrive few = shortMixedDisc();
    few.damage(990, 10);
    stats = imageAndCheck(few, 10);
    CHECK_EQ(stats.stored, 2400);

    // An unreadable area near the end of a track is not a gap when the end
    // of the track can be read
    FakeDrive near_end = shortMixedDisc();
    near_end.damage(900, 50);
    stats = imageAndCheck(near_end, 50);
    CHECK_EQ(stats.stored, 2400);

    // The last track has no next track that could take the gap as its PREGAP
    FakeDrive last = shortMixedDisc();
    last.damage(2300, 100);
    stats = imageAndCheck(last, 100);
    CHECK_EQ(stats.stored, 2400);

    // An unreadable area that is too long for a gap is damage
    FakeDrive too_long;
    too_long.tracks = {{1, 0x04, 0}, {2, 0x00, 12000}};
    too_long.leadout = 12300;
    too_long.damage(400, 11600);
    stats = imageAndCheck(too_long, 11600);
    CHECK_EQ(stats.stored, 12300);

    // A whole track that cannot be read is left out, the next track gets its
    // length as PREGAP
    FakeDrive whole = gameDisc();
    whole.unreadable.clear();
    whole.damage(1600, 400);
    stats = imageAndCheck(whole);
    CHECK_EQ(stats.tracks, 4);
    cue = parseCue(g_sd.files[CUE_NAME]);
    CHECK_EQ(cue.tracks[2].number, 4);
    CHECK_EQ(cue.tracks[2].pregap, 400);

    // If the zeros cannot be removed from the .bin file they stay in the image
    FakeDrive stuck = shortMixedDiscWithPregap();
    g_sd.fail_truncate = true;
    stats = imageAndCheck(stuck, 150);
    g_sd.fail_truncate = false;
    CHECK_EQ(stats.stored, 2400);
}

/*************************************
 * Imaging that stops early          *
 *************************************/

static void testFailures()
{
    // The drive stops responding in the second track. Imaging stops, and the
    // cue sheet describes what is in the .bin file: all of the first track
    // and the start of the second.
    FakeDrive drive = shortMixedDisc();
    drive.dies_at = 1300;
    Imaging imaging = imageDisc(drive);
    CHECK_EQ(imaging.result, INITIATOR_CD_FAILED);
    ImageStats stats = checkImage(drive);
    CHECK_EQ(stats.tracks, 2);
    CHECK(stats.stored >= 1000 + 270 && stats.stored <= 1300);

    // The drive stops responding before anything of the second track is read
    FakeDrive early = shortMixedDisc();
    early.dies_at = 1000;
    imaging = imageDisc(early);
    CHECK_EQ(imaging.result, INITIATOR_CD_FAILED);
    stats = checkImage(early);
    CHECK_EQ(stats.tracks, 1);
    CHECK_EQ(stats.stored, 1000);

    // The disc is ejected while the second track is read, and every command
    // fails with NOT READY from then on. Imaging stops after TEST UNIT READY
    // has been tried twice. The rest of the disc is not filled with zeros.
    FakeDrive ejected = shortMixedDisc();
    ejected.ejected_at = 1300;
    imaging = imageDisc(ejected);
    CHECK_EQ(imaging.result, INITIATOR_CD_FAILED);
    CHECK_EQ(imaging.bad_sectors, 0);
    CHECK_EQ(ejected.commands_without_disc, 2);
    stats = checkImage(ejected);
    CHECK_EQ(stats.tracks, 2);
    CHECK(stats.stored >= 1000 + 270 && stats.stored <= 1300);

    // A drive that reports NOT READY for a sector it cannot read still has
    // the disc, and TEST UNIT READY shows that. The sector is filled with
    // zeros and imaging goes on to the end of the disc.
    FakeDrive not_ready = shortAudioDisc();
    not_ready.not_ready_for_damage = true;
    not_ready.damage(100, 1);
    imageAndCheck(not_ready, 1);

    // The SD card is full
    FakeDrive full = shortMixedDisc();
    g_sd.bin_capacity = 1200 * 2352;
    imaging = imageDisc(full);
    g_sd.bin_capacity = UINT64_MAX;
    CHECK_EQ(imaging.result, INITIATOR_CD_FAILED);
    stats = checkImage(full);
    CHECK_EQ(stats.tracks, 2);
    CHECK(stats.stored <= 1200);

    // The SD card is full while zeros are written for an unreadable sector
    FakeDrive full_bad = shortAudioDisc();
    full_bad.damage(100, 1);
    g_sd.bin_capacity = 100 * 2352;
    imaging = imageDisc(full_bad);
    g_sd.bin_capacity = UINT64_MAX;
    CHECK_EQ(imaging.result, INITIATOR_CD_FAILED);
    CHECK_EQ(checkImage(full_bad).stored, 100);

    // The cue sheet cannot be written: imaging still ends
    FakeDrive no_cue = shortMixedDisc();
    g_sd.fail_cue_open = true;
    imaging = imageDisc(no_cue);
    g_sd.fail_cue_open = false;
    CHECK_EQ(imaging.result, INITIATOR_CD_DONE);
    CHECK_EQ(g_sd.files.count(CUE_NAME), 0);
    CHECK_EQ(g_sd.files[BIN_NAME].size(), 2400 * 2352);
}

/*************************************
 * Cue sheet                         *
 *************************************/

static void testCueSheet()
{
    // The flags of audio tracks: pre-emphasis, copy permitted, four channels
    FakeDrive flags;
    flags.tracks = {{1, 0x00, 0}, {2, 0x01, 300}, {3, 0x02, 600}, {4, 0x0B, 900}};
    flags.leadout = 1200;
    imageAndCheck(flags);
    CHECK_TEXT(g_sd.files[CUE_NAME],
        "FILE \"CD3-imaged.bin\" BINARY\r\n"
        "  TRACK 01 AUDIO\r\n"
        "    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n"
        "    FLAGS PRE\r\n"
        "    INDEX 01 00:04:00\r\n"
        "  TRACK 03 AUDIO\r\n"
        "    FLAGS DCP\r\n"
        "    INDEX 01 00:08:00\r\n"
        "  TRACK 04 AUDIO\r\n"
        "    FLAGS DCP 4CH PRE\r\n"
        "    INDEX 01 00:12:00\r\n");

    // Data tracks have no FLAGS line, whatever their control bits are
    FakeDrive data_flags = shortMixedDisc();
    data_flags.tracks[0].control = 0x06;
    imageAndCheck(data_flags);
    CHECK_TEXT(parseCue(g_sd.files[CUE_NAME]).tracks[0].flags, "");

    // A first track that does not start at the beginning of the disc
    FakeDrive late = shortAudioDisc();
    late.tracks[0].start = 5000;
    late.leadout = 5400;
    imageAndCheck(late);
    CHECK_TEXT(g_sd.files[CUE_NAME],
        "FILE \"CD3-imaged.bin\" BINARY\r\n"
        "  TRACK 01 AUDIO\r\n"
        "    PREGAP 01:06:50\r\n"
        "    INDEX 01 00:00:00\r\n");

    // Times of more than an hour: 70 minutes of audio that the drive cannot
    // read, followed by a data track
    FakeDrive hour;
    hour.tracks = {{1, 0x00, 0}, {2, 0x04, 70 * 60 * 75}};
    hour.leadout = 70 * 60 * 75 + 500;
    hour.read_cd = false;
    imageAndCheck(hour);
    CHECK_TEXT(g_sd.files[CUE_NAME],
        "FILE \"CD3-imaged.bin\" BINARY\r\n"
        "  TRACK 02 MODE1/2048\r\n"
        "    PREGAP 70:00:00\r\n"
        "    INDEX 01 00:00:00\r\n");

    // The cue sheet is named after the .bin file and refers to it
    FakeDrive named = shortAudioDisc();
    Imaging imaging = imageDisc(named, 5, -1, "TOSHIBA ", "CD3-imaged-001.bin");
    CHECK_EQ(imaging.result, INITIATOR_CD_DONE);
    CHECK_EQ(g_sd.files.count("CD3-imaged-001.cue"), 1);
    CHECK(g_sd.files["CD3-imaged-001.cue"].rfind("FILE \"CD3-imaged-001.bin\" BINARY\r\n", 0) == 0);
}

#define RUN(test) do { g_test = #test; test(); } while (0)

int main()
{
    RUN(test2048ByteDrive);
    RUN(test512ByteDrive);
    RUN(testBlockSizeCannotBeChanged);
    RUN(testTableOfContents);
    RUN(testAudioMethods);
    RUN(testDataMethods);
    RUN(testMixedSectorSizes);
    RUN(testSessions);
    RUN(testRetries);
    RUN(testUnreadableTrackEnd);
    RUN(testFailures);
    RUN(testCueSheet);

    if (g_failures > 0)
    {
        std::printf("%d checks failed\n", g_failures);
        return 1;
    }
    std::puts("PASS: initiator CD imaging: block size, table of contents, read methods, sessions,"
              " read errors and cue sheet");
    return 0;
}
"""


def extract_region(source, start_marker, end_marker):
    start = source.index(start_marker)
    return source[start:source.rindex(end_marker)]


def line_directive(name):
    """Make the compiler and the failed checks report line numbers of this file."""
    lines = Path(__file__).read_text().splitlines()
    return '#line %d "%s"' % (lines.index(name + ' = r"""') + 1, Path(__file__).name)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--cueparser", metavar="DIR", type=Path,
                        help="also read the cue sheets with CUEParser.cpp from this directory")
    args = parser.parse_args()

    code = (
        line_directive("HARNESS_HEAD")
        + HARNESS_HEAD
        + '\n#line 1 "%s"\n' % SOURCE.name
        + extract_region(SOURCE.read_text(), REGION_START, REGION_END)
        + "\n"
        + line_directive("HARNESS_TAIL")
        + HARNESS_TAIL
    )
    with tempfile.TemporaryDirectory(prefix="initiator-cdrom-") as temp:
        sourcefile = Path(temp) / "test_initiator_cdrom.cpp"
        exe = Path(temp) / "test_initiator_cdrom"
        sourcefile.write_text(code)
        command = [os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(ROOT / "src"),
                   "-Wall", "-Wextra", "-Werror", str(sourcefile), "-o", str(exe)]
        if args.cueparser:
            command += ["-DWITH_CUEPARSER", "-I", str(args.cueparser), str(args.cueparser / "CUEParser.cpp")]
        subprocess.run(command, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
