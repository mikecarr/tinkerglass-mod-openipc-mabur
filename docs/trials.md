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
