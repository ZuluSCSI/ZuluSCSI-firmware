ZuluSCSI™ Firmware
=================

ZuluSCSI is a family of hardware devices that emulates Small System Computer Interface storage devices. This repository contains the firmware source code for these devices, as well as precompiled firmware, available via the [releases](https://github.com/ZuluSCSI/ZuluSCSI-firmware/releases) page.


Image files on the SD card
--------------------------
ZuluSCSI stores drive images as files on a FAT32 or exFAT formatted SD card.
Use exFAT if any single image needs to exceed 4 GB — FAT32 cannot represent a file
larger than 4,294,967,295 bytes.

By default the firmware scans the **root directory** of the card. This can be changed,
and additional directories added, in `zuluscsi.ini`:

    [SCSI]
    Dir  = "/"        # directory scanned for images (default: root)
    Dir1 = "/images"  # up to Dir1...Dir9 additional directories

Directories and files whose "hidden" attribute is set are skipped. Files whose read-only attribute is set are exposed as write-protected SCSI devices.

### Image filename format

    <TT><ID>[<LUN>][_<BLOCKSIZE>][ any description ].<ext>
     ^^   ^    ^      ^
     |    |    |      +-- optional, decimal, after the first underscore
     |    |    +--------- optional LUN digit (byte offset 3), can be omitted, only a single logical unit number, LUN 0 is currently supported.
     |    +-------------- SCSI ID character (byte offset 2)
     +------------------- two-character type prefix (case-insensitive)

The type prefix, ID and LUN are read from **fixed byte offsets** in the filename, so
their positions matter. The block size is read from the first `_` found immediately after the SCSI ID or LUN.
The media type can also be set in `zuluscsi.ini`, or directly by the file name or directory prefix.

**Device type file name prefixes**

| Prefix | Device type | Default block size | Notes |
|--------|-------------|--------------------|-------|
| `HD`   | Hard disk (fixed) | 512 | Default when no other prefix matches |
| `CD`   | CD-ROM (optical) | 2048 | |
| `FD`   | Floppy | 512 | |
| `MO`   | Magneto-optical | 512 | |
| `RE`   | Generic removable | 512 | |
| `TP`   | Sequential / tape | 512 | |
| `ZP`   | Iomega Zip 100 | 512 | Image should be exactly 100,663,296 bytes |
| `JZ`   | Iomega Jaz | 512 | Image should be exactly 1,070,617,600 bytes (Jaz 1GB disk) or 2,004,787,200 bytes (3,915,600 sectors, Jaz 2GB disk). The drive model (Jaz 1GB or Jaz 2GB) is chosen by `JazDrive` in zuluscsi.ini or by the size of the first image, and stays until the next reboot. A Jaz 1GB drive does not take 2GB images: they are ignored (message in the log) and the next image is loaded |
| `NE`   | DaynaPORT network | — | Network-capable hardware only |
| `AM`   | Amiga WiFi network | — | Network-capable hardware only |
| `SN`   | PCM audio stream | — | Builds with audio streaming enabled only |

A file whose name does not begin with one of these prefixes is ignored entirely.

**Block size**

Everything after the first  `_` underscore character is parsed as a decimal number. Accepted range is
8 to 65536 bytes; values outside that range are ignored and the default for the device
type is used instead. The block size may also be set per-device in `zuluscsi.ini`,
which takes effect when the filename does not specify one.

**Example file names**

| Example file name  | Result |
|--------------------|------------------------------------------ |
| `HD1.img`          | hard disk, ID 1, 512 byte blocks |
| `HD5.hda`          | hard disk, ID 5 |
| `HDA.hda`          | hard disk, ID 10 |
| `HD20_512.hda`     | hard disk, ID 2, LUN 0, 512 byte blocks |
| `CD3.iso`          | CD-ROM, ID 3, 2048 byte blocks |
| `CD3_512.iso`      | CD-ROM, ID 3, 512 byte blocks |
| `ZP4.img`          | Iomega Zip 100, ID 4 |
| `TP6 - backup.tap` | tape, ID 6, SIMH .tap format |
| `HDn.img`          | hard disk on the SCA-supplied dynamic ID |

### File extensions

For ordinary raw images the extension carries **no meaning** — `.hda`, `.img`, `.bin`,
`.iso`, `.dsk` and so on are all read identically. The device type comes from the
filename prefix, not the extension.

The following file name extensions are treated as special by the firmware:

| Extension | Meaning |
|-----------|---------|
| `.rom` | Program this image into microcontroller flash as a ROM drive |
| `.tap` | SIMH tape format — only honoured on `TP` (sequential) devices |
| `.cue` | Marks a BIN/CUE disc set; see the BIN/CUE section |
| `.cow` | Copy-on-write image (kiosk use); writes are diverted to a `.tmp` overlay |
| `.ori` | Kiosk-mode pristine master; copied over the live image at boot |
| `.vhd` | VHD container — read as a Virtual Hard Disk (V1 only) container |

The following are skipped silently, so documentation and artwork can live alongside images:

    .cue .txt .rtf .md .nfo .pdf .doc .ini .mid .midi .aiff .mp3 .m4a
    .rom_loaded .rom_bkup .ori .tmp

These are skipped with a note in the log, because they are almost always an unextracted
download rather than an image:

    .tar .tgz .gz .bz2 .tbz2 .xz .zst .z .zip .zipx .rar .lzh .lha
    .lzo .lz4 .arj .dmg .hqx .cpt .7z .s7z .wav

Files whose name does not begin with a letter or digit are ignored. This is what keeps
macOS `._` resource forks and similar metadata from being mistaken for images.

### Raw sector-range and partition access

Instead of a regular file, an `IMGn` entry in `zuluscsi.ini` can point directly at a
range of SD card sectors, bypassing the filesystem entirely:

```ini
[SCSI5]
IMG0 = RAW:0x00000000:0xFFFFFFFF # Whole SD card
```

Format is `RAW:first_sector:last_sector`, decimal or hex, with the end sector
automatically clamped to the SD card's actual size.

```ini
[SCSI5]
Partition = 3
```

A `Partition = n` references a raw  partition by number instead of hand-computed
sector ranges, resolved from the SD card's own MBR or GPT partition table.
Consistent with the partition utilities, we count from 1!

> **Note:** MBR supports at most 4 partitions (a hard limit of the MBR format
> itself — logical/extended partitions beyond that are out of scope for
> `Partition`), while GPT supports more — the exact number will depend on how many
> partition-table entries a particular firmware chooses to read on a given Zulu
> model, not on any per-model SD card limit. If you expect to need more than 4
> partitions on a card, plan on GPT-partitioning it rather than MBR.

On boards with an SCA connector, `Partition` also works in the `[SCSIn]` section,
binding the partition to the dynamic SCA-supplied ID.

When creating raw partitions with a GPT-aware tool (e.g. `gdisk`),
consider setting their partition type GUID to
`E5BF00BF-E1B8-4E16-945C-5AB326258BCC` — a preliminary, not yet officially
adopted marker for "this is a ZuluSCSI raw partition." ZuluSCSI's own firmware
does not check this GUID for anything; the sole purpose is to stop *other*
operating systems that read/write the same SD card from recognizing the
partition as an ordinary data volume and interfere with it. Leave the SD card's
FAT32/exFAT boot volume itself as the standard `0700` ("Microsoft basic data")
type. Use e. g. `da` — Non-FS data — for MBR.

Partitions give best performance when they're aligned to the particular SD card's
recommended value. A card's alignment value is output on the Zulu's console at
at reboot time, or when a card is inserted. Use this value with e. g. `gdisk` to
set the desired alignment  by issuing `x` (extra functionality) and `l` (set the
sector alignment value).

If a raw range reaches into the SD card's own file system (the volume that holds the
image files and `zuluscsi.ini`), the host can change that file system. This includes
the whole card, given by `RAW:0:0xFFFFFFFF` or by the raw fallback when no image is
found. ZuluSCSI then does not write `zululog.txt` or the crash log to the card, because
both sides keep their own copy of the directory and allocation data and would overwrite
each other's changes. The messages are still available on the USB serial console. A raw
partition behind that file system, such as `Partition = 2` on a card whose first
partition is the boot volume, has no such restriction.

