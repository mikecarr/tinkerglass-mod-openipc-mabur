# SDD ledger — plan: docs/superpowers/plans/2026-12-30-live-video.md
Base copy: scratchpad/livevideo-base (no git repository; diff against it for the final review)
No separate spec: the plan's "What we know" and "Decisions" stand in for it, so rulings are provisional.
Goggles and drone: not touched, not even read.
Pre-flight: 1->2 picture struct ok; 1,2,3->6 ok; 4->5 radio/restore argv ok; 5->6 run_plan ok
Task 1: Ruling: 20 lost packets are fully repaired by mabur's FEC — test uses 20 (nothing lost) and 100 (visible loss) — cost if wrong: none, test only
Task 1: Ruling: after 1 s without packets the receive path is reset (built anew; mabur's own reset does not notice an early restart) — otherwise no picture after a drone restart — cost if wrong: after a 1 s fade some repairable data is thrown away
Task 1: Ruling: mabur's threaded_sink.cpp (SD recorder) is not built — unused, does not compile on macOS — cost: none
Task 2: Ruling: an OLDER picture number closes the gate (plan: held without closing) and a key picture opens it whatever its number — numbers start over when the drone restarts — cost if wrong: a freeze of up to 1 s if pictures ever arrive out of order
Task 1: complete (tests.test_video.Video 6, test_live 12, test_native 10 -> OK)
Task 2: complete (tests.test_video.Gate 8 -> OK, each seen failing first)
Task 3: Ruling: the plane and decoder are NOT released on close (plan: plane, then lock); the lock is given back and the program _exits — as Falcon and PC Display do (the latter validated on goggles) — cost if wrong: none known; the kernel frees both
Task 3: Ruling: only event0 (gpio_keys) is read for BACK, folder overridable by LIVEVIDEO_INPUT for tests — as OpenOFDM does on this firmware — cost if wrong: BACK not seen; time limit and Ctrl-C still end it
Task 3: Ruling: screen_size() added (reads 1920x1080 from the stream; Falcon's falcon_h265_sps.c copied unchanged) — screen_open takes a size the caller must get from somewhere — cost: none
Task 3: complete (tests.test_screen 11 -> OK, also with address/undefined and thread checkers; goggles build checked in Task 4's step)
Task 4: Ruling: the patch also returns exit code 3 if DJI's radio firmware could not be restored — OpenOFDM ignores that result, and the supervisor must know — cost if wrong: an unneeded second restore
Task 4/5: Ruling: livevideo itself holds OpenOFDM's own run/open_ofdm/view.lock during a live run — the radio program uses our folder, so otherwise both could take the radio — cost if wrong: refuses to start although it could
Task 4: complete (tests.test_radio_patch 3 -> OK; `radio` builds for the goggles; needs libdl libm libc)
Task 4: Ruling: --hook is not passed; the program finds the installed radio_hook.bin itself (ofdm_file) — cost if wrong: the radio does not start, message in the log
Task 5: Ruling: temperature = hottest /sys/class/thermal zone; if none can be read the run is cut to 30 s and says so — Falcon needs a log fallback on some goggles — cost if wrong: short trials
Task 5: Ruling: `restore` runs only if the radio program was killed, crashed or returned 3 — exit 0 also means Analog took the radio, exit 1 that it never touched it — cost if wrong: radio left as it was, power cycle cures
Task 5: Ruling: children run in their own session — a pulled cable (SIGHUP) would otherwise kill the radio program, which does not handle it, without restoring
Task 5: complete (tests.test_supervise 17 OK on the Mac, 100/100 runs OK in Linux container, 20 at once)
Task 6: Ruling: receive loop moved from rxlive.c to stream.c/.h, shared by both — no second copy — cost if wrong: none seen, rxlive's 12 tests pass
Task 6: Ruling: gate starts again when the screen has opened (it takes seconds) — else the first pictures shown would refer to ones never decoded — cost if wrong: up to one key picture interval later
Task 6: Ruling: at most 120 s plus up to 90 s for starting — loading the radio and opening the screen take time — cost if wrong: a longer black screen, BACK still works
Task 6: Ruling: under the thread checker only, the test's server sends 5 times slower — cost if wrong: that checker sees less load; the plain test is at real speed
Task 6: Ruling: tests/fake_hal.c waits for a free frame instead of losing the picture and its buffer (11 of 64 failed under load) — ASSUMES that the real decoder waits too; first seen in trial 1 with a 15/s clip — cost if wrong: "the decoder has stopped" and a clean end
Task 6: fixed on the way: clip timestamps overflowed (would saturate on ARM), unprotected reads of screen/failed, undetached thread
Task 6: load estimate: about 1.8 cores ours, 3.6 of 4 in all at 65% on air; in docs/trials.md
Task 6: complete (whole suite)
Final: review by a fresh reviewer: 0 critical, 4 important, 4 minor
Final: fixed I1 trial 2 command killed its own shell — test_the_crash_command_of_the_document (Linux) RED->GREEN
Final: fixed I2 30 s limit without temperature ran 60 s or more — test_no_temperature RED->GREEN
Final: fixed I3 BACK dead while the screen opens — test_plane_busy_back, test_back_while_the_screen_opens RED->GREEN
Final: fixed I4 Analog mod's radio taken — test_analog_has_the_radio, test_the_folder_of_analog_is_tinkerglass_s RED->GREEN
Final: suite 122 on the Mac OK (2 need Linux, OK there); address/undefined and thread checkers clean
Final: minor (deferred): M1 in live runs a screen taken by another program is noticed only after the radio is loaded
Final: minor (deferred): M2 a pulled cable is noticed late while the radio loads (up to 60 s)
Final: minor (deferred): M3 trial.sh can wait up to 120 s for the programs to end without saying so
Final: minor (deferred): M4 radio patch tested as text only; drone off/on tested with packets, not radio samples; stand-in decoder and radio are simpler than the real ones

## After trial 4
- OSD trial 1: nothing drawn, osd=0. Cause: livevideo took only 0x88 frames; the OSD comes in 0x40 frames with a 24-byte header. Fixed test-first.
- OSD trial 2: 429 shown, 0 damaged, osd=90, 1 packet missing; seen working by the user. Drone restored and compared afterwards.
- Temperature from DJI's log, `busiest:` list, taps loaded once in the resampler (output identical): on the Mac only, not yet on the goggles.
- 2-minute run: 1770 shown, 0 damaged, 19 bad packets of 22090, osd=316, 50 to 52 degrees, most 3.16 cores, 202 of 256 frames waiting once in the first 2 s. Radio program 0.58 cores: next to look at.
- Samples through shared memory (ring.h, radio.patch), list of programs read on its own thread: on the Mac and in Linux only. Drone: sensor_bin is now /etc/sensors/imx415.bin for good, by the user's wish; both saved copies updated, the old ones are mabur.toml.greg-sensor.
- Shared memory on the goggles: 1 min at 15/s 873 shown, 0 damaged, radio 0.37 cores, most 2.89; one packet given up and 152 frames waiting while the screen opened (229 ms). Trial 5 (low_power off): 30/s, 900 pictures, 866 shown, 0 damaged, 1 packet missing of 7741, most 3.25 cores, 54 degrees. Drone restored.
