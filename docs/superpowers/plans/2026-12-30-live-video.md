# Live Video on the Goggles Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Show the mabur drone's live video on the Goggles 3's screen, on the bench, with the screen and radio always handed back to DJI's software.

**Architecture:** One program, `livevideo`, runs as a supervisor with two children. The *radio* child is OpenOFDM's IQ stream server, built with its screen and buttons switched off. The *picture* child takes its samples, decodes packets (our C decoder), rebuilds the video (mabur-ground's receive code) and gives it to the goggles' hardware decoder and screen (code adapted from Falcon). The supervisor touches neither device, so it can clean up when either child fails.

**Tech Stack:** C11 and C++20, Android NDK r27c (container `opendji-mods-builder`, API 28, static libc++), Python `unittest`, and pinned sources from OpenOFDM 0.2.4, Falcon 0.1.0, mabur and mabur-ground.

**Spec:** There is no separate spec. "What we know" and "Decisions" below take its place.

## What we know

Measured, or read in the source code, on 2026-12-30:

| Fact | Consequence |
|---|---|
| The 20 s live test decoded 3625 of 3625 packets. Rebuilt on the Mac, they give **300 whole pictures, none cut**, largest 8,509 bytes. | The receive chain works from the radio up to finished pictures. Only the screen is new. |
| Those are **15 pictures/s**. The drone's `[low_power]` mode is on: 30/s while disarmed. With no ground station it also drops the "enhancement" half. | 15/s is right for a disarmed drone. Armed, expect about 30/s and more data. 60/s needs a ground station. |
| The same 20 s contain **no full picture**. | `[venc] gop_s = 1.0` is needed on the drone, or nothing can be shown. |
| Load was 3.00 of 4 cores at 15/s, about 80 MB free. The drone was on air a third of the time; its limit is 65%. | An armed drone could need about twice the decoding. **This may not fit**; Trial 5 decides. |
| OpenOFDM's IQ page holds the screen. If another program has it, the page retries 10 times a second and allocates about 15 MB each time without freeing it. | Our picture cannot run beside that page. We must run its radio part without a screen. |
| Falcon's screen lock call waits for ever if another program has the screen. | Ours must refuse at once. |
| Falcon notes that stopping a started hardware decoder is unsafe on this firmware; it leaves that to the program's end. | Open the decoder once per run; never close and reopen it on purpose. |
| Goggles build `10.00.67.17` is firmware 01.00.1600 (`tinkerglass/contract/firmware.json`), the version Falcon and OpenOFDM name. | The display code should match. Trial 1 checks. |

## Decisions

1. **Reuse, not rewrite.** The screen code is adapted from Falcon and the radio code from OpenOFDM. Both are AGPL-3.0, so `livevideo` is AGPL-3.0 too.
2. **Nothing is published.** mabur and mabur-ground have no licence file. Their code stays out of our folder and is read from pinned copies. Sharing the program needs the author's permission first.
3. **A damaged picture freezes the video** until the next full picture (at most 1 s with `gop_s = 1.0`). How the hardware decoder handles missing pictures is unknown; smearing instead of freezing can be tried later.
4. **RAM only.** Everything runs from `/tmp/livevideo` over USB. No installed mod, no menu entry, no change to `/system`, `/vendor` or settings. That comes after the trials.

Not in this plan: installing as a mod, the on-screen display, recording, 40 MHz, faster rates, range tests, answering the drone.

## Global Constraints

- Tasks 1–6 are done on the Mac and in containers with `--network none`. They do not touch the goggles or the drone, not even to read.
- **Each trial in Task 7 needs the user's own yes first**, and so does each change to the drone.
- Bench only: propellers off, no DJI aircraft in use. Not for flying.
- Receive only. Never send `MODE` to the IQ server: it stopped the radio once.
- Radio settings: 5806 MHz for channel 161, offset −0.5 MHz, gain −18 dB near the drone. Skip the first IQ frame.
- At most 120 s a run. Stop at a processor temperature of 82 °C, seen twice in a row.
- Screen: plane 4 (`VIDEO0`), 1920x1080, `alpha=255`, only the BACK key (158) claimed.
- Memory: 8 picture buffers and 8 stream buffers of 1 MB, about 35 MB. Refuse to start with less than 60 MB available.
- Not a git repository and no commits were asked for, so there are no commit steps. All existing tests (53) must still pass after each task.

## Review Focus

