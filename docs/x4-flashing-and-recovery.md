# Flashing & Recovery over USB (Xteink X4 / ESP32-C3)

Companion to [fix-bricked-xteink.md](./fix-bricked-xteink.md) (external-programmer last resort).
This covers the everyday path: safely flashing custom firmware over USB, verification, quirks of
this unit's flash, and recovery recipes. Applies to the ESP32-C3 (16 MB SPI flash) X4.

## On-flash layout (current, branch `mind-palace`)

| Offset | What |
|---|---|
| 0x00000 | 2nd-stage bootloader (ESP-IDF; validates the booted image, whole-image checksum) |
| 0x08000 | partition table |
| 0x09000 | NVS (calibration/config) |
| 0x0e000 | otadata / `boot_app0.bin` — **write this LAST** (points boot at slot ota_0) |
| 0x10000 | **ota_1 (fallback mirror)** — same custom image as ota_0 |
| 0x650000 | **ota_0 (primary)** — the photo goes here: boot path and OTA target |
| 0xc90000 | SPIFFS user data |
| 0xff0000 | coredump |

Why: this unit's flash has a marginal region/pattern (§Quirks). The primary app was relocated
off the historically worst cells; both app slots now hold the same custom image so a failed slot
falls back to an identical (working) build. Stock vendor firmware is preserved outside the
device at `backups/stock-ota1.bin` (git-ignored) — reinstallable, see Recipes.

## The golden rules (learned the hard way)

1. **Never write flash in single blobs >128 KB.** Use ≤128 KB `write_flash` chunks; anything
   bigger dies mid-transfer on this unit. 8 KB-aligned tail pieces for the final partial chunk.
2. **Every flash base must be 4096-aligned** (a misaligned tail yields `E(904) ... invalid
   magic` → fallback boot).
3. **`boot_app0` @ 0x0e000 goes LAST**, after all app/table writes, so the boot path selects
   the freshly written image.
4. **The boot checksum is the only ground truth.** The ESP-IDF bootloader sums the *entire*
   image at every boot (`edge: Checksum failed. Calculated 0x.. read 0x..` = refuse → fall back
   to the other slot). esptool read-back verification is *advisory only* on this unit (see
   Quirks). Acceptance = boot log shows the expected version line with **no** `Checksum failed`
   and **no** `E(9xx)`.
5. **The USB-Serial-JTAG port degrades after ~10-15 consecutive esptool sessions** (mid-write
   timeouts). Mitigate: fresh esptool invocation + retry passes + a `flash_id` warm between
   bursts. Doesn't survive a reboot of the listeners only — restart tooling between batches.
6. Use a **serial listener on /dev/ttyACM0 to capture boot logs**; pause it while esptool runs
   (port contention), resume after.

## Quirks of this unit (marginal flash — evidence-based)

- The marginal behavior is **data-pattern-dependent**: one 8 KB slice of the image (app file
  offset `0x378000`) misbehaves wherever it physically lands (observed at both `0x388000` and
  `0x9c8000`), not a fixed dead address. Reads at such pieces can return **stable-but-wrong
  bytes for minutes at a time** while the stored data is actually correct (boot-verified).
- Erases/programs in those windows intermittently don't stick; time-separated retries and the
  ROM loader (`--no-stub`) writes help; the boot oath over both slots is the referee.
- Consequence: verification must use time-separated re-reads and never block a flash on a
  single read disagreement; and any rewrite of slot content must be boot-verified afterwards.

## Tooling

- `~/xteink-card-tools/flash_xteink_optionb.sh <firmware.bin> [port]` — canonical flash path:
  writes partitions + **both** app slots, `boot_app0` last, read-back verification with
  retries + ROM-loader rescue. Log `/tmp/flash-xteink-optionb.log`.
- `~/xteink-card-tools/verify-xteink-app.sh` — full-image piece verifier (8 KB reads vs
  dd-slices of the chunk files) → `/tmp/flash-verify-bad.txt`.
- `~/xteink-card-tools/backup-stock-ota1.sh` — re-extract stock from `0x650000` (or anywhere)
  to a local file.
- Legacy `flash_xteink.sh` writes only the `0x10000` slot — under the current layout that is
  the *mirror*, not the boot slot: don't use it for updates (it would boot the stale primary).
- Boilerplate esptool env: `PY=/tmp/piovenv/bin/python`,
  `ES=$HOME/.platformio/packages/tool-esptoolpy/esptool.py`, port `/dev/ttyACM0`, baud 115200.

## Recipes

### Reflash a new custom build (routine)
1. `pio run -e default` → `.pio/build/default/firmware.bin`.
2. Rechunk + `flash_xteink_optionb.sh` (writes both slots; ~20 min).
3. Boot-verify: expect `Starting CrossPoint version <hash>` and Home, no `E(9xx)`.

### Restore stock / a specific image to a slot
1. Write the old (stock) partition layout if the image collection changed; otherwise it boots
   wherever the table says.
2. Write the image to the target slot using the same chunk rules, `boot_app0` last, boot-verify.

### Recover after "no bootable slot"
The chip's mask ROM always accepts a fresh image over USB — esptool never depends on the app
state. Reflash partitions + either slot + `boot_app0`, verify.

### Confirm which slot booted
A clean boot with no `Checksum failed` line means ota_0 (primary @ 0x650000) was selected and
validated; a fallback produces `E(913) ... not bootable` before the app log.

## See also

- `fix-bricked-xteink.md` — when USB flashing is impossible (bricked vendor firmware, USB lock).
- The working device log/reference lives in the operator's agent-context docs
  (`setup-xteink.md`, sections 9.5-9.7) — most detail on the flash outage history lives there.