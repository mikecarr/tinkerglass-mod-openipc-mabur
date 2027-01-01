# OpenIPC on DJI Goggles 3

> [!WARNING]
> **NOT FLYABLE: SUPER EARLY BETA, READ FIRST**
>
> - **This is currently NOT FLYABLE.** Do not fly on this picture, not even a quad you do not care about: range, long runs,
>   and recovering after a lost signal have never been tested.
> - **Honest current state:** on the bench, close together, live `1080p` with the Betaflight OSD works from one OpenIPC drone running
>   [mabur](https://github.com/gilankpam) to **DJI Goggles 3** (`zv902`, firmware `01.00.1600`), in two ways:
>   - **both ways, with a USB Wi-Fi card** (RTL8812AU) on the goggles: **60 pictures a second** for 2 minutes, recorded to the SD card, channel 64, at low transmit power;
>   - **with the goggles' own radio, no extra hardware**: both ways, 30 pictures a second for up to 74 seconds, channel 161, at the lowest transmit power.
>
>   Nothing else is validated: no other goggles, firmware, drone, card, channel or video link (such as wfb-ng).
> - **Active priority:** longer runs with the card, then range on the ground.
> - **Temperature protection only partly tested:** the goggles read their temperature (50 to 52 °C in a 2-minute run), but stopping at
>   82 °C has only been tested on a computer. Stay with them, and stop
>   if they feel hot.
> - **Untested on any other drone:** the tests need changes to the drone's `/etc/mabur.toml`. Save the original first, and do not change a
>   quad you rely on without a recovery plan.
> - **The card transmits.** Never without its antennas. mabur's built-in pairing key is the same for everybody: with it, any ground station can
>   control the drone's link. Set your own key before leaving the bench.
> - **No check for a DJI aircraft:** without the card, the program takes the goggles' own radio away from DJI's software. Unlike Falcon, it does **not** notice
>   when a DJI aircraft is connected or flying. **Never start it with one in use.**

Use it at your own risk: it may damage your goggles or drone or void their warranty. Not affiliated with, authorized, or endorsed by DJI,
OpenIPC, mabur, tinkerglass or Falcon.

The form of these warnings follows [Falcon for Tinkerglass](https://github.com/djedenn/Tinkerglass-Mod-Falcon). Its results and guarantees
are its own and do not apply here.

![Betaflight OSD with the two lines about the link at the bottom left](docs/osd.png)

The OSD in the goggles, with their own radio, from their own recording on the bench. The background is blurred on purpose, which also left a few signs of the OSD rough. The two
lines at the bottom left are about the link, with the symbols of mabur's ground station. Above: channel, radio speed (MCS) and width with LDPC, share of the time
the drone sends, the drone's temperature, and how many of the goggles' messages the drone hears and how strongly (dBm). Below: video data rate in Mbit/s, picture size,
pictures a second, how unevenly they come (ms), packets lost before and after repair (%).

## Before every run

- **Propellers off.** Drone and goggles on the bench, with air around both: an OpenIPC drone gets hot without airflow.
- No DJI aircraft in use. OpenOFDM closed with BACK (it may open by itself when the goggles start), the Analog mod closed.
- You need to be allowed to transmit on the drone's channel where you are.
- BACK ends a run once the picture is up. If anything stays wrong, switch the goggles off and on: the programs are only in memory, and DJI's
  radio firmware is loaded afresh.

## What it does

`livevideo` shows the drone's H.265 video through the goggles' hardware decoder, with the flight controller's OSD on top. The video comes in one of
two ways.

**With a USB Wi-Fi card** in the goggles' USB-C port (`livevideo card`), the link works both ways. `link` runs mabur-ground's own link engine with
OpenIPC's card driver devourer, as mabur's ground station does; `maburgs` and `maburplay` themselves are not used. Unlike `maburgs`, it does not
change the drone's settings or channel, and sends only once the card has confirmed the transmit power.

**With the goggles' own radio** (`livevideo live`) no extra receiver is needed: `livevideo` decodes the drone's 802.11n signal itself. It only
receives and sends nothing to the drone. That has a price: mabur encodes 60 pictures a second in two layers and leaves out the second one while no ground station answers. So 30
pictures a second is the most it sends to these goggles, at its lowest radio speed, and it cannot adapt to a bad link.

It is started from a computer over USB. For both two-way modes there is also an entry for the goggles' menu, packed as a tinkerglass mod (`mod/`), which
needs no computer: it starts, says what it waits for or why it ended, and BACK stops it. Its setting "Radio" says whether it uses the goggles' own radio, which is
the normal one, or asks for the card. With the own radio it has been tried three times, for 17 to 48 seconds. With the card it has been tried on
the goggles, for 54 and 77 seconds, installed until the next restart only. Since then the limit of 2 minutes is gone for runs from the menu: 9.7 minutes at 30 pictures a second worked.

| Part | State |
|---|---|
| With the card: live picture, 60 a second for 2 minutes, both ways | Works on the goggles |
| With the card: recording to the SD card, without the OSD; settings from it | Works on the goggles |
| Own radio: live picture, 15 a second for 2 minutes, 30 a second for 30 seconds | Works on the goggles |
| Own radio, both ways (`livevideo own`): 30 a second for up to 74 seconds, the drone heard 91 to 94% of our messages | Worked on the goggles, three times |
| Betaflight OSD | Works on the goggles |
| Two lines about the link at the bottom left, with the symbols of mabur's ground station: channel, speed, airtime, drone temperature, messages heard by the drone; data rate, picture size, pictures a second, jitter, loss | Values tested on a computer; shown on the goggles, see the picture above |
| Entry in the goggles' menu (`mod/`) with the card: start, messages, BACK | Works on the goggles, in a temporary installation |
| The same with the own radio, and the Record button | Worked on the goggles three times, for 17 to 48 seconds; the Record button once. While DJI's recorder runs, all 4 cores are busy and about a fifth of the pictures is missing |
| BACK, crash of the picture program, giving DJI's radio and screen back | Works on the goggles |
| Temperature from DJI's log | Reading works on the goggles; stopping at 82 °C tested on a computer only |
| Longer runs, delay, range, flight | Not tested |

## What protects the goggles

- The programs run from `/tmp/livevideo` or, with the card, `/tmp/card`, which are in memory. Unless you install the menu's mod, nothing is installed, and `livevideo` writes nothing to `/system` or
  `/vendor`. Its locks and the OSD's picture are files in tinkerglass's own `/data/tinkerglass/run`.
- The menu's mod is installed and removed by tinkerglass. Its programs still run from memory, in `/tmp/openipc`.
- A second process watches the picture program and gives the screen and DJI's radio back when it ends, crashes or hangs.
- The menu's mod also has a small module inside DJI's menu program, which holds off the screensaver during the video
  and makes the Record button start DJI's recorder. If that program crashes, tinkerglass
  starts it again, and after three crashes in two minutes goes back to DJI's menu without mods. Holding off the screensaver was tried once,
  for 9.7 minutes, and Record in DJI's shortcut bar once, for 38 seconds.
- It stops at 82 °C, measured twice in a row. Without a temperature reading it stops after 30 s.
- It does not start with less than 60 MB of free memory, or while OpenOFDM or the Analog mod has the radio. With the own radio both ways also not while fpvOS or Raven has it, and from the menu not
  while a DJI aircraft is armed.

These lower the risk. They are no guarantee.

## Using it

- Trials on the goggles, and what to look at: [docs/trials.md](docs/trials.md)
- Build for the goggles: `native/build-goggles.sh`. Build for a computer: `native/build.sh`
- Pack the menu's mod: `mod/pack.sh`
- Tests: `python3 -m unittest`, with `MABUR`, `MABUR_GROUND`, `OPENOFDM`, `TINKERGLASS`, `TG_STREAM`, `DEVOURER` and `LIBUSB` set to those projects' folders

## Where things are

| Folder | What it is for |
|---|---|
| `native/` | The programs that run on the goggles, their test programs, and the build scripts. See below |
| `native/fonts/` | The Betaflight font for the OSD. The font of the lines about the link comes from mabur-ground when building (`native/stats_font.py`) |
| `ht/` | The first 802.11n decoder, in Python: slow, but easy to read. The tests compare the fast one in `native/` with it, and `decode.py` uses it |
| `replay/` | The first experiment that turned a recording into video, on a computer with mabur's receive code. `livevideo` does this now; its build on a computer still uses one header from here |
| `tests/` | The tests. The `fake_*` files stand in for the radio, the Wi-Fi card with a drone, and DJI's screen software, so no goggles are needed |
| `tests/data/` | Recordings and reference results for the tests; its README says where they come from |
| `docs/` | `trials.md`: how to run it on the goggles, and all results. `superpowers/plans/`: the first plan for live video, and the decisions made while building it |
| `mod/` | The entry for the goggles' menu: `start.c` is what it starts, `awake.c` holds off the screensaver and notes an armed DJI aircraft, `record.c` makes the Record button work, `clean.c` hides what DJI's menu says about a DJI aircraft, `clip.c` saves processor time that DJI's menu would use, `mod.json` describes it to tinkerglass, `pack.sh` packs it with the built programs |
| `sdcard/` | An example of the settings file for the goggles' SD card; what else can be there is in [docs/trials.md](docs/trials.md#settings-on-the-sd-card) |
| `notices/` | The copyright notices of the projects whose code is used here |

Two more exist only on the computer where the tests are run, and are not on GitHub: `results/` (logs and pictures) and `.drone-backup/` (a drone's
original settings).

In the main folder:

- `card.sh` starts a run with the USB Wi-Fi card, which goes on without the computer, and later fetches its log and cleans up
- `trial.sh` does a run with the goggles' own radio, with the computer connected
- `decode.py` lists the packets in a recording made with OpenOFDM on the goggles

The main parts of `native/`:

| Files | What they do |
|---|---|
| `livevideo.c` | The program that shows the video. It uses the next five |
| `tx.c` | Makes the Wi-Fi packets for replies to the drone, as samples. A start for a two-way link without the card. `txtest` tries it on a computer |
| `loop.c`, `send.c`, `both.c`, `turns.c`, `power.c`, `own.c`, `fpvos.patch` | `loop` plays such packets with the goggles' own transmitter and records them inside the radio's chip, with the amplifiers off. `send` sends a few of them at the lowest power: in the first run a Wi-Fi card heard 28 of 30. `both` receives the drone and sends between its pictures (`turns.c`); on the goggles the drone has heard 29 of 30 packets sent between its own (docs/trials.md). Built with the fpvOS mod's sources, whose firmware it puts into the radio's memory. `loop.sh` runs them, `loopback.py` makes the samples and checks what came back |
| `video.cpp`, `gate.c` | Put packets together to pictures, with mabur's receive code; hold back pictures the decoder could not use |
| `screen.c` | The goggles' hardware decoder and screen |
| `osd.c` | Draws the OSD |
| `supervise.c` | Watches the other programs and the temperature, and gives screen and radio back to DJI's software |
| `record.cpp` | Records the video to the SD card, with mabur's MP4 writer |
| `link.cpp`, `link_usb.cpp` | The two-way link through the USB Wi-Fi card |
| `link_own.cpp`, `radio.c`, `air.c`, `wave.c`, `no_scout/` | The same link with the goggles' own radio instead of the card (`livevideo own`), on channel 161 and with the lowest power only. Has run three times on the goggles, for up to 74 seconds at 30 pictures a second (docs/trials.md) |
| `card.c`, `card_usb.cpp` | A program that only listens with that card and counts packets |
| `stream.c`, `pool.c`, `frames.c`, `rx.c`, `ldpc.c` | Without the card: take the samples of the goggles' own radio and decode them to packets |
| `radio.patch` | The changes to OpenOFDM's program, which starts that radio |
| `build-goggles.sh`, `build.sh` | Build for the goggles, or for a computer |

## What may be published

- Not here, as `.gitignore` keeps them out: a drone's settings (`.drone-backup/`), pairing keys (`*.key`), logs and pictures from runs (`results/`), and the
  recordings `tests/data/{first-clip.h265,keyframes.packets,live20s.packets}`. The tests that need those recordings fail without them.
- **No built programs**, and so no packed mod. `livevideo` and `link` contain code of mabur and mabur-ground, which had no licence when this was written. Their source is not
  in this repository: building needs your own copies. Ask their author before passing on anything built.

## Licence

AGPL-3.0-or-later, as tinkerglass, OpenOFDM and Falcon, of which parts are used here: see [LICENSE](LICENSE) and [NOTICE](NOTICE). The OSD
font is GPL-3.0 ([native/fonts/LICENSE-GPL3.txt](native/fonts/LICENSE-GPL3.txt)). mabur is not covered: see above.