1. **Another program has the screen, or DJI's picture has only just gone.** Refuse with a message, or wait at most 25 s for the plane; never hang. (Task 3)
2. **The picture program crashes or hangs.** DJI's menu returns and the radio is restored. (Task 5)
3. **The radio program is killed part-way.** The supervisor restores the radio itself, and says so if that fails. (Task 5)
4. **The drone is switched off, or restarts, during a run.** The last picture stays, and video resumes at the next full picture without a restart. (Tasks 1 and 2)
5. **The USB cable is pulled.** The run ends as if BACK was pressed. (Task 5)

## Files

| File in `openipc/` | Responsibility |
|---|---|
| `native/video.cpp`, `video.h` | packets to whole pictures (mabur-ground's `RxPath`) |
| `native/gate.c`, `gate.h` | which pictures may go to the decoder |
| `native/screen.c`, `screen.h` | screen lock, plane, hardware decoder, BACK key |
| `native/stream.c`, `stream.h` | client of the IQ server, taken out of `rxlive.c` |
| `native/supervise.c`, `supervise.h` | starts, watches and stops the two children |
| `native/livevideo.c` | options, the picture child, status lines |
| `native/radio.patch` | OpenOFDM's IQ server without screen and buttons |
| `native/build.sh` | also builds `livevideo` and the radio program |
| `tests/test_video.py`, `test_screen.py`, `test_supervise.py`, `test_radio_patch.py` | tests |
| `docs/trials.md`, `trial.sh` | the goggles trials and the one script that runs them |

## Pinned sources

| Source | Address | Commit |
|---|---|---|
| dji-goggles-3-dangy-ofdm | https://github.com/fpvdangy/dji-goggles-3-dangy-ofdm | `d744b938a81837fa7e9e687c7a36a53bb887ac36` |
| Tinkerglass-Mod-Falcon | https://github.com/djedenn/Tinkerglass-Mod-Falcon | `6511e516c225375950d3e0d9d5ceb6f2df4fd497` |
| mabur | https://github.com/gilankpam/mabur | `d883d0ca018d6bacd82e5e4720f4b7b404350731` |
| mabur-ground | https://github.com/gilankpam/mabur-ground | `0375528c30f2c00ee24a7d6ea206995f311f4a33` |

---

### Task 1: Packets to pictures

**Files:** Create `native/video.cpp`, `native/video.h`, `tests/test_video.py`, `tests/data/live20s.packets`, `tests/data/keyframes.packets`; modify `native/build.sh`.

**Interfaces — produces:**

```c
typedef struct { const uint8_t *data; int bytes, key, whole; uint32_t pts_us, number; } picture;
typedef struct video video;
video *video_new(const char *config, void (*on_picture)(void *, const picture *), void *context);
void video_packet(video *, uint64_t us, uint16_t number, const uint8_t *body, int bytes);
void video_poll(video *, uint64_t us);   /* also without packets, every 20 ms */
void video_free(video *);
```

`number` counts pictures as the drone does, so a gap shows that one is missing. `key` is 1 if the picture has a slice of type 16–21. Test program: `videotest PACKETS OUTPUT`, one line a picture.

- [x] **Step 1:** Save the two packet files in `tests/data`: `live20s.packets` (the live test, 3625 packets) and `keyframes.packets` (recording 2, `gop_s = 1.0`, 323 packets).
- [ ] **Step 2:** Write the failing tests:
  - `test_live_20s`: 300 pictures, all whole, 0 keys, largest 8509 bytes, output 1,373,321 bytes.
  - `test_keyframes`: output identical to `results/first-video.h265`, exactly 3 keys.
  - `test_lost_packets`: with 20 packets in a row removed, no crash, and at least one picture is cut or its number missing.
  - `test_drone_restart`: the live file, a 5 s pause, then the live file again with numbers starting over; pictures come again within 1 s.
  - `test_garbage`: 10,000 random bodies of 0–1600 bytes, address checker on, no crash.
- [ ] **Step 3:** Run `python3 -m unittest tests.test_video`. Expected: errors, no `videotest`.
- [ ] **Step 4:** Implement, following `replay/main.cpp` (`session_gate`, `adaptive_gap` and `arrival_meta` all false). `build.sh` reads the mabur sources from `$MABUR` and `$MABUR_GROUND` and stops with a clear message if either is unset.
- [ ] **Step 5:** Run again. Expected: all pass.

### Task 2: Which pictures may be shown

**Files:** Create `native/gate.c`, `native/gate.h`; test in `tests/test_video.py`.

**Interfaces — produces:**

```c
typedef struct { int open, last_number; long shown, held; } gate;
int gate_pass(gate *, const picture *);   /* 1: give it to the decoder */
```

Rules: closed at the start; a whole key picture opens it; a cut picture or a gap in `number` closes it; a repeated or older number is held without closing it. `number` wraps at 65,536.

- [ ] **Step 1:** Write failing tests for each rule, the wrap (65535 then 0 passes), a cut key picture (stays closed), and `test_keyframes_gate`: from recording 2 the first picture passed is a key, and `ffmpeg -v error` decodes what was passed with no message.
- [ ] **Step 2:** Run and see them fail; implement; run again. Expected: all pass.

### Task 3: The screen

**Files:** Create `native/screen.c`, `native/screen.h`, `tests/test_screen.py`, `tests/fake_hal.c`.

**Interfaces — produces:**

```c
typedef struct { long submitted, decoded, shown, errors; } screen_stats;
int screen_open(int width, int height, const volatile sig_atomic_t *stop); /* 0, or -1 with a message */
int screen_picture(const uint8_t *data, int bytes, uint64_t pts_us);       /* 0, or -1 */
int screen_back_pressed(void);
screen_stats screen_get_stats(void);
void screen_close(void);   /* the decoder's own memory stays until the program ends */
```

Adapted from Falcon's `falcon_video_hw.c`, `falcon_gui_lease.c`, `falcon_key.c` and `falcon_h265_sps.c`, keeping their licence headers. Changes from Falcon:

- The lock uses `LOCK_EX | LOCK_NB`. If taken: `another program has the screen`.
- The plane is retried every 200 ms, up to 25 s, stopping early on `*stop` (as OpenOFDM does).
- 8 picture buffers. No reopening of the decoder: a stall of 400 ms is an error and the program ends.
- Size must be 1920x1080, read from the stream; anything else is refused before the plane is taken.

`fake_hal.c` builds stand-ins for `libduml_hal.so` and `libduml_vcodec.so` that log each call, so the real loading code is tested.

- [ ] **Step 1:** Write failing tests against the stand-ins:
  - `test_order`: lock, `gui_hidden` seen, plane 4, blending, decoder; on close the plane, then the lock.
  - `test_screen_taken`: returns −1 in under 1 s and no HAL call was made.
  - `test_plane_busy_then_free` (free after 1 s: opens) and `test_plane_busy_stop` (ends within 0.5 s of `*stop`).
  - `test_no_answer_from_menu`: no `gui_hidden` file; −1 after about 1 s, lock file gone.
  - `test_killed`: after `SIGKILL` another program can take the lock at once.
  - `test_wrong_size`, `test_decoder_stall`, `test_back_key`.
- [ ] **Step 2:** Run and see them fail; implement; run again, also with the address and thread checkers. Expected: all pass, no reports.
- [ ] **Step 3:** Build with the NDK. Expected: `llvm-readelf -d` lists only `libc.so`, `libdl.so`, `libm.so`.

### Task 4: The radio without a screen

**Files:** Create `native/radio.patch`, `tests/test_radio_patch.py`; modify `native/build.sh`.

**Interfaces — produces:** program `radio`, started as `radio --iq-capture -f 5806 --gain -18 --hook HOOK` with `LIVEVIDEO_NO_SCREEN=1` and `TG_RUN_DIR` set to our own folder; and `radio stock`, which restores DJI's radio firmware (already in OpenOFDM).

The patch changes `view/iq_capture.c` only: with `LIVEVIDEO_NO_SCREEN` set, `draw_iq_dashboard` returns at once and `iq_key_thread` is not started (UP and DOWN would change the channel). `HOOK` is the `radio_hook.bin` of the installed OpenOFDM 0.2.4, unchanged.

- [ ] **Step 1:** Write failing tests: the patch applies cleanly to the pinned source; it changes one file and at most 10 lines; `view/load.c` and `view/radio.c` are identical to the original.
- [ ] **Step 2:** Make the patch and build with the flags from OpenOFDM's `mod.json`. Expected: tests pass and the program builds for the goggles.
- [ ] **Step 3:** Read every use of `TG_RUN_DIR`, `TG_RUN_ROOT` and `view.lock` in the code paths used, and list in `docs/trials.md` each file the program writes. Expected: all are in our folder or are OpenOFDM's normal status files.

### Task 5: The supervisor

**Files:** Create `native/supervise.c`, `native/supervise.h`, `tests/test_supervise.py`.

**Interfaces — produces:**

```c
typedef struct { char **radio, **picture, **restore; int seconds; const char *temperature; } run_plan; /* radio NULL: no radio */
int supervise(const run_plan *);   /* 0: ended normally and everything handed back */
```

How the screen and radio are handed back:

| What happens | What the supervisor does |
|---|---|
| BACK, time is up, 82 °C, Ctrl-C, or the USB cable pulled | `SIGTERM` to the picture (2 s, then `SIGKILL`), then to the radio (45 s, then `SIGKILL` and `restore`) |
| The picture crashes or gives no sign of life for 3 s | The same. Its end frees the screen lock and the plane, and DJI's menu returns |
| The radio program crashes | Stops the picture, then runs `restore` |
| `restore` fails | Tries once more, then prints `RADIO NOT RESTORED: switch the goggles off and on` |
| The supervisor itself is killed | Both children get `SIGTERM` from the kernel (`PR_SET_PDEATHSIG`); the radio program restores the radio on its way out |
| All of it fails | Everything is in RAM: switching the goggles off and on brings DJI's software back |

The screen goes first, so the user is never left with a frozen picture while the radio takes up to 20 s to restore.

- [ ] **Step 1:** Write one failing test for each row but the last, with small shell scripts as children, checking the order of events, that no child is left running, and the exit code.
- [ ] **Step 2:** Run in the Linux container (it needs `PR_SET_PDEATHSIG`) and see them fail; implement; run again. Expected: all pass, 100 times in a row.

### Task 6: The whole program on the Mac

**Files:** Create `native/livevideo.c`, `native/stream.c`, `native/stream.h`, `trial.sh`, `docs/trials.md`; modify `native/rxlive.c` (uses `stream.c`), `native/build.sh`; test in `tests/test_live.py`.

**Interfaces — consumes:** everything above and `pool.h`. **Produces:**

- `livevideo clip FILE.h265 [-t S]`: a recorded clip in a loop, no radio.
- `livevideo packets FILE [-t S]`: recorded packets at their true speed, no radio.
- `livevideo live [-t S] [-n]`: the real thing; `-n` leaves the screen alone.

Once a second it prints samples taken, packets good/bad/missing, pictures whole/held/shown, delay from the last sample of a picture to its hand-over to the decoder, cores, free memory and temperature.

- [ ] **Step 1:** Write failing tests with the existing IQ stand-in and the HAL stand-ins:
  - `test_live_to_screen`: recording 2 at true speed; the pictures handed over equal those `videotest` and the gate give.
  - `test_drone_off_and_on`: 5 s without a signal, then the signal again; pictures resume at the next key.
  - `test_low_memory`: refuses below 60 MB, before anything is opened.
  - `test_full_load`: packets made with `tests/ht_tx.py` filling 65% of the time; nothing dropped on the Mac, and the cost per second is recorded in `docs/trials.md`.
- [ ] **Step 2:** Run and see them fail; implement; run the whole suite. Expected: all pass, `rxlive` tests included.
- [ ] **Step 3:** Estimate the goggles' load at 65% on air from `test_full_load` and the 20 s live test (0.48 cores demodulating, 0.15 error correction at about 33%). Write it in `docs/trials.md`. If the total is above 3.6 of 4 cores, tell the user before any trial.
- [ ] **Step 4:** `trial.sh` copies to `/tmp/livevideo`, runs, fetches the log and always removes its own files by name. Test it with a stand-in `adb`.

### Task 7: Trials on the goggles

Each trial is one question to the user, and starts only after a yes. Stop at the first failure, and go back to the Mac.

| Trial | What runs | Touches | Passes if |
|---|---|---|---|
| 1. Clip | `livevideo clip`, 20 s. OpenOFDM closed. | Screen | The recorded picture is seen; DJI's menu is back afterwards, by itself and with BACK |
| 2. Crash | The same, with the picture child killed after 5 s | Screen | DJI's menu is back within 5 s |
| 3. Radio | `livevideo live -n`, 20 s, drone on channel 161 | Radio | Packets as in the last live test; DJI's radio restored (USB device `2ca3:1020` back, log says so) |
| 4. **Live picture** | `livevideo live`, 20 s then 120 s, drone also with `gop_s = 1.0` | Both | Live video for 120 s, nothing dropped, under 82 °C |
| 5. Full rate | Trial 4 with `[low_power] enable = false` on the drone | Both | Nothing dropped at about 30 pictures/s; otherwise the decoder must become faster first |

Before Trial 1, the user closes OpenOFDM with BACK. For Trials 3–5 the drone's settings are backed up, changed, put back and compared, as before. Trial 5 makes the drone transmit at full rate on the bench, so it needs airflow.

After Trial 5, decide with the user:

- **Channel for good.** Of the drone's set, 144 (5720 MHz), 136 (5680) and 112 (5560) are in the radio's range; 64 (5320) is not. The drone must be kept from parking on 64.
- **`gop_s` for good.** It costs some picture quality, and is needed whenever the goggles are the only receiver.
- Installing it as a mod, and asking mabur's author about a licence.
