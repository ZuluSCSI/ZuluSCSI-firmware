# Manual media loading

Three per-target settings control what happens to a removable device
(CD-ROM, removable disk, MO, floppy, Zip, tape) when its media is ejected.
They can be set in `[SCSI]` for all targets or in `[SCSIx]` for one target.

| Setting | Default | Effect |
| --- | --- | --- |
| `ReinsertDisable` | 0 | 1 changes the defaults of `ReinsertCDOnInquiry` and `ReinsertAfterEject` to 0, so ejected media is not put back automatically. Either can still be set to 1 explicitly. |
| `AutoAdvanceImage` | 1 | 0 keeps the current image on eject instead of switching to the next image in `IMGn`, the image directory, or the image prefix sequence. |
| `ManualMediaLoad` | 0 | 1 sets `ReinsertDisable = 1` and `AutoAdvanceImage = 0`, and also removes the media on eject, so the drive stays empty until an operator selects an image. |

## ManualMediaLoad

```ini
[SCSI0]
Type = 5
ImgDir = TP0
ManualMediaLoad = 1
```

ZuluSCSI still mounts the initial image at startup. Ejecting the media,
whether by the host (STOP UNIT with LoEj, tape UNLOAD, `EjectOnStop`) or by an
eject button, closes the current image and leaves the drive empty. Nothing
reinserts it: not a host START or LOAD, INQUIRY, status polling,
`ReinsertImmediately`, a second eject, or a SCSI bus reset (for CD-ROMs,
`ManualMediaLoad` overrides `KeepCurrentImageOnBusReset = 0`).

`ManualMediaLoad` is enforced: if `ReinsertCDOnInquiry`, `ReinsertAfterEject` or
`AutoAdvanceImage` are also set to 1 for the same target, they are ignored
and a message is written to the log.

In the USB serial **Media Management** menu, select the target, list images
with `l`, and enter the number of the requested image. You can choose a
previously used image. The first readiness poll may report
**NOT READY / MEDIUM NOT PRESENT** (`02/3A00`) as the staged image is
inserted. The menu's **Insert** action can insert a staged image. The
control board and the Toolbox image selection work the same way.

The menu's `n` command explicitly advances to the next image. For tape targets
configured with numbered `IMGn` entries, `TapeImageLoop` still controls whether
that sequence wraps. Host unload never advances the sequence in manual mode,
regardless of the `TapeImageLoop` setting.

## AutoAdvanceImage without ManualMediaLoad

With `AutoAdvanceImage = 0` alone, an eject leaves the same image in the
drive. With the default `ReinsertAfterEject = 1` the host sees the media
removed and then reinserted on its next status poll, the same as a target with
a single image. Use this when images should only change through the USB serial
menu, control board or Toolbox, but the host should still be able to eject and
reload the current one.

Fixed disks (`Type = 0`) with `EnableEjectFixedDisk` are not affected by these
settings.
