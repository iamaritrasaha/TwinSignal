# On-bike test script: firmware 1.7.0 (startup animations)

Parked bike, engine off, battery charged, phone charged. No USB is used at any
point in this script: everything goes over BLE, and every recovery step is
over-the-air.

Two signed packages must be on the phone before you start:

- `TwinSignal-1.7.0.signed.bin` (the build under test)
- `TwinSignal-1.6.4.signed.bin` (the downgrade package)

Keep both files, do not rename them mid-test, and do not delete the 1.6.4 file
until you are satisfied with 1.7.0.

Wiring rule for the whole session: the brake and indicator inputs are 3.3 V
logic. Never connect 12 V to GPIO3, GPIO0 or GPIO1, and never test on a bike
whose signal converter is unplugged or suspect. If a pin is driven directly,
only from the controller's own 3V3 rail through the existing converter harness.

## What the current app build can and cannot do

Read this before step a. The app build paired with this script contains the
startup-effect catalog, the local firmware installer and the per-effect
"Play on controller" button.

| Capability | Status in this build |
|---|---|
| Show all 30 startup effects grouped (Original / Long 6 s / Short) with durations, descriptions and family notes | **Available** |
| Disable effects 10..29 on an older controller with the reason, and refuse to write them | **Available** (gate, encoder guard, ViewModel and repository checks) |
| Report an unknown controller effect code instead of silently showing Comet Fill | **Available** |
| Install a signed package picked from phone storage (Settings, firmware card, "Install from phone storage") | **Available.** Same `SignedOtaImage.validate` with the pinned key as the release path; only the GitHub manifest step is skipped, so nothing has to be published. The "must be newer" rule is not applied to a local file, which is what makes the downgrade in step f possible. |
| Show the firmware version read from the picked file | **Not possible, and the app says so.** The image does not embed a TwinSignal version: its ESP32 build descriptor is `arduino-lib-builder 6671d0b` for every TwinSignal build. The card shows the package size, SHA-256, signed/unsigned and that build stamp instead, and refuses a file whose descriptor cannot be read. Compare the SHA-256 with the published one before installing. |
| Pending-verify card with a deliberate Confirm dialog | **Available.** Nothing is confirmed automatically on reconnect or after the install reboot. |
| "Play on controller" per effect through the hardware startup preview | **Available** in Animation Studio. Requires connected, authenticated, **Owner** session, the preview capability and no brake/indicator/hazard reported. The controller itself does not require Owner for the preview opcode, so the Owner rule is an app-side restriction, stricter than the wire. |
| In-app animated preview for effects 10..29, or for 3..9 on 1.7.0 | **Not mirrored, by design.** Those rows show one static frame and the note "Plays on the controller, preview not mirrored in the app". The strip is the only source of truth. |

---

## a. App first, against the firmware you already have

1. Install the new PulseShift build on the phone. Do not power-cycle the bike.
2. Turn the ignition on, connect over BLE.
3. Open Lighting. The controller is still on 1.6.4, protocol minor 7.

Expected:
- The startup effect you had selected before is still selected.
- Effects 0 to 9 are selectable.
- Effects 10 to 29 are visible, disabled, and state why (the controller does not
  advertise the new capability bit / needs protocol 3.8).
- Saving is refused for a disabled effect, and the controller's stored effect
  does not change.

Failure: a disabled effect can be selected or saved, the app crashes, the app
writes any value above 9 to a 1.6.4 controller, or the existing selection is
altered.

Film: the Lighting screen with the disabled rows and their reason text.

---

## b. Install the signed 1.7.0 from the phone

1. Settings, firmware card, "Install from phone storage", pick
   `TwinSignal-1.7.0.signed.bin`. The card shows the file name, its size, its
   whole-file SHA-256 and "signed, TSOT" before anything is sent.
2. Compare the whole-file SHA-256 with this value (first 12 characters are what
   the card shows in full-width text):

   | File | Bytes | SHA-256 (whole file) | Card shows |
   |---|---|---|---|
   | `TwinSignal-1.7.0.signed.bin` | 755,852 | `d6b9616cc73756feaa7589a64c3e4c006154895de73944d835f9c328de601ab6` | `d6b9616cc737` |
   | `TwinSignal-1.6.4.signed.bin` | 736,364 | `a027e88035c24e484ad2d058f5b1deef3de2f852c0498ac81cafe0dfb1d21b87` | `a027e88035c2` |

   On the phone, `Get-FileHash <file> -Algorithm SHA256` on a PC, or any file
   hasher on the phone, must produce the same string. The card hashes the file
   you picked, including the 76-byte TSOT trailer. The payload hash
   (`a3ff15f0...` for 1.7.0) is what the OTA manifest carries and is deliberately
   not the number shown.
3. The card cannot show "1.7.0" from the file: the image carries no TwinSignal
   version string (its ESP32 build descriptor reads `arduino-lib-builder
   6671d0b` for every build), and the app says so instead of guessing. If the
   card refuses the file, stop: the file is not verifiable and must not be
   installed.
4. Start the update and let it finish. The controller reboots by itself.
5. Wait for the app to reconnect, then open the firmware card and read the OTA
   state.

Expected:
- The card reports "Update installed, not yet confirmed. Turning the controller
  off now restores the previous version." with a Confirm button.
- `otaFlags` bit 2 is set (image is pending verify). This is the proof that
  bootloader rollback is live on your board. Read it in the firmware card's
  "Awaiting confirmation" state, or as "Rollback possible: yes" in the
  Diagnostics Controller block.

**Do not press Confirm yet.**

