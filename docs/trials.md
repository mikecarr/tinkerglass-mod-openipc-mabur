# Trials on the goggles

Every trial needs the user's yes first. Bench only: propellers off, no DJI aircraft in use, OpenOFDM closed with BACK, the Analog mod closed. Switching the
goggles off and on undoes everything.

Build: `native/build-goggles.sh BUILD livevideo radio`. Then, with `VIDEO` = `tests/data/first-clip.h265`:

| Trial | Command |
|---|---|
| 1 Clip | `./trial.sh BUILD LOGS/1 "./livevideo clip first-clip.h265 -t 20" VIDEO`; then again with BACK pressed after about 10 s |
| 2 Crash | `./trial.sh BUILD LOGS/2 './livevideo clip first-clip.h265 -t 20 & sleep 5; for p in $(pidof livevideo); do [ $p = $! ] || kill -9 $p; done; wait $!' VIDEO` |
| 3 Radio | `./trial.sh BUILD LOGS/3 "./livevideo live -n -t 20"`, drone on channel 161 |
| 4 Live picture | `./trial.sh BUILD LOGS/4 "./livevideo live -t 20"`, then `-t 120`; drone also with `gop_s = 1.0` |
| 5 Full rate | as 4 with `-t 60`; drone also with `[low_power] enable = false` |

## USB Wi-Fi card

The goggles power an RTL8812AU on an OTG cable (tried on 2026-12-31: 30 s of listening near the
drone, 4,114 packets, 4 missing, 352 pictures, none damaged; the drone was unchanged, so none of them was a key picture). The computer cannot be
connected at the same time, so `card.sh` starts a program that goes on without it. Bench only, as above; antennas on the card; unplug it if it gets hot.

