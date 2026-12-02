# Manual tape loading

Set `ManualTapeLoad = 1` on a tape target to require operator selection
after unload. The default, `ManualTapeLoad = 0`, keeps the existing
automatic media handling.

```ini
[SCSI0]
Type = 5
ImgDir = TP0
ManualTapeLoad = 1
```

ZuluSCSI still mounts the initial image at startup. A host unload closes the
current image and leaves the drive empty. A SCSI bus reset, host start or
load command, and readiness polling leave it empty until an operator chooses
another image.

In the USB serial **Media Management** menu, select the tape target, list
images with `l`, and enter the number of the requested image. You can choose
a previously used image. The first readiness poll may report
**NOT READY / MEDIUM NOT PRESENT** (`02/3A00`) as the staged image is
inserted. The menu's **Insert** action can insert a staged image.

The menu's `n` command explicitly advances to the next image. For targets
configured with numbered `IMGn` entries, `TapeImageLoop` still controls
whether that sequence wraps. Host unload never advances the sequence in
manual mode, regardless of the `TapeImageLoop` setting.