Failure: the state does not say pending, bit 2 is clear, the app claims the
update is confirmed or finished, or the app shows a stale "updated" message
before you confirmed. Treat a missing pending state as a NO-GO and go to step d.

Film: the card in the pending state, with the version and the Confirm button.

---

## c. Pending-state tests (still not confirmed)

Anything wrong here is recoverable: ignition off and on reverts to 1.6.4.

1. Stored effect: with the effect you had before the update, watch one full boot.
   It must look like it did on 1.6.4.
2. Brake during a long effect: pick effect 4 (Gatling Stretch, 6 s), ignition on,
   and press the brake at about 1 s, then again at about 4 s, then at 5.8 s.
   Every press must light full brake in the same frame, and the greeting must not
   come back afterwards.
3. Each indicator during a long effect: left at 2 s, right at 2 s, then hazard at
   2 s. Same rule: the indicator owns the strip immediately, the greeting never
   resumes, including between flashes.
4. Effects 10 to 29, one at a time. Two ways, use both: press "Play on
   controller" on the row in Animation Studio (the bike parked, no brake or
   indicator pressed) and watch the strip play that effect for its full
   duration without saving anything; then select it, save, and confirm it plays
   from a cold boot with ignition off and on. Film one full boot each.
   Confirm the look matches the name and the duration shown on the row and in
   the contract table (docs/STARTUP-EFFECTS.md). Use the row duration as the
   stopwatch target: 2.4 s for Predator Slam, 4.7 s for Corner Draw, 6 s for the
   epics. The row shows "Plays on the controller, preview not mirrored in the
   app" and draws one static frame, so the strip is the only judge.
   While playing, press the brake once and an indicator once: the strip must
   hand over immediately and the row must stop claiming it is playing.
5. BLE endurance: stay connected for 10 minutes with the app in the foreground
   while a long effect plays at least once. The link must stay up and the
   telemetry must keep updating.

Failure criteria, any one of these is a stop:
- brake or indicator is late by even one frame, dimmer than usual, or the
  greeting reappears between flashes;
- an effect freezes, repeats a short excerpt, or ends early;
- the strip goes dark and stays dark until reset;
- the BLE link drops repeatedly, or telemetry stops;
- the controller reboots on its own during a greeting.

Film: one continuous clip per long effect, the brake presses at 1 s / 4 s / 5.8 s,
each indicator during an effect, and the 10 minute session start and end.

---

## d. Abort path (if anything in c failed)

1. Ignition off, wait 3 s, ignition on.
2. Reconnect and read the firmware version. It must report 1.6.4 again, and the
   OTA card must no longer claim an update.
3. Stop. Do not confirm, do not install 1.7.0 again, and report what you saw.

Expected: rollback restores 1.6.4 because the new image was never confirmed. The
app must show the honest running version on reconnect, with no leftover "updated"
text.

Failure: the version still reads 1.7.0 after the power cycle, or the controller
does not come back at all (in that case the rollback net did not fire and the
board needs USB).

---

## e. Confirm, then the durability checks

Only if everything in c passed.

Note: confirming only on an explicit press is a temporary product decision. It
is recorded as an open decision in `docs/PRODUCTION_BUILD.md`, to be settled
before any public release. Do not read this script as the final policy.

1. Press Confirm deliberately. The app sends CONFIRM, then re-reads the OTA state.
2. Expected: state reports valid, confirm button gone, no pending warning.
3. Ignition off and on three times. After each: reconnect and check that the
   version still reads 1.7.0 and the selected effect is unchanged.
4. Brake and indicator check again after the third cycle: full brake, correct
   indicators, no startup interference.
5. Optional but worth it: leave the bike off for an hour, then repeat step 3 once.

Failure criteria:
- Confirm fails or the state never reaches valid;
- any power cycle reverts to 1.6.4 after a successful confirm;
- the stored effect changes by itself;
- brake or indicator behaves differently after the confirm.

Film: the Confirm press and the state change, then the three power cycles with the
version shown after each.

---

## f. Downgrade after Confirm (if you ever need it)

Rollback is gone once you confirm, so downgrade is a normal OTA with the older
signed package.

1. Settings, firmware card, "Install from phone storage", pick
   `TwinSignal-1.6.4.signed.bin`.
2. Check the file name, size and whole-file SHA-256 shown by the card:
   `a027e88035c24e484ad2d058f5b1deef3de2f852c0498ac81cafe0dfb1d21b87`
   (card prefix `a027e88035c2`), 736,364 bytes, "signed, TSOT". The local path
   deliberately does not apply the "must be newer" rule, so an older package is
   allowed; integrity, chip target and signature are still validated.
3. Start the update, wait for the reboot, reconnect.
4. The new image is pending again. Confirm it, because 1.6.4 is the version you
   want to keep.
5. Verify: version reads 1.6.4, protocol minor 7, the new effects are shown as
   unsupported again, brake and indicators are normal.

If the app refuses the file: the signature does not match the pinned key, the
file is truncated, or it is not a TSOT package. Do not bypass it; rebuild and
re-sign the package instead.

If the downgrade itself misbehaves, do not confirm it: ignition off and on returns
to 1.7.0, exactly like step d.

---

## What counts as unverified after this script

- Frame time on the target: no serial, so the probe cannot be read. The 8 ms
  guard is compiled in as the only bound.
- The 3.3 V data line into a 5 V strip remains unqualified: first-LED glitches or
  flicker that tracks voltage are electrical, not firmware.
- Anything below the app partitions (bootloader, partition table) is still
  USB-only territory.