Build: `DEVOURER=... LIBUSB=... native/build-goggles.sh BUILD card`, with the sources of [devourer](https://github.com/gilankpam/devourer) (at the
commit mabur uses) and [libusb](https://libusb.info).

1. Drone on, on its usual channels. `./card.sh start BUILD "-t 30"`
2. Within two minutes: computer off, card on. Wait 50 s, then card off, computer on.
3. `./card.sh fetch LOGS`

`card` only receives. It looks for the drone on 144, 136, 112 and 64 (or `-c`), then counts its packets. `missing` should be near 0. `packets` in the
log folder can be played with `livevideo packets`; it is a recording of your home, so keep it out of the repository.

### Both ways

Tried on 2026-12-31, on the bench with `-t 30 -P 10`, drone disarmed: linked within a second, 30 pictures a second, 872 of 900 shown, 2 damaged, no
decoder errors, OSD, 49 degrees. The drone heard 574 of 579 feedback messages. The speed went between MCS0 and MCS2. Once the video stood still for
0.85 s, about 2 s after it began (cause not known), and once it waited about 0.2 s for a new key picture. Not measured: load, delay, range.
Since then the OSD (a file on the goggles' flash memory) and the once-a-second report have their own thread, so neither can hold up the video.

Second run the same day, to last 60 s, but the card was unplugged after 43 s: 30 pictures a second, 1265 of 1288 shown, 2 damaged, up to MCS5, 49 to
50 degrees. The long pause did not come back: at most 0.27 s, waiting for a key picture after one was lost. The slowest OSD took 0.13 s, which no longer
holds up the video. Load: `livevideo` 0.04 cores, `link` 0.10, all programs mostly 0.9 to 2.0 of 4 (one-way, with the goggles' own radio: 3.25).

Third run, 2026-12-31, with `[low_power] enable = false` on the drone (put back afterwards), `-t 60 -P 10`: **60 pictures a second** for the whole
60 s, 3566 of 3596 shown, 6 damaged, no decoder errors, longest pause 0.15 s, 50 degrees. The drone chose up to 18.3 Mbit/s at MCS5. Load: `link` 0.66
cores, `livevideo` 0.09, everything mostly 1.5 to 2.6 of 4, 2.85 in the worst second. One OSD took up to 0.11 s and one report up to 0.18 s.

Fourth run, 2026-12-31, as the third but 120 s, with `openipc.toml` on the SD card and recording to it: 60 pictures a second all the time, 7134 of 7188
shown, 14 damaged, no decoder errors, longest pause 0.21 s, 49 to 50 degrees, at least 76 MB of memory free. The recording has 7157 pictures; the slowest
write took 63 ms. `livevideo` 0.15 cores with it, all programs 3.10 of 4 in the worst second. The goggles had the SD card back 0.7 s after the cable
to the computer was pulled.

### From the goggles' menu

`mod/` is the same as a tinkerglass mod, so that neither a computer nor changing cables is needed. To pack it:

    native/build-goggles.sh BUILD_FOLDER livevideo link
    mod/pack.sh BUILD_FOLDER openipc-mod.zip

tinkerglass installs the ZIP, after its setting for untrusted mods, and removes it again. In its console: Mods, OpenIPC, Watch. It asks for the card until that is in,
and starts then, with the settings from the SD card (without `seconds` there, or with `seconds = 0`, it lasts
until BACK; the stop at 82 °C and the one after 30 s without a temperature stay). A message says what it waits for or why it ended.
While the video is on, a small module in DJI's menu program (`mod/awake.c`) holds off the screensaver, which would cover the video.
It also hides what DJI's menu shows about a DJI aircraft (`mod/clean.c`): "Connecting to", "Connection failed", and the aircraft's battery, link and SD card.
Other messages, the goggles' battery and the space on their SD card stay. All comes back when the video ends. This has not been tried on the goggles yet.
The logs of the last two runs are in `OPENIPC` on the SD card: `log.txt` and `log-before.txt`.

The programs are copied to `/tmp/openipc`, in memory, and removed at the end.

Pack it with the tinkerglass version that the goggles have (`tg status`): the version in `$TINKERGLASS` counts. A temporary installation may have 11 MB with all
mods together, so OpenOFDM (8 MB) had to be left out of it.

Tried on 31 December 2026 with tinkerglass 0.5.0-dev-965db8e0, the drone in its low power mode (30 pictures a second), both runs ended with BACK:

| Run | Seconds | Shown | Damaged | Longest pause | Temperature | Least free memory |
|---|---|---|---|---|---|---|
| 1 | 54 | 1602 of 1628 | 3 | 0.10 s | 50 °C | 75 MB |
| 2, with the card left in | 77 | 2271 of 2301 | 3 | 0.31 s | 50 °C | 78 MB |

No decoder errors, both recordings play to the end, and nothing was left in `/tmp`. These runs still had a limit of 2 minutes.

Then without a limit, ended with BACK after 9.7 minutes, drone disarmed: 17334 of 17490 pictures shown, 8 damaged, no decoder errors, never searching for the
drone, longest pause 0.37 s, 51 to 52 degrees, at least 70 MB of memory free. One update of the OSD took 1.2 s; the video went on meanwhile. The recording has
17354 pictures. The module held off the screensaver from the start of the video to its end, and DJI's menu program did not restart. Not seen yet on the
goggles: the end after a set time, and the messages for trouble.

### Settings on the SD card

`livevideo card` looks for a folder `OPENIPC` on the goggles' SD card. While the goggles are connected to a
computer they lend it the SD card (eject it there before pulling the cable), so the program waits until they have it back. Every file is optional, and is read once, then:

| File | What for |
|---|---|
| `openipc.toml` | channel, transmit power, seconds, and recording or not; [an example](../sdcard/openipc.toml). Options given at the start (`-c`, `-P`, `-t`, `-R`) go first: leave them out to use the file |
| `maburgs.toml` | mabur-ground's settings, from `gs/bundle/maburgs.default.toml` there. Its channels, relays and outputs have no effect here. `symbol_size` and the `[msp]` window must be the drone's. No 40 MHz |
| `mabur.key` | the pairing key, the same file as the drone's `/etc/mabur.key`: one line of 32 hexadecimal characters. Without it, mabur's own key |

With a mistake in one of the first two, the normal settings are used instead and the log tells why. With a mistake in the key, or in a `maburgs.toml` that has a
key of its own, nothing is sent: mabur's own key is known to everybody and must not replace another one unnoticed. Whoever has the card can read the key.
The drone's own `/etc/mabur.toml` stays on the drone. On the goggles only `openipc.toml` has been tried yet.

### Recording

`livevideo card` records the video as it arrives, without the OSD, to `OPENIPC/record-0000.mp4` and so on: always a new file, with the folder made if need
be. It ends with the run. At 18 Mbit/s a minute takes about 140 MB. `-R`, or `record = false` in `openipc.toml`, turns it off.

- What was recorded up to a second before a crash or power loss should play: it is written and sent to the card once a second.
- Pictures that were damaged, or need a lost one, are left out: the picture stands still there.
- With less than 200 MB free, or when the card is more than 5 s behind, only the recording ends.
- The log's line `recorded:` tells the file, its pictures, the slowest write and how much was waiting at most; `no recording:` tells why there is none.

The goggles' **Record button**, and Record in DJI's shortcut bar, work only when started from the menu. They start and stop DJI's own recorder,
which films what the goggles show, with the OSD, and with DJI's own signs and menus; the file is DJI's usual `DJI_nnnn.MOV`. The OSD says REC meanwhile, unless it is full or
turned off with `-O`; that will be in the recording as well. It ends with the video at the latest. The recording above goes on beside it, unless turned off
with `record = false`. The setting **Recording** in the goggles' menu chooses between them: OpenIPC (normal), DJI, Both or Off. `record = false` on the SD card
turns the OpenIPC one off whatever the menu says. The way to DJI's recorder is from tinkerglass's Analog mod (`mod/record.c`). Tried once
on the goggles, from the shortcut bar, beside the OpenIPC recording: 38.3 s between the two presses gave a file of 38.32 s, 1920x1080 at 50 pictures a second,
76 MB, without errors. The video went on meanwhile (1622 of 1652 shown, longest pause 0.27 s, 51 to 52 degrees, at least 63 MB of memory free). A Record button
on the goggles themselves has not been tried.

Recorded on the goggles for 120 s (fourth run below): 196 MB, and it plays.

The last line tells the longest times: `pause_ms` between two pictures given to the decoder, `decoder_ms` in one call of it, `osd_ms` for one OSD and
`report_ms` for one report. If `osd_ms` or `report_ms` is large and `pause_ms` is not, that was the cause. `waiting for a key picture` says why the picture
stood still: which picture was damaged, or which numbers are missing. `busiest` counts from the first picture on.

With `livevideo card` the card also **sends**: the drone gets feedback, so it can use higher speeds and all its pictures, and sends a key picture when
one is needed. `link` does this with mabur-ground's own engine. Unlike mabur-ground it changes no settings on the drone: it stays on one channel,
and lets nothing out but search, feedback and requests for repeats (`blocked` counts the rest: mabur-ground would set the drone's channel width to
its own). The drone does change its speed and picture rate while it is linked. If the card does not confirm the transmit power, nothing is sent.

Build: with `MABUR`, `MABUR_GROUND`, `DEVOURER` and `LIBUSB` set, `native/build-goggles.sh BUILD livevideo link`. Do not pass `link` on: it contains
mabur's code.

1. Antennas on the card. Drone on, on channel 64 (or `-c`). `./card.sh both BUILD "-t 30 -P 10 -W 120"`. `-P` is the transmit power, 0 to 63 in steps
   of about 0.5 dB; start low.
2. Within two minutes: computer off, card on. The video should come by itself; it ends after 30 s, or with BACK.
3. Card off, computer on. `./card.sh fetch LOGS`

The log's `link` lines should say `linked`, and how many of our messages the drone heard. `WRONG KEY`: the drone has its own `/etc/mabur.key`; give the
same one with `key_file` in `maburgs.toml`. `OTHER VERSION`: build with the mabur version that is on the drone.

## The goggles' own transmitter, with the amplifiers off

Whether the radio can play a Wi-Fi packet at all: it goes out of the transmitter and back into the receiver inside the chip, and nothing is
meant to leave the goggles. No drone and no card are needed. OpenIPC must be closed; DJI's own video is away for about half a minute.

```
FPVOS=... TINKERGLASS=... sh native/build-goggles.sh BUILD loop
python3 loopback.py make TXTEST 20 wave20 FRAME...        # and the same with 24
./loop.sh BUILD LOGS wave20:20000:4 wave24:24000:4
python3 loopback.py check LOGS/out.1 FRAME...
```

On 2027-01-01 four of mabur's replies came back whole at 20 and at 24 million samples a second, with the lowest and the highest gain; the error was 16 to
20 dB below the signal. That says nothing yet about the amplifiers, the range, or sending while receiving.

If it says that DJI's radio is not back, restart the goggles: the other firmware is only in the radio's memory.

### On the air

The first packets from the goggles themselves, heard by the USB Wi-Fi card on the computer. **This transmits**: at 5805 MHz (channel 161), with -4 dBm,
the least that DJI's calibration has, about 0.1 ms a packet. Check first that this is allowed where you are. `card` can be built for a Mac too, with Homebrew's libusb.

First run, 2027-01-01, on a busy channel: of 30 packets (three kinds of reply, 10 times each) the card heard 28 whole.

```
python3 loopback.py single TXTEST one FRAME
./card -c 161 -t 90 -o heard &                            # with the card in the computer
./loop.sh send BUILD LOGS 0 one                           # sends nothing: shows the power and the temperatures
./loop.sh send BUILD LOGS 10 one
python3 loopback.py heard heard FRAME
```

### Receiving and sending in turns

`both` receives with our own firmware instead of OpenOFDM's: one antenna at 22.4 million samples a second, without a gap. With packets it also
**transmits**, as above, each time the drone has been quiet for 3 ms, 30 at most. No video yet. In fpvOS's simulator of the chip nothing was lost
in 0.85 s, and bursts were within a microsecond of their time; that simulator does not know how fast the real chip copies and
what the receiver hears while the transmitter is on.

Tried on the goggles on 2027-01-01, receiving only, 20 s: 2313 packets whole, 1265 missing, 2.9% of the samples lost. 93% came whole in the first 10 s,
then fewer and fewer. Two more runs the same day with fixed gains found why. The receiving
thread ran late: with real-time priority nothing was lost. And the radio adds a constant to its samples that changes with the gain and with time, up to
half as large as the signal: of 16 ms recorded with gain 32, no packet of 6 could be read, and all 6 without the constant. `both` removes it now. The next run
crashed after 10 s, and the goggles had to be restarted: more than 32 packets in a row that cannot be decoded upset the decoders' queue (`pool.c`). That is
fixed, and the run after that did not crash, but 71% of the samples were skipped: without the constant, `rx.c` measured quiet noise far too low and searched
all the time. That is fixed too, with about a sixth of the work in quiet parts on a computer. With it, 3098 packets came whole, 8 damaged and 500 not at all in 20 s: 500 of 500 in the
first 3 s, and later hardly any missing but when the finder was behind, 8% of the time. A steady gain (`both` chooses it
itself now; the radio is overdriven from about 1800) and priority for the decoder did not help. 200 ms kept from such a moment showed why: samples go to
the decoder in 8 bits with a changing scale, and noise below one step measures as half a step. Measured on the finer scale, it made all noise on the coarser one
seem a signal for the next 0.2 s. With that fixed, the same 200 ms are searched 7% of the time, not 100%, with the same packets found. The run with that, 20 s:
**3591 packets whole, none damaged, 11 missing**, nothing lost or skipped, 0.24 cores for finding packets and 0.57 for decoding them.

Then, the same day, twice with 30 packets of feedback, 20 s each: all were sent, and the drone's status messages said it heard 10 and 16. What was
received around each packet of the second run (`out.1`) shows that 14 met a packet of the drone's, which hears nothing while it sends, and that the drone heard
all of the other 16. `both` had taken packets it could not read for silence; it now waits until all that is nearly as loud is quiet. In the second run 790 of the drone's packets came damaged, also after the last of ours: the radio's path changed within
the 1.8 ms of a packet, and the receiver measured it only at a packet's beginning. Now it follows the path through packets with STBC, which the drone's are; that
saves 11 of the 27 damaged ones in `out.1`, and 14 of the other 16 are packets we sent over.

A third run with both changes: **the drone heard 29 of 30, none met another packet**, and 6 of the drone's packets came damaged. Demodulating took 0.54 cores.
In the first 6 s others used the channel too, the finder fell behind, and about 230 of the drone's packets were missed; in the 14 s after that, 4.

```
./loop.sh both BUILD LOGS 20                              # with the drone on channel 161: only receives
./loop.sh both BUILD LOGS 20:24,28,32,36,40                # five gains in turn, 2 dB a step, more is less gain
./loop.sh both BUILD LOGS 20 one
```

### mabur's own link with the goggles' radio

`livevideo own` is `livevideo card` without the card: mabur-ground's link engine (`link.cpp`), but its messages go out between the drone's pictures as above,
and the drone's packets come from our own receiver. The drone has to be on channel 161. It may only be asked for MCS 0 and 1, which are what the receiver reads.
`link_own` gives the radio back to DJI's software when it ends; if it crashes, `livevideo` does so with `link_own stock`.

First run on the goggles (2027-01-01, 20 s, near the drone, which was not armed): **linked within the first second, the drone heard 357 of 381 messages**, 575
of 600 pictures shown, 4 damaged, about 30 a second, with OSD. mabur changed between its two slowest speeds by itself. All of the 415 packets went out in time.
Load: `link_own` 1.96 cores, all programs mostly 2.4 to 3.2 of 4, at most 3.66 at the start; 80 MB of memory free, 46 °C. So there is little room for 60 a second.

Second run (20 s), after making the preparation of the samples 12 times faster (`air.c`): the drone heard 359 of 380, 581 of 600 pictures shown, 1 damaged.
`link_own` used 1.68 cores instead of 1.96: taking the samples from USB 0.58, decoding 0.82 (demodulating 0.47, error correction 0.16, resampling 0.10, finding
0.09), the rest, mostly mabur's link engine, 0.28. All programs 1.9 to 3.2 of 4. At 60 pictures a second decoding takes about twice as much, so nearly all 4 cores
would be in use: too tight.

Third run, 74 s, ended with BACK and watched in the goggles: 2175 of 2216 pictures shown, 9 damaged, none after the first 37 s; the drone heard 1293 of 1415 (91%).
`link_own` used 1.65 cores, all programs mostly 2.5 to 3, 90 MB stayed free, 50 C all the time.

The goggles' menu entry can start this mode since then ("Radio" in its settings, which is "Goggles" unless changed). Tried twice in a temporary installation,
without a computer: pictures 3 to 4 s after opening it, both runs recorded to the SD card.

| | 17 s | 27 s, DJI's recorder on for 20 s of it |
|---|---|---|
| Pictures shown | 453 of 487, 6 damaged | 547 of 691, 15 damaged |
| Longest pause | 0.1 s | 1.05 s; 0.18 s of the radio's samples were skipped |
| `link_own` / `dji_media_serve` / all | 1.8 / 0.6 / up to 4.0 cores | 2.05 / 0.6 / 3.5 to 3.9 cores |

So there is no room for DJI's recorder next to the decoder yet. In the first run `dji_media_serve` was as busy without recording: with an SD card in, DJI's
menu asks it once a second for its last clip. `mod/clip.c` answers that from memory now while the video is on.

Third run from the menu, 2027-01-01, with that, the lines about the link, and only our own recording: 48 s of video, 1388 of 1436 pictures shown, 2 damaged, longest
pause 0.17 s, no samples lost or skipped; the drone heard 92% of what we sent. `link_own` 1.75, `dji_media_serve` 0.18, all programs 2.8 cores on average and
at most 3.2 (twice before: up to 4.0); 72 MB free, 50 C. All 1432 recorded pictures can be read.

Not tried: longer runs, range, an armed drone (60 a second).

On a computer, with a drone simulated on the air (`tests/fake_air.cpp`):

| Pictures a second | Our messages that the drone heard | Damaged pictures |
| --- | --- | --- |
| 30 | about 9 of 10 | 0 of 185 |
| 60 | about 6 of 10, 12 a second: the pauses are too short to wait for a sure one | 0 of 357 |

```
./trial.sh BUILD LOGS "./livevideo own -t 20 -R"          # BUILD with link_own. This TRANSMITS
```

## What to look at

- Trial 2 is right when it says `the picture program failed` and `result 1`. `result 0` means that nothing crashed, so nothing was tested.
- BACK ends a run once DJI's menu is gone. While the radio is still loading, and with `-n`, only the time or Ctrl-C ends it.
- The temperature comes from DJI's log (`/blackbox/system/system.log`, the inputs of the fan's control). If the first lines say
  `no temperature to watch`, it cannot be read and the run ends after 30 s (plus the time for starting). Otherwise every line shows it.
- `busiest:` at the end lists the cores each program used, DJI's included. `interrupts` is the kernel's work for the USB radio and others.
- The OSD is drawn over the picture (`osd=` counts its updates). `live -O` leaves it out. It disappears after 5 s without data.
- BACK is ignored while tinkerglass says that its own menu is open (`display/ui_busy`). If BACK does nothing in trial 1, look there.
- After every trial: DJI's menu is back. After 3 to 5 also: `open_ofdm.log` says `restoring stock O4 radio firmware`, and the output has no
  `RADIO NOT RESTORED`.
- "damaged" and "held" pictures, "dropped" and "given up" must stay 0 after the first second, near the drone.

## What the programs write

`livevideo` locks `display/gui_hide` (screen) and `open_ofdm/view.lock` (radio) under `/data/tinkerglass/run`. For the OSD it writes
`display/overlay` there (about 7 MB, removed at the end) and locks `display/overlay.lock`, which stays, empty. It reads DJI's log.

`radio` is OpenOFDM's program and does what its IQ stream page does:

- in `/tmp/livevideo`: `open_ofdm.log`, `view.lock`, `status`, `ready`
- `/data/tinkerglass/run/open_ofdm/stream.sock`, removed at the end
- it stops DJI's radio service, loads its receive program into the radio's memory, and at the end resets the radio and starts the service again

## Load

With picture and OSD at 15 pictures a second: 1.21 cores for our program, 2.7 to 3.0 on average for everything, at most 3.46 of 4. So about
1.5 to 1.8 cores are used outside our program. The 2-minute run (2026-12-30, 50 to 52 °C, 1770
shown, 0 damaged) said by what: livevideo 1.12, radio 0.58, DJI's programs and log about 0.5, USB and other interrupts about 0.2. Since then the samples come through
shared memory (`native/ring.h`) instead of a socket, which on a computer took a quarter of the time; and on the goggles brought
the radio program from 0.58 to 0.37 cores. With that, at 30 pictures a second (30 s): livevideo 1.37, radio 0.38, 3.25 in the worst second. The
first line of a run says `shared memory` when it is used. What follows was estimated before all that.


Measured on the goggles on 2026-12-30 with the drone sending a third of the time: 1.13 cores for our program (0.48 demodulating, 0.15 error
correction), at most 3.00 of 4 cores with everything. Those two parts grow with the drone's time on air. At 65%, the most mabur allows
itself, they need about 0.6 cores more: **about 1.8 for us and 3.6 of 4 in all**. Not counted: rebuilding the video and feeding the decoder
(more), and OpenOFDM's page that is no longer drawn (less). That is at the limit the plan set (3.6), so trial 5 may well fail.