### Image directories (swappable media)

Instead of a single file, a device can be pointed at a directory of images that are
cycled through with the eject button or the Control Board browser.

A directory in the scan root named with a type prefix and ID is picked up automatically:

    CD0/  RE0/  MO0/  TP0/  FD0/  ZP0/  JZ0/    ... through ID F

and the `n` forms `CDn/`, `REn/`, `MOn/`, `TPn/`, `FDn/`, `ZPn/`, `JZn/` bind to the
dynamic SCA ID.

This can be overridden per device in `zuluscsi.ini`:

    [SCSI0]
    ImgDir = "MyDiscs"

Resolution order is: `[SCSIn] ImgDir` → `[SCSI<ID>] ImgDir` → dynamic `HDn`-style
directory → fixed `HD<ID>`-style directory. Only **one** image directory is used per
SCSI ID; if several would match, the first wins and the rest are logged and ignored.

Images inside the directory are ordered by case-insensitive name, and eject advances to
the next name, wrapping at the end.

Alternatively, images can be listed explicitly. These are cycled in the order given:

    [SCSI1]
    Type = 2
    IMG0 = FirstCD.iso
    IMG1 = SecondCD.iso
    ...          # up to IMG99

Note that the explicit `IMGx` form and the plain prefixed-filename form do not support
the Control Board's browser-type selection or categories; `ImgDir` and the
`HD0`-style directories do.

CD-ROM images in BIN/CUE format
-------------------------------
The `.iso` format for CD images only supports data track.
For audio and mixed mode CDs, two files are needed: `.bin` with data and `.cue` with the list of tracks.

To use a BIN/CUE image with ZuluSCSI, name both files with the same part before the extension.
For example `CD3.bin` and `CD3.cue`.
The cue file contains the original file name, but it doesn't matter for ZuluSCSI.

If the image consists of one `.cue` file and multiple `.bin` files, they need to be placed in a separate subfolder.
For example, create `CD3` folder, then `MyGame` subfolder and put the `.cue` and `.bin` files there.
The `.bin` file names must then match the names specified in the `.cue` file.

Supported track types are `AUDIO`, `MODE1/2048` and `MODE1/2352`.

Creating new image files
------------------------
Alternatively, Empty image files can be created using operating system tools:

* Windows: `fsutil file createnew HD1.img 1073741824` (1 GB)
* Linux: `dd if=/dev/zero of=HD1.img bs=1G count=1 status=progress`
* Mac OS X: `mkfile -n 1g HD1.img`

If you need to use image files larger than 4GB, you _must_ use an exFAT-formatted SD card, as the FAT32 filesystem does not support files larger than 4,294,967,295 bytes (4GB-1 byte).

ZuluSCSI firmware can create image files itself. To do this, create an empty text file with filename beginning with `Create`, such as `Create 1024M HD40.txt`.
The file will be created next time the SD card is inserted, and the status LED will flash rapidly while image file generation is in progress, the status of which can also be monitored in real-time via USB serial console.

For Iomega Jaz disks, `Create 2048M JZ40.txt` creates the image `JZ40.vhd` of a Jaz 2GB disk (2004787200 bytes) and `Create 1024M JZ40.txt` the image of a Jaz 1GB disk (1070617600 bytes). Jaz images are always created as fixed VHD images. The size of a Jaz disk is fixed: a requested size of up to 1536 MB creates a 1GB disk, a larger one a 2GB disk. Every Jaz disk has a serial number, which the Iomega Tools show in "Disk Information". Nothing is ever written into the data area of an image, because the host can use all of it. A Jaz image (fixed VHD) has its own serial number and keeps the protection set with the Iomega Tools (including its password, as plain text) in the reserved area of its VHD footer, which is hidden from the host. Other image types (`.bin`, `.img`) in a `JZn` folder are ignored with a warning in the log, and the next image of the folder is loaded. Do not copy a `.vhd` Jaz image to use it as a second disk: the copy has the same serial number.

For AS/400 `AS400_DiskProfile=` SCSI IDs (see below), a correctly-sized image is created automatically the same way, with no `Create*.txt` file needed — the size comes from the profile's own captured capacity.

AS/400 disk profiles
---------------------
For AS/400 (`System = "AS400_PPC"` or `"AS400_CISC"`), multiple SCSI IDs can each emulate a different real DASD unit by setting `AS400_DiskProfile = "<name>"` in that ID's `[SCSIn]` section, naming a profile from [`as400_disk_definitions.txt`](as400_disk_definitions.txt). Those profiles are built into the firmware; copy the file (or your own version of it) to the SD card root only to add profiles or override built-in ones, since a profile on custom store takes priority over a built-in profile of the same name.

> **Note:** The AS/400 platform extensively uses serial numbers to distinguish between devices. If another device with the same serial number is configured, even on separate SCSI-IDs, the machine recognizes only one of them. Hence the large count of disk profiles, until this issue is fixed.

See [`README-as400.md`](README-as400.md) for more information about AS/400 specific configurations.

Log files and error indications
-------------------------------
Log messages are stored in `zululog.txt`, which is cleared on every boot.
Normally only basic initialization information is stored, but switching the `DBG` DIP switch on will cause every SCSI command to be logged, once the board is power cycled.

The indicator LED will normally report disk access.
It also reports following status conditions:

- 1 fast blink on boot: One or more iImage files loaded successfully
- 3 fast blinks: No images found on SD card
- 5 fast blinks: SD card not detected
- Continuous morse pattern: firmware crashed, morse code indicates crash location

In crashes the firmware will also attempt to save information into `zuluerr.txt`.

Configuration file
------------------
Optional configuration can be stored in `zuluscsi.ini`.
If image file is found but configuration is missing, a default configuration is used.

An annotated example config file is available here: [zuluscsi.ini](zuluscsi.ini).

See [Manual media loading](docs/ManualMediaLoad.md) for the options to stop automatic reinsertion and image switching, and to leave a removable drive empty after eject.

Performance
-----------
Performance information for the various ZuluSCSI hardware models is [documented separately, here](https://github.com/ZuluSCSI/ZuluSCSI-firmware/wiki/Performance)

Hotplugging
-----------
The firmware supports hot-plug removal and reinsertion of SD card.
The status led will blink continuously when card is not present, then blink once when card is reinserted successfully.

It will depend on the host system whether it gets confused by hotplugging.
Any IO requests issued when card is removed will be timeouted.

Releasing unused SD card space (ERASE)
--------------------------------------
An SD card can be told that a range of its sectors no longer holds anything worth keeping, with the SD `ERASE` command (the equivalent of TRIM on an SSD). The card's controller can then recycle that flash instead of preserving it, which helps write speed and card wear when hosts clear or rewrite a lot of data. ZuluSCSI can use this in several ways. This is experimental, and only available on the RP2040 and RP2350 based boards. It has been developed and tested on ZuluSCSI Wide with exFAT cards. Not tested yet: the FAT32 variant of `SdScrubFreeSpace`, other boards, and hosts that enable discard by themselves from the provisioning bit of READ CAPACITY(16) (`UNMAP` itself was tested by sending it explicitly).

**A card is only used this way if it reads erased blocks back as zeros.** Whether it does depends on the card, so ZuluSCSI checks the card's SCR register and then measures it: it erases a few blocks of a temporary file, `ZULUTRIM.TMP` (about 16 MB of free space in the card's file system is needed), and looks at what they read back as. The measurement takes a few seconds, during which the SCSI bus is not serviced. It is made when ZuluSCSI starts (only if `SdTrim` or `SdScrub` below is on) and again after the SD card was exchanged, once the SCSI bus has been quiet for a few seconds. It is never made in the middle of host traffic, because it writes to the card behind the host's back. It is not made at all while a target gives the host direct access to the card's file system (see "Raw sector-range and partition access"), because the host and ZuluSCSI would both change that file system; erase, `SdScrub` and `UNMAP` then stay off. Everything below that needs the result simply stays off until the measurement has succeeded.

