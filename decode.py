#!/usr/bin/env python3
"""List the 802.11n packets in a goggles recording.

Example, mabur on channel 161 (5805 MHz) recorded on R5 (5806 MHz):
    python3 decode.py IQ_0001.iqp --offset-mhz -1
"""
import argparse

from ht import iqp, receiver

MABUR = bytes.fromhex("57427505d600")

args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
args.add_argument("recording")
args.add_argument("--offset-mhz", type=float, default=0.0, help="signal's frequency minus the recorded channel's")
args.add_argument("--start", type=float, default=0.0, help="seconds into the recording")
args.add_argument("--seconds", type=float, default=0.2)
args = args.parse_args()

samples = iqp.to_20msps(iqp.read(args.recording, args.start, args.seconds), args.offset_mhz * 1e6)
packets = receiver.receive(samples)
for p in packets:
    sender = p.psdu[10:16]
    print(f"{args.start * 1e3 + p.start / 20e3:9.3f} ms  MCS {p.mcs}  {p.length:5d} bytes  LDPC {p.ldpc:d}  STBC {p.stbc}  "
          f"{p.cfo_hz / 1e3:+7.1f} kHz  {'good' if p.fcs_ok else p.error or 'bad checksum'}"
          f"{'  ' + sender.hex(':') if p.fcs_ok else ''}{'  mabur' if p.fcs_ok and sender == MABUR else ''}")
good = [p for p in packets if p.fcs_ok]
print(f"{len(packets)} packets, {len(good)} good, {sum(p.psdu[10:16] == MABUR for p in good)} from mabur")
