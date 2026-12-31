# OpenIPC on DJI Goggles 3

> [!WARNING]
> **NOT FLYABLE: SUPER EARLY BETA, READ FIRST**
>
> - **This is currently NOT FLYABLE.** Do not fly on this picture, not even a quad you do not care about: range, long runs,
>   and recovering after a lost signal have never been tested.
> - **Honest current state:** on the bench, close together, live `1080p` with the Betaflight OSD works from one OpenIPC drone running
>   [mabur](https://github.com/gilankpam) to **DJI Goggles 3** (`zv902`, firmware `01.00.1600`), at **15 pictures a second** for
>   2 minutes and at **30 pictures a second** for 30 seconds. Nothing else is validated: no other goggles, firmware, drone, video link (such as wfb-ng) or channel than 161.
> - **Active priority:** longer runs at 30 pictures a second, then range on the ground. The goggles' processor is up to 81 % busy at that
>   rate, so faster ones **may not work at all**.
> - **Temperature protection only partly tested:** the goggles read their temperature (50 to 52 °C in a 2-minute run), but stopping at
>   82 °C has only been tested on a computer. Stay with them, and stop
>   if they feel hot.
> - **Untested on any other drone:** the tests need changes to the drone's `/etc/mabur.toml`. Save the original first, and do not change a
>   quad you rely on without a recovery plan.
> - **No check for a DJI aircraft:** the program takes the goggles' own radio away from DJI's software. Unlike Falcon, it does **not** notice
>   when a DJI aircraft is connected or flying. **Never start it with one in use.**

Use it at your own risk: it may damage your goggles or drone or void their warranty. Not affiliated with, authorized, or endorsed by DJI,
OpenIPC, mabur, tinkerglass or Falcon.

The form of these warnings follows [Falcon for Tinkerglass](https://github.com/djedenn/Tinkerglass-Mod-Falcon). Its results and guarantees
are its own and do not apply here.

## Before every run

- **Propellers off.** Drone and goggles on the bench, with air around both: an OpenIPC drone gets hot without airflow.
- No DJI aircraft in use. OpenOFDM closed with BACK (it may open by itself when the goggles start), the Analog mod closed.
- You need to be allowed to transmit on the drone's channel where you are.
- BACK ends a run once the picture is up. If anything stays wrong, switch the goggles off and on: the programs are only in memory, and DJI's
  radio firmware is loaded afresh.

## What it does

The goggles' own radio receives the drone's 802.11n signal, without any extra receiver. `livevideo` decodes it, rebuilds the H.265 video, and
shows it through the goggles' hardware decoder, with the flight controller's OSD on top. It only receives and sends nothing to the drone.

That has a price: mabur encodes 60 pictures a second in two layers and leaves out the second one while no ground station answers. So 30
pictures a second is the most it sends to these goggles, at its lowest radio speed, and it cannot adapt to a bad link.

It is started from a computer over USB. It is not an installable mod, and it is not in the goggles' menu.

| Part | State |
|---|---|
| Live picture, 15 a second for 2 minutes, 30 a second for 30 seconds | Works on the goggles |
| Betaflight OSD | Works on the goggles |
| BACK, crash of the picture program, giving DJI's radio and screen back | Works on the goggles |
| Temperature from DJI's log | Reading works on the goggles; stopping at 82 °C tested on a computer only |
| More than 30 pictures a second, longer runs, range, flight | Not tested |

## What protects the goggles

- The programs run from `/tmp/livevideo`, which is in memory. Nothing is installed and `livevideo` writes nothing to `/system` or
  `/vendor`. Its locks and the OSD's picture are files in tinkerglass's own `/data/tinkerglass/run`.
- A second process watches the picture program and gives the screen and DJI's radio back when it ends, crashes or hangs.
- It stops at 82 °C, measured twice in a row. Without a temperature reading it stops after 30 s.
- It does not start with less than 60 MB of free memory, or while OpenOFDM or the Analog mod has the radio.

These lower the risk. They are no guarantee.

## Using it

- Trials on the goggles, and what to look at: [docs/trials.md](docs/trials.md)
- Build for the goggles: `native/build-goggles.sh`. Build for a computer: `native/build.sh`
- Tests: `python3 -m unittest`, with `MABUR`, `MABUR_GROUND`, `OPENOFDM`, `TINKERGLASS` and `TG_STREAM` set to those projects' folders

## What may be published

- Not here, as `.gitignore` keeps them out: a drone's settings (`.drone-backup/`), logs and pictures from runs (`results/`), and the
  recordings `tests/data/{first-clip.h265,keyframes.packets,live20s.packets}`. The tests that need those recordings fail without them.
- **No built programs.** `livevideo` contains code of mabur and mabur-ground, which had no licence when this was written. Their source is not
  in this repository: building needs your own copies. Ask their author before passing on anything built.

## Licence

AGPL-3.0-or-later, as tinkerglass, OpenOFDM and Falcon, of which parts are used here: see [LICENSE](LICENSE) and [NOTICE](NOTICE). The OSD
font is GPL-3.0 ([native/fonts/LICENSE-GPL3.txt](native/fonts/LICENSE-GPL3.txt)). mabur is not covered: see above.