Only whole erase units (the card's allocation unit, typically 4 MB) that lie completely inside the range are released. The edges of a range are left as they are or written normally. Disk images that ZuluSCSI does not read directly from the card (for example because they are accessed through the file system instead of as plain sectors) are never erased.

### Console commands
These are in the USB serial console menu:

- `c`: shows how the card handles erase (erase unit, SD status and SCR register values) and runs the measurement described above. It asks for confirmation first, because the SCSI bus is not serviced meanwhile.
- `t`: erases the **entire** SD card, including all image files. It asks for confirmation twice (`y`, then typing `TRIM`). The SCSI bus is not serviced meanwhile.

### Settings
In the `[SCSI]` section of `zuluscsi.ini`:

- `SdTrim = 1`: when a host clears a range with WRITE SAME and a block of zeros, whole erase units inside the range are released with `ERASE` instead of writing the zeros. Default 0.
- `SdScrub = 1`: while the SCSI bus is quiet, read the whole card one erase unit at a time, and release units that are entirely zeros. Hosts see the same data. A pass starts at a random position and wraps around. The scrubber only runs after the bus has been idle for a second, rests three times as long as it worked, and gives up a unit as soon as a host selects ZuluSCSI. The LED double-blinks every two seconds while a pass runs, and the log reports progress every 10%. Default 0.
- `SdScrubFreeSpace = 1`: (with `SdScrub = 1`) `SdScrub` alone only finds units that are entirely zeros, so the data of deleted or truncated files stays on the card and the card treats it as in use. With this setting, erase units that consist only of clusters the card's own file system (exFAT or FAT32, the one holding the image files) does not use are also released, whatever they contain and without reading them, which makes a pass much faster. It is only used if no SCSI ID gives the host direct access to the card (raw mode, partition access, or the whole card exposed when no image file was found), because such a host can allocate space behind ZuluSCSI's back. At start, ZuluSCSI also checks that the free space information on the card agrees with what its file system library reports, and with where the image files are stored; if not, it logs why and does not use it. Default 0.
- `SdScrubPauseHours = 24`: hours to wait after a complete pass before the next one starts (1 to 500).

With `SdScrub = 1`, the SCSI `UNMAP` command is also announced and honoured, for standard fixed disks whose image is read directly from the card (including the raw card that ZuluSCSI exposes when it finds no images). Hosts then see SPC-3 inquiry data, the Block Limits and Logical Block Provisioning pages and the provisioning bit of READ CAPACITY(16). One UNMAP may carry up to 4 ranges of up to 32 MiB each. Whole erase units inside the ranges are released; nothing is promised about the content of released blocks (on a card that passes the measurement they read back as zeros). Disks with custom inquiry data, such as AS/400 profiles, do not announce `UNMAP`.

Because `UNMAP` depends on the measurement (see above), it is only announced once the measurement has succeeded, and it is not announced for a card that does not pass. A host that has already read the disk's properties keeps them until it scans the disk again, so after the card is exchanged for one that does not pass, an `UNMAP` is rejected as an unsupported command.

Some SCSI host adapters, for example Adaptec aic7xxx, only send commands of up to 12 bytes. A host on such an adapter never reads READ CAPACITY(16) and so does not enable discard on its own. `UNMAP` can still be sent explicitly, for example with `sg_unmap`.

Programming & bootloader
------------------------
For ZuluSCSI Blaster and RP2040-based boards, the USB programming uses `.uf2` format file that can be copied to the virtual USB drive that shows up in bootloader mode.

- There is a custom bootloader that loads new firmware from SD card on boot.
- Firmware update takes about 1 second, during which the LED will flash rapidly.
- When successful, the bootloader removes the update file and continues to main firmware.
- On ZuluSCSI Blaster and RP2040 boards, there is a "BOOTLDR" momentary-contact switch, which can be held down at initial power-on, to enable .uf2 firmware to be loaded.


For ZuluSCSI V1.1 and V1.2:

- Alternatively, ZuluSCSI V1.x can be programmed using USB connection in DFU mode by setting DIP switch 4.
- For ZuluSCSI V1.2 boards, there is a "BOOTLDR" momentary-contact switch, which can be held down at initial power-on, to enable DFU mode, needed for firmware recovery mode.
- The necessary programmer utility for Windows can be downloaded from [GD32 website](http://www.gd32mcu.com/en/download?kw=dfu&lan=en). On Linux and MacOS, the standard 'dfu-util' can be used. It can be installed via your package manager under Linux. On MacOS, it is available through MacPorts and Brew as a package.
- For ZuluSCSI V1.x boards, firmware can be flashed with the following command:
- `dfu-util --alt 0 --dfuse-address 0x08000000 --download ZuluSCSIv1_1_XXXXXX.bin`


DIP switches
------------
ZuluSCSI Blaster and RP2040 (Full Size) DIP switch settings are:
- INITIATOR: Enable SCSI initiator mode for imaging SCSI drives
- DEBUG LOG: Enable verbose debug log (saved to `zululog.txt`)
- TERMINATION: Enable SCSI termination
Later (Rev2023a) ZuluSCSI RP2040 and all ZuluSCSI Blaster Full Size boards have a bootloader button instead of a DIP switch.

For ZuluSCSI V1.1, the DIP switch settings are as follows:

- DEBUG: Enable verbose debug log (saved to `zululog.txt`)
- TERM: Enable SCSI termination
- BOOT: Enable built-in USB bootloader, this DIP switch MUST remain off during normal operation.
- SW1: Enables/disables Macintosh/Apple specific mode-pages and device strings, which eases disk initialization when performing fresh installs on legacy Macintosh computers.

For ZuluSCSI V1.2, the DIP switch settings at SW301 are as follows:

- TERM: Enable SCSI termination
- DEBUG: Enable verbose debug logging via USB serial console.
- DIRECT/RAW: when in the factory-default OFF position, the entirety of the SD card is exposed as a single block device, and the device type is defined by the setting of the rotary DIP switch at SW404.
- QUIRKS: Enables/disables Macintosh/Apple specific mode-pages and device strings, which eases disk initialization when performing fresh installs on legacy Macintosh computers.

ZuluSCSI Mini has no DIP switches, so all optional configuration parameters must be defined in zuluscsi.ini

Physical eject button for CDROM
-------------------------------
CD-ROM drives can be configured to eject when a physical button is pressed.
If multiple image files are configured with `IMG0`..`IMG9` config settings, ejection will switch between them.
Two separate buttons are supported and they can eject different drives.

    [SCSI1]
    Type=2 # CDROM drive
    IMG0 = img0.iso
    IMG1 = ...
    EjectButton = 1

On ZuluSCSI V1.0 and V1.1 models, buttons are connected to J303 12-pin expansion header.
Button 1 is connected between `PE5` and `GND`, and button 2 is connected between `PE6` and `GND`.
Pin locations are also shown in [this image](docs/ZuluSCSI_v1_1_buttons.jpg).

On red ZuluSCSI Blaster and RP2040-based ZuluSCSI models, buttons are connected to the I2C pins.

Button 1 is connected between `SDA` and `GND` and button 2 is connected between `SCL` and `GND`.
On full-size models, the pins are available on expansion header J303 ([image](docs/ZuluSCSI_RP2040_buttons.jpg)).
On compact model, pins are available on 4-pin I2C header J305 ([image](docs/ZuluSCSI_RP2040_compact_buttons.jpg)).

SCSI initiator mode
-------------------
The ZuluSCSI Wide and the **full-size** ZuluSCSI Blaster, ZuluSCSI RP2040, and Pico OSHW models support SCSI initiator mode for reading SCSI drives.
When enabled by the DIP switch, the ZuluSCSI will scan for SCSI drives on the bus and copy the data as `HDxx-imaged.hda` to the SD card.

LED indications in initiator mode:

- Short blink once a second: idle, searching for SCSI drives
- Fast blink 4 times per second: copying data. The blink acts as a progress bar: first it is short and becomes longer when data copying progresses.
- Continuous rapid blink: a chunk has been imaged and more remain, remove the SD card (see [Imaging a drive in chunks](#imaging-a-drive-in-chunks))
- Continuous blink at a quarter of that speed: the SD card has been removed after a chunk, insert the next SD card

The firmware retries reads up to 5 times and attempts to skip any sectors that have problems.
Any read errors are logged into `zululog.txt`.

Alternatively, if SD card is not inserted, the SCSI drive will be available to PC through USB connection.
The drive shows up as mass storage device (USB MSC).
Currently this primarily supports SCSI harddrives, but basic read access is supported for CD-ROM and other SCSI devices.

### Imaging a drive in chunks

A drive larger than the SD card can be imaged in several parts (chunks), one SD card per chunk.
Set these in the `[SCSI]` section of `zuluscsi.ini`. Values can be decimal or hex (`0x...`), and the sector settings take priority over the MB settings (1 MB = 1048576 bytes).

| Setting | Meaning |
| --- | --- |
| `InitiatorStartSector` / `InitiatorStartMB` | Where imaging starts. Default 0. |
| `InitiatorMaxSectors` / `InitiatorMaxMB` | Size of each chunk. Default 0 = to the end. |
| `InitiatorEndSector` / `InitiatorEndMB` | Imaging stops before this position, which is not imaged. Default 0 = end of drive. |
| `InitiatorAutoChunk` | Set to 1 to continue automatically from where the previous chunk ended each time an SD card is inserted. Needs `InitiatorMaxSectors` or `InitiatorMaxMB`. |

Each chunk is saved with its block size and first LBA in the name, e.g. `HD00_512-imaged-LBAStart-0008388608.hda`, so the chunks can be joined in LBA order afterwards.

With `InitiatorAutoChunk = 1`, image the first chunk, then swap in the next SD card when the LED and the log say so; the next chunk starts where the previous one ended.
The position is kept only in memory, so do not power off the ZuluSCSI between SD cards.
Without `InitiatorAutoChunk`, the log tells you the `InitiatorStartSector` value to use for the next chunk.

While any chunking setting is set, removing the SD card does not switch to USB mass storage mode; the ZuluSCSI waits for the next SD card instead.
A drive is marked as done only once its last chunk has been imaged.
When a chunk has been imaged and more remain, the LED blinks rapidly, like a media eject, until the SD card is removed, then at a quarter of that speed until the next SD card is inserted.
After the last chunk the LED goes back to the normal idle blink.

On the USB serial console, the scan status line shows `[C]` for a SCSI ID that still has chunks to image.
With `InitiatorAutoChunk`, it blinks between `[*]` and `[C]` while waiting for the SD card to be swapped.

Depending on hardware setup, you may need to mount diode `D205` and jumper `JP201` to supply `TERMPWR` to the SCSI bus.
This is necessary if the drives do not supply their own SCSI terminator power.

ROM drive in microcontroller flash
----------------------------------
The ZuluSCSI Blaster model supports storing up to 15.8 **megabytes** in flash, which can be used as a read-only bootable ROM drive.

All older ZuluSCSI RP2040 models support storing up to 1660kB image as a read-only drive in the flash chip on the PCB itself. This can be used as e.g. a boot floppy that is available even without SD card.

To initialize a ROM drive, name your image file as e.g. `HD0.rom`.
The drive type, SCSI ID and blocksize can be set in the filename the same way as for normal images.
On first boot, the LED will blink rapidly while the image is being loaded into flash memory.
Once loading is complete, the file is renamed to `HD0.rom_loaded` and the data is accessed from flash instead.

The status and maximum size of ROM drive are reported in `zululog.txt`.
To disable a previously programmed ROM drive, create empty file called `HD0.rom`.
If there is a `.bin` file with the same ID as the programmed ROM drive, it overrides the ROM drive.
There can be at most one ROM drive enabled at a time.

The ROM drive can be removed by creating a file without an extension and in all caps called `CLEAR_ROM` in the root directory of the SD card.
On successful removal the `CLEAR_ROM` file will be deleted, the ROM drive will no longer be enumerated on the SCSI bus, and the data zeroed out in flash.

Kiosk mode for museums or demonstration setups
----------------------------------------------
The Kiosk mode is designed for vintage computer museums or other demonstration setups, where machines can be used by visitors but need to be easily restored to a pristine state.

At startup, all files with `.ori` extensions are copied to new volumes. For instance, `HD10_512.hda.ori` would be copied to `HD10_512.hda`.

Restoration takes a significant amount of time, so it should be used with small drives (it takes between 5 and 20 seconds to restore a 40MB hard drive depending on hardware). During the copy, the LED will blink with the pattern ON-OFF-ON-OFF-OFF. Each cycle corresponds to 5MB restored.

Alternatively, you can use the '.cow' extension (short for "Copy-On-Write"). With this option, there will be no copy at startup, but the write speed can suffer a bit, which is typically not an issue in museum setups. The '.cow' feature is not available for the ZuluSCSIv1_1_plus platform due to memory constraints. See [Copy-On-Write documentation](docs/CopyOnWrite.md) for more information and configuration options.

Rebooting the machine will not restore the files - you need to physically power-cycle the ZuluSCSI device.

Zulu Control Board
-------------------
The Zulu Control Board is a small device which plugs into the I2C connector of the ZuluSCSI Blaster (Currently, that is the only supported board)
It features an OLED screen, a rotary encoder, and two push buttons.
This allows you to both control and visualize various aspects of the ZuluSCSI.
Note: There are no error screens. Error must still be inspected in the log files.

The screenshots show each screen on a 128x64 display, followed by the same screen on a 128x32 display (see `ControlBoardDisplaySize`).

On power up a splash screen will display the current firmware version:

![Splash on 128x64](screenshots/control_board/splash-128x64.png) ![Splash on 128x32](screenshots/control_board/splash-128x32.png)

Then, depending on whether the initiator switch is on or off, it will go into either normal mode or initiator mode.

Start Up
---------
There are various settings which can cause the ZuluSCSI to do tasks during startup. These are all long running and have dedicated progress screens.

If there is .rom image on the SD, then the image will be copied into ROM, this is what the progress screen will look like:

![ROM Copy](https://github.com/user-attachments/assets/aba70c61-24f7-4f89-a631-846f25ac0c7f)

If there is a special create file on the SD, then an image will be created, this is what the progress screen will look like:

![Create image on 128x64](screenshots/control_board/create-image-128x64.png) ![Create image on 128x32](screenshots/control_board/create-image-128x32.png)

If there are images with the .ori extension for Kiosk mode, then they will be copied, this is what the progress screen will look like:

![Kiosk on 128x64](screenshots/control_board/kiosk-128x64.png) ![Kiosk on 128x32](screenshots/control_board/kiosk-128x32.png)

All these screen share common elements (from top to bottom)
- Title showing the operation, for Kiosk mode it shows how many files are to be copied
- The progress bar with % complete
- The filename being copied
- The rate of copy and the elapsed time
- The remaining bytes and remaining time

Once these have finished, the normal boot sequence will resume

Normal Mode
-----------
Assuming the initiator switch is off, then the splash screen will display the mode:

![SplashNormal](https://github.com/user-attachments/assets/90b22cfe-5f58-4377-80ba-a0667d50badf)

and assuming caching is turned on, for a few seconds, the caching building screen will appear

![Build Cache](https://github.com/user-attachments/assets/494e6e3b-dc4d-4628-b167-fbb48e2b5e3f)

Once that is complete, the main screen will be displayed

Main Screen
----------

![SCSI Map on 128x64](screenshots/control_board/scsi-map-128x64.png) ![SCSI Map on 128x32](screenshots/control_board/scsi-map-128x32.png)

This screen, the SCSI Map, displays an overview of the SCSI devices. The control board UI follows the same layout and navigation as the ZuluControl board.

Top right will show an SD card icon. (if the card is removed, the icon will have a little cross in it)

Only the active devices are listed, in order, so there are no gaps for unused SCSI IDs. The title shows the page, e.g. `SCSI Map (1/2)` when there are more than 8 active devices, which a wide (16 ID) board can have. On a 128x32 display there is no title: in the column under the SD card an arrow points right when there are devices after the first 8, and left once the selection has moved on to them.

![SCSI Map on a wide board on 128x64](screenshots/control_board/scsi-map-wide-128x64.png) ![SCSI Map on a wide board on 128x32](screenshots/control_board/scsi-map-wide-128x32.png)

An inverted `D` under the SD card (beside it on a 128x64 display) shows debug logging is on.

Each item displays:
- The SCSI ID
- The device type as an icon, with the eject symbol next to it when the media is ejected (on a 128x32 display the eject symbol takes the place of the icon)
- If the image is stored in the ZuluSCSI's ROM, then chip icon is displayed, an `R` is displayed for a raw device

Turning the `rotary wheel` will select a device (a little arrow will be visible next to it)

Clicking `user` goes straight to the browser for the selected device. If a device is not browsable, the following pop up will be displayed:

![Browsing not supported on 128x64](screenshots/control_board/browse-not-supported-128x64.png) ![Browsing not supported on 128x32](screenshots/control_board/browse-not-supported-128x32.png)

Clicking `eject` asks before ejecting a removable device: an `Eject?` menu with `Eject` and `Cancel`, or when the media is already ejected an `Insert?` menu with `Insert` and `Cancel`. Pressing `eject` a second time ejects, or inserts. A long click on `eject` ejects without asking.

![Eject? on 128x64](screenshots/control_board/eject-menu-128x64.png) ![Eject? on 128x32](screenshots/control_board/eject-menu-128x32.png)

![Insert? on 128x64](screenshots/control_board/insert-menu-128x64.png) ![Insert? on 128x32](screenshots/control_board/insert-menu-128x32.png)

At startup the control board shows the Device screen for the first removable device (CD-ROM, MO, floppy, Zip, Jaz, removable or tape), or the SCSI Map when there are none. When the SD card is removed or inserted, a message is displayed and then it goes back to that screen.

Menus
-----
Menus open on top of the screen: turning the `rotary dial` moves the arrow, clicking the `rotary button` selects the item, and `user` closes the menu. `eject` also closes a menu, except the `Eject?` and `Insert?` menus where it selects `Eject` or `Insert`.

![Menu on 128x64](screenshots/control_board/menu-128x64.png) ![Menu on 128x32](screenshots/control_board/menu-128x32.png)

When a menu has more items than fit, its box has no line along the bottom, and its title scrolls off the top with the items, taking the line along the top with it to make room for another item. Once the last items are reached the line along the bottom comes back, with the last three items on a 128x32 display. The title comes back when the first item is selected. An up arrow on the right of the top line shows there is more above, and a down arrow on the right of the bottom line shows there are more items below. The settings screen scrolls the same way.

![Menu scrolled down on 128x64](screenshots/control_board/menu-scrolled-128x64.png) ![Menu scrolled down on 128x32](screenshots/control_board/menu-scrolled-128x32.png)

![Menu at its last items on 128x64](screenshots/control_board/menu-end-128x64.png) ![Menu at its last items on 128x32](screenshots/control_board/menu-end-128x32.png)

A long click on the `rotary button` re-initializes the display on any screen, in case it gets garbled.


Device Screen
-----------
Clicking the `rotary button` will display info about the selected device:

![Device screen on 128x64](screenshots/control_board/device-128x64.png) ![Device screen on 128x32](screenshots/control_board/device-128x32.png)

The following is on the screen:
- On a 128x64 display, the title `Device n - type` with the SCSI ID and a short device type (`HDD`, `CD`, `FDD`, `MO`, `ZIP`, `JAZ`, `REM`, `TAPE`, `WiFi`, `AmigaWiFi` or `AUDIO`), and the ROM drive and raw icons
- The file name in double size text, and again in normal size text on the next line, which has room for more of it. Both lines start at the same character. If the name is too long for the double size line, both lines move along together a character at a time and the name comes round in a loop, with a gap between its end and its start. On a 128x32 display the double size line has the device's SCSI ID and icon in the gap.
- `[Ejected]` when the media is ejected, `BinCue` for a bin/cue image
- An inverted `DBG` at the start of the normal size line of the name when debug logging is on
- An action bar along the bottom: `Browse`, `Ejt` to eject (or `Ins` to insert when ejected), `Info`, `Map`, and last a menu icon (three lines) that opens the menu, the same as `user`. Only the actions the device supports are shown.

A long name coming round in its loop:

![Image name looping round on 128x64](screenshots/control_board/device-name-loop-128x64.png) ![Image name looping round on 128x32](screenshots/control_board/device-name-loop-128x32.png)

With the media ejected:

![Ejected on 128x64](screenshots/control_board/device-ejected-128x64.png) ![Ejected on 128x32](screenshots/control_board/device-ejected-128x32.png)

Turning the `rotary dial` moves the selection (shown inverted) along the action bar and clicking the `rotary button` does the action. `Map` returns to the SCSI Map and `Info` opens the info pages. A name that is too long also moves one character for each click of the dial, in the direction it is turned, and doesn't move on its own again until a second after the dial stops.

Clicking `user` opens the menu: `Browse`, `Map`, `Info`, `Close`, `Screensaver` (starts the screen saver now) and `Settings`.

Clicking `eject` asks before ejecting, or inserting when the media is ejected, the same as on the SCSI Map.

`Info` on the action bar or in the menu shows pages with the folder of the image, its size and the device type, the inquiry data (vendor, product, revision, serial and quirks), the geometry and image style, and for bin/cue images the cue file, number of tracks and sizes. Turning the `rotary dial` moves between these pages, any button returns to the Device screen. The first page has `Page 1/n` along the bottom between a left and a right arrow, with the SCSI ID and device icon on the right. The other pages show `p/n` on the right of the third line (the fourth below the title on a 128x64 display), between an up and a down arrow.

![Info page 1 on 128x64](screenshots/control_board/info-page-1-128x64.png) ![Info page 1 on 128x32](screenshots/control_board/info-page-1-128x32.png)

![Info page 2 on 128x64](screenshots/control_board/info-page-2-128x64.png) ![Info page 2 on 128x32](screenshots/control_board/info-page-2-128x32.png)

![Info page 3 on 128x64](screenshots/control_board/info-page-3-128x64.png) ![Info page 3 on 128x32](screenshots/control_board/info-page-3-128x32.png)

![Info page 4, bin/cue on 128x64](screenshots/control_board/info-page-4-128x64.png) ![Info page 4, bin/cue on 128x32](screenshots/control_board/info-page-4-128x32.png)

Browse Type
-----------
Depending on the way images are set up for browsing, some styles can have different browse modes.
If images are set up in config, either as:
- An ImgDir path is specified
- Use the standard folder naming of Device Type / SCSI ID. e.g.  CD0 for cd images for SCSI ID 0

Then the browsing type can be selected from `Browse Type` in the browse menu (click `user` in a browser). It is only offered when the device has folders or categories.

![Browse Type on 128x64](screenshots/control_board/browse-type-128x64.png) ![Browse Type on 128x32](screenshots/control_board/browse-type-128x32.png)

Other image browsing modes, i.e. `IMGx` and naming file with the Device Type / SCSI ID prefix e.g. CD0 cannot use browse types or categories

`Folders` is the Folder-based Browser, which displays files and folders just like the structure on the SD card

`Flat` is the Flat Browser, which flattens all files into a single list, removing the need to go into and out of folders

The remaining options are also Flat browser-based, but perform filtering based on the category (see category section). The number of images is shown after each option.

NOTE: The selected browse type is remembered for each SCSI ID. So, going to the browsing screen directly from the SCSI Map will use the last selected browser type

Folder-based Browser
--------------------
![Folder browser on 128x64](screenshots/control_board/folder-browser-128x64.png) ![Folder browser on 128x32](screenshots/control_board/folder-browser-128x32.png)

The following is on the screen:
- The type of the image is displayed as an icon, and the SCSI ID is in the top right.
- The scroll step after the title when it is more than 1, e.g. `Browse x10`
- The file/folder name (it scrolls if it's too long for the display)
- the folder name (it scrolls if it's too long for the display)
- The filesize of the image, or `Dir` for a folder
- Which item number and total it is in this folder

Turning the `rotary dial` will select files and folders, the last item in the list for nested folders is a folder called ".." which, if selected, goes back a folder.
Where the list wraps around there is a `Back to Device Screen` entry, which also shows how many there are, and along the bottom the number of the last one after a left arrow and the number of the first, 1, before a right arrow. With a scroll step of 10 or 50, the dial stops on that entry rather than skipping past it, and from that entry turning left always goes to the last one and turning right to the first. Opening the browser never starts on this entry, it starts on the first image instead.

![Back to Device Screen on 128x64](screenshots/control_board/back-to-device-128x64.png) ![Back to Device Screen on 128x32](screenshots/control_board/back-to-device-128x32.png)

Clicking the `rotary button` on a file loads the image and returns to the Device screen, on a folder it goes into the folder, and on `Back to Device Screen` it returns to the Device screen

Clicking `eject` resets a scroll step of 10 or 50 back to 1, otherwise it returns to the Device screen

Clicking `user` opens the browse menu: `Select` (same as the `rotary button`), `Scroll 1`, `Scroll 10` or `Scroll 50` to set how far each turn of the dial moves, `Close`, `Map`, `Device` (back to the Device screen) and `Browse Type`. Scroll steps larger than the number of images are not offered.

![Browse menu on 128x64](screenshots/control_board/browse-menu-128x64.png) ![Browse menu on 128x32](screenshots/control_board/browse-menu-128x32.png)

During image loading, the following pop up will be displayed:

![Loading image on 128x64](screenshots/control_board/loading-image-128x64.png) ![Loading image on 128x32](screenshots/control_board/loading-image-128x32.png)

Flat Browser
------------
The flat browser lists the images without any folders to go into, and so without the .. folder.

![Flat browser on 128x64](screenshots/control_board/flat-browser-128x64.png) ![Flat browser on 128x32](screenshots/control_board/flat-browser-128x32.png)

The following is on the screen:
- The title, with the scroll step after it when it is more than 1, e.g. `Browse x10` (128x64 displays)
- The image name, laid out like the Device screen: in double size text, and again in normal size text on the next line starting at the same character. If the name is too long for the double size line, both lines move along together and the name comes round in a loop, with a gap between its end and its start.
- `BinCue` for a bin/cue image (128x64 displays)
- The filesize of the image on the left of the bottom line, and which item number and total it is on the right. On 128x32 displays the scroll step goes in front of the item number, e.g. `x10 1 of 5`.

The controls are the same as the Folder-based Browser

Settings
--------
A long click on `user` on the SCSI Map, or `Settings` in the Device screen's menu, opens the settings. Turning the `rotary dial` selects a row, clicking the `rotary button` opens a menu of the choices for that row, and `user` or `eject` goes back to where the settings were opened from: the Device screen of that device, or the SCSI Map.

![Settings on 128x64](screenshots/control_board/settings-128x64.png) ![Settings on 128x32](screenshots/control_board/settings-128x32.png)

- `Scroll` - how far each turn of the dial moves in the browsers: 1, 10 or 50
- `Text scroll` - how many characters at a time a long image name moves on the Device screen and in the flat browser: `Off`, 1 to 5 to loop it round, or `Bounce 1` to `Bounce 5` to move it back and forth, until the next reboot (`ControlBoardTextScrollRate` sets the default). The row says `Text bounce` for the bounce choices
- `Saver` - the screen saver style, until the next reboot (`ControlBoardScreenSaverStyle` sets the default)
- `Debug log` and `SD log` - turn debug logging and logging to the SD card on or off
- `Reboot`, `Mass SD Mode` and `Mass Image Mode` - reboot normally, or into USB mass storage of the SD card or of the images, after confirming
- `About` - the firmware version
- `Close` - goes back, the same as `user` or `eject`

Simple display
--------------
With `ControlBoardInterface = SimpleDisplay` the control board shows an image name and nothing else, as large as it fits, in place of all the other screens. The name is shown without its extension, and without what is there to sort the images at its start. For a removable device, such as a CD, that is the digits at its start and then anything that isn't a letter or digit, so `002  1992-hits.iso` shows as `1992-hits`. For a hard drive it is anything that isn't a letter or digit, so `- 2fast.img` shows as `2fast`.

When a removable device has an image folder, such as `CD3` or one set with `ImgDir`, the display shows the image picked in that folder:
- Turning the `rotary dial` steps through the images in the folder and its sub folders.
- Clicking the `rotary button` loads the image shown. The display is inverted until it has loaded. An image that isn't loaded within 15 seconds is replaced by the loaded image again.
- `user` goes to the next device with an image folder, when there is more than one.

Pressing an eject button on the ZuluSCSI itself (see `EjectButton`) always flashes the display, inverting it for a moment, whichever image is shown.

The simple display doesn't need the control board's I/O expander. Without one, only the display is used: it shows the loaded image, and the rotary and buttons do nothing.

Otherwise the display shows the image of a SCSI ID, without the device type, SCSI ID, LUN and block size at the start of its name. A device that isn't removable, such as a hard drive, has the SCSI ID and a colon in front, so `HD4_512 my_image.bin` on SCSI ID 4 shows as `4:my_image`. A removable device doesn't, so a CD image `CD30_2048_004_1992_hits.iso` shows as `1992_hits`. Turning the `rotary dial` steps through the SCSI IDs, and pressing an eject button on the ZuluSCSI shows the next SCSI ID that is used, going round from the last to the first.

The text size changes with the name. A name that fits in size 4 text, the height of a 128x32 display, is shown that size: one row of 5 characters on a 128x32 display, two rows on a 128x64. A longer name is shown in size 2 text, in the middle of the display, wrapped onto as many rows as fit: 2 on a 128x32 display, 4 on a 128x64. Size 2 is the smallest, a name too long for its rows scrolls. `ControlBoardDisplaySize` sets the display height.

A name too long for a row wraps onto the next at a space, or mid word when that doesn't fit. A name too long for all the rows runs on from row to row instead, and moves along as `ControlBoardTextScrollRate` says: looping round, bouncing back and forth, or with 0 staying still with its end cut off.

Categories
----------
Categories provide a way of filtering images, this can be useful for large image sets.
There can be up to 10 categories per SCSI ID and are specifc to that SCSI ID.

Assume that there are images for a sampler, and that they can be divided into various categories, eg. Drums, Synths, Vocals and Guitars.

To set the categories, the following config should be added to the SCSI device (assume this is for SCSI ID 0 and the images will be in a folder called ISO1)

    [SCSI0]
    Type=2 # CDROM drive
    ImgDir = "ISO1"
    Cat0 = "dDrums"
    Cat1 = "sSynths"
    Cat2 = "vVocals"
    Cat3 = "gGuitars"

The 4 categories are defined, and the first letter of the name is the code which represents that category (i.e `Cat0`, has a code of 'd' and a name of 'Drums')

Next, assume the following files are in the ISO1 folder:

    Sample Disk {v}.iso
    Drums 1 {d}.iso
    Drums 2 {d}.iso
    Licks {g}.iso
    Various Samples {dsvg}.iso

The letters in the {} brackets represent which categories each file belongs to. so:

    Sample Disk {v}.iso - is in the vocal category
    Drums 1 {d}.iso - is in the drums category
    Various Samples {dsvg}.iso - is in all 4 categories

So if you open the Browse Type menu and select 'Drums', then the following 3 files would be browsable:

    Drums 1 {d}.iso
    Drums 2 {d}.iso
    Various Samples {dsvg}.iso

Controls Summary
--------------
Any screen:
- long click on the `rotary button` - re-initializes the display

SCSI Map:
- turning the `rotary dial` will select a SCSI device
- click on the `rotary button` - this goes to the device screen
- click on `user` - this loads the browser screen
- click on `eject` - asks to eject, click `eject` again to eject (or to insert when the media is ejected)
- long click on `eject` - ejects without asking
- long click on `user` - this opens the settings

Device Screen:
- turning the `rotary dial` will select `Browse`, `Ejt` or `Ins`, `Info` (the info pages), `Map` and the menu icon
- click on the `rotary button` - does the selected action
- click on `user` - opens the menu
- click on `eject` - asks to eject, click `eject` again to eject (or to insert when the media is ejected)

Info Pages:
- turning the `rotary dial` will go to the next page
- click on any button - returns to the device screen

Browser Screen (Folder and Flat Mode):
- turning the `rotary dial` will select a folder or file
- click on the `rotary button` - loads the image, or navigates into the folder
- click on `user` - opens the browse menu
- click on `eject` - resets the scroll step, or returns to the device screen

Settings:
- turning the `rotary dial` will select a setting
- click on the `rotary button` - opens the choices for the setting
- click on `user` or `eject` - goes back to the Device screen or SCSI Map it was opened from

Menus:
- turning the `rotary dial` will select an item
- click on the `rotary button` - selects the item
- click on `user` or `eject` - closes the menu (`eject` selects `Eject` in the `Eject?` menu, `Insert` in the `Insert?` menu)

No SD screen:
- This screen has no controls.

Initiator Mode
--------------
Assuming the initiator switch is on, then the splash screen will display the mode:

![Initiator splash on 128x64](screenshots/control_board/splash-initiator-128x64.png) ![Initiator splash on 128x32](screenshots/control_board/splash-initiator-128x32.png)

and will the go to the scanning screen:

![Scanning on 128x64](screenshots/control_board/initiator-scanning-128x64.png) ![Scanning on 128x32](screenshots/control_board/initiator-scanning-128x32.png)

A circle with an X through it is the SCSI ID currently being scanned, or an inverted `DBG` when debug logging is on. On a wide (16 ID) board the screen shows IDs 8 to 15 while those are being scanned. A 128x32 display shows the IDs in hex, so IDs 10 to 15 are `A` to `F`.

![Scanning IDs 8 to 15 on a wide board on 128x64](screenshots/control_board/initiator-scanning-wide-128x64.png) ![Scanning IDs 8 to 15 on a wide board on 128x32](screenshots/control_board/initiator-scanning-wide-128x32.png)

Question marks are SCSI IDs which have no been checked yet

The empty circles are SCSI IDs which have been scanned

Once a drive is detected it will automatically go to the cloning screen:

![Cloning on 128x64](screenshots/control_board/cloning-128x64.png) ![Cloning on 128x32](screenshots/control_board/cloning-128x32.png)

Note: this is similar to the other copy screens with he exception that the file name is not displayed, but the total number of retires and errors (skipped sector) is displayed.

Once the cloning is complete, it will return to the scanning screen and display the cloned drive:

![resultaftercloning](https://github.com/user-attachments/assets/58ae95b1-6ad6-458e-8d0c-d90e0a23204d)

NOTE: There are no controls in Initiator mode, it is a viewing-only mode

Control Board Config
--------------------
- `ControlBoardCache` - Enables caching of images. This will greatly improve performance when there are many images. set this to 1 to enable. Enabling will cause some wear on the SD card as the cache is built every time the card is inserted, and there is a slight delay on load (generally 1-2secs for large file sets). So if browsing is laggy, enable this

- `ControlBoardCacheAlphabetical` - When the cache is built, sort the images alphabetically, ignoring case, by name and then by folder. This is on by default, set it to 0 to keep the order the images are found on the SD card. It applies to the flat browser and the category lists, which use the cache, not to the folder browser

- `ControlBoardReverseRotary` - Some encoders work in the opposite direction, if you experience that, set this to 1

- `ControlBoardFlipDisplay` - Rotates the screen 180 degrees. set this to 1 to flip. When it is set, it overrides the control board's EEPROM

- `ControlBoardDimDisplay` - if set to 1, then the screen will be a bit dimmer

- `ControlBoardDisplaySize` - Size of the SSD1306 OLED display, either `128x64` (default) or `128x32`. The 128x32 size uses compact versions of all the screens. `128x32on64` shows the compact 128x32 screens in the middle of a 128x64 display. The size is read when the control board starts, so a change needs a reboot. When it is set, it overrides the size in the control board's EEPROM

  ![128x32on64](screenshots/control_board/display-128x32on64.png)

- `ControlBoardEEPROMProgramming` - Set to 1 to program control board EEPROMs instead of being a SCSI device, see [Control board EEPROM](#control-board-eeprom)

- `ControlBoardTextScrollRate` - How many characters at a time a long image name moves on the control board's Device screen, flat browser and simple display, from 1 to 10, default 3. The name comes round in a loop with its start following its end. 0 doesn't move it, and -1 to -10 bounce it back and forth instead, from its start to its end and back, with no loop. It can also be changed from the settings screen until the next reboot

- `ControlBoardInterface` - `Default` for all the control board screens, or `SimpleDisplay` for only an image name, as large as it fits, see [Simple display](#simple-display)

- `ControlBoardScreenSaverTimeSec` - Sets the seconds before the screen savers starts. 0 means screen saver is disabled. Default 300, or 0 with `ControlBoardInterface = SimpleDisplay`

- `ControlBoardScreenSaverStyle` - There are several screen savers, each ones uses more resources, so if you see a performance drop try a lower numbered one:

- 0 - Random selection (each time the screen saver starts, a random one will be selected)
- 1 - Blank screen. This is the default
- 2 - DVD Style Random ZuluSCSI logo
- 3 - DVD Style Bouncing ZuluSCSI logo
- 4 - Horizontal Scrolling Icons
- 5 - Vertical Raining Icons
- 6 - Light speed
- 7 - Image, the name of the image loaded on the device being shown bounces around, moving along as it goes. On the SCSI Map the ZuluSCSI logo bounces instead

![Image screen saver on 128x64](screenshots/control_board/screensaver-image-128x64.png) ![Image screen saver on 128x32](screenshots/control_board/screensaver-image-128x32.png)


Control Board EEPROM
--------------------
A control board can have an AT24C01D EEPROM at I2C address 0x50 that describes it. At boot, when the EEPROM starts with the magic byte 0xCB, the ZuluSCSI uses it for:

- the display's I2C address, and its size, 128x64 or 128x32. The display then starts at the right size even without an SD card
- whether the display is flipped
- the I/O expander's I2C address
- which of the expander's inputs are used: the rotary encoder, the rotary button, the eject button and the user button. An input that isn't enabled is never seen as pressed or turned

Anything the EEPROM doesn't have, or that the screens can't use, keeps the default: an SSD1306 at 0x3C, 128x64, not flipped, and the expander at 0x3F with all the inputs used. `ControlBoardDisplaySize` and `ControlBoardFlipDisplay` in `zuluscsi.ini` always override the EEPROM.

To program EEPROMs, put a file whose name starts with `ZuluControlBoardEEPROM` and ends in `.ini` in the root folder of the SD card, such as `ZuluControlBoardEEPROM-128x32.ini`, and set `ControlBoardEEPROMProgramming = 1` in `zuluscsi.ini`. The first such file found is used. Its settings are turned into 64 bytes, with 16 bit values little endian:

| Bytes | Section | Key | Size |
|---|---|---|---|
| 0 | `[ZuluControlBoard]` | `MagicByte` (0xCB if it isn't set) | 8 bit |
| 1 | `[ZuluControlBoard]` | `Version` | 8 bit |
| 2 | `[Display]` | `Communication`, 1 = I2C | 8 bit |
| 3 | `[Display]` | `Address` | 8 bit |
| 4 | `[Display]` | `Type`, 1 = SSD1306 | 8 bit |
| 5 | `[Display]` | `Settings`, bit 0 = flip display | 8 bit |
| 6-7 | `[Display]` | `Width` | 16 bit |
| 8-9 | `[Display]` | `Height` | 16 bit |
| 10 | `[Display]` | `Colors` | 8 bit |
| 11 | `[Display]` | `Bit_Depth` | 8 bit |
| 12-13 | `[Display]` | `Brightness` | 16 bit |
| 14-31 | | reserved, 0 | |
| 32 | `[Control]` | `Communication`, 1 = I2C | 8 bit |
| 33 | `[Control]` | `Address` | 8 bit |
| 34 | `[Control]` | `Mapping`, 1 = standard | 8 bit |
| 35-36 | `[Control]` | `Enabled`, bit 0 rotary, 1 rotary button, 2 eject button, 3 user button | 16 bit |
| 37 | `[Control]` | `Rotary_Ticks` | signed 8 bit |
| 38-63 | | reserved, 0 | |

Values are decimal, or hex with a `0x` prefix. A key that isn't in the file is 0, and a value that isn't a number or doesn't fit stops the programming, the log says which.

With a good file, the ZuluSCSI boots into programming mode instead of starting SCSI, and stays in it until `ControlBoardEEPROMProgramming` is set back to 0. USB mass storage mode still comes first when the ZuluSCSI boots into it, so the files on the SD card can be changed over USB. When it exits, `zuluscsi.ini` and the `ZuluControlBoardEEPROM*.ini` file are read again: programming starts with the new file, or SCSI starts if `ControlBoardEEPROMProgramming` is now 0. Turning programming on over USB while SCSI is running takes effect at the next boot. Programming mode reads the EEPROM every half second. When the EEPROM doesn't match the file, the file's 64 bytes are written to it and read back to check them, and the log says whether that worked. Control boards can be connected one after another, each is programmed once. One that fails isn't written again until it has been disconnected.

Once a board's EEPROM matches the file, its display shows the ZuluSCSI logo, using the display settings in the file, with `EEPROM OK` next to it, so the board can be tested. Pressing or releasing a button shows it there, such as `Eject pressed`, and turning the rotary encoder shows how many detents it has turned, such as `Rotary +3`. Every change on the I/O expander's inputs is also logged, such as `Control board inputs 0xDF: rotary button pressed`. A board in normal use reads the new settings the next time the ZuluSCSI boots with it.

ZuluControl-firmware
----------------------
See [ZuluControl-firmware](https://github.com/rabbitholecomputing/ZuluControl-firmware) for the latest.

This is firmware that runs on a separate Pico W or 2W, or our custom wireless board, and communicates with the ZuluSCSI over the I2C interface. It provides a simple HTTP webserver that allows controlling images on removable devices.

The basic settings to get the HTTP webserver up and running are the following under the `[WebUI]` section in the `zuluscsi.ini` file.
```
[WebUI]
WiFiSSID = "your_ssid" # SSID for the WIFI network
WiFiPassword = "your_password" # Password for the WIFI network.

#Optional Static IPv4 Settings - fill in with your network settings
StaticIP = "192.168.1.42"
Netmask = "255.255.255.0"
Gateway = "192.168.1.1"
```
Access the IP with your favorite web browser, where you are able to control the ZuluSCSI, and media selection, over a web interface.


Project structure
-----------------
- **src/ZuluSCSI.cpp**: Main portable SCSI implementation.
- **src/ZuluSCSI_disk.cpp**: Interface between SCSI2SD code and SD card reading.
- **src/ZuluSCSI_log.cpp**: Simple logging functionality, uses memory buffering.
- **src/ZuluSCSI_config.h**: Some compile-time options, usually no need to change.
- **lib/ZuluSCSI_platform_platformName**: Platform-specific code for each supported ZuluSCSI hardware platform.
- **lib/SCSI2SD**: SCSI2SD V6 code, used for SCSI command implementations.
- **lib/minIni**: Ini config file access library
- **lib/SdFat_NoArduino**: Modified version of [SdFat](https://github.com/greiman/SdFat) library for use without Arduino core.
- **utils/run_gdb.sh**: Helper script for debugging with st-link adapter. Displays SWO log directly in console.

To port the code to a new platform, see README in [lib/ZuluSCSI_platform_template](lib/ZuluSCSI_platform_template) folder.

Building
--------
This codebase uses [PlatformIO](https://platformio.org/).
To build run the command:

    pio run


Origins and License
-------------------

This firmware is derived from two sources, both under GPL 3 license:

* [SCSI2SD V6](http://www.codesrc.com/mediawiki/index.php/SCSI2SD)
* [BlueSCSI](https://github.com/erichelgeson/BlueSCSI), which in turn is derived from [ArdSCSIno-stm32](https://github.com/ztto/ArdSCSino-stm32).

Main program structure:

* SCSI command implementations are from SCSI2SD.
* SCSI physical layer code is mostly custom, with some inspiration from BlueSCSI.
* Image file access is derived from BlueSCSI.

Major changes from BlueSCSI and SCSI2SD include:

* Separation of platform-specific functionality to separate directory to ease porting.
* Originally ported to GD32F205 and then RP2040 (See commit [858620f](https://github.com/ZuluSCSI/ZuluSCSI-firmware/commit/858620f2855d29fbd5b3f905972523b4fe65fdea)).
* Removal of Arduino core dependency, as it was not currently available for GD32F205.
* Buffered log functions.
* Simultaneous transfer between SD card and SCSI for improved performance.
