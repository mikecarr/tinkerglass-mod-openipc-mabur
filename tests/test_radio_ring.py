"""OpenOFDM's own IQ server, patched, with a stand-in for the radio, and our receiver at the other end. Runs in a Linux container."""
import os
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from tests.test_live import frames, on_air, video

ROOT = Path(__file__).parent.parent
IMAGE = "mabur-hostbuild"
NEEDED = ("OPENOFDM", "TINKERGLASS", "TG_STREAM")


def ready():
    return all(os.environ.get(n) for n in NEEDED) and shutil.which("docker") and \
        subprocess.run(["docker", "image", "inspect", IMAGE], capture_output=True).returncode == 0


# The packets' contents alone: the ways start counting the time at different frames.
CONTENTS = """import hashlib, struct, sys
b, at, all, numbers = open(sys.argv[1], 'rb').read(), 0, hashlib.md5(), []
while at < len(b):
    n = struct.unpack_from('<H', b, at + 12)[0]
    number = struct.unpack_from('<H', b, at + 42)[0] >> 4
    if number: all.update(b[at + 20:at + 20 + n])  # the socket's way leaves out the first frame, and packet 0 with it
    numbers.append(number); at += 20 + n
print('packets:', all.hexdigest())
print('numbers:', numbers[:3], numbers[-2:], len(numbers))
"""

SCRIPT = r"""set -e
mkdir /tmp/w /tmp/w/sdk /tmp/run; cd /tmp/w
cp -r /o/view /o/gen /o/src /o/fw .
patch -s -p1 --fuzz=0 -i /p/native/radio.patch
cp /p/native/ring.h view/; cp /t/*.h /s/tg_stream.h sdk/
cc -O2 -std=gnu11 -w -D_GNU_SOURCE '-DTG_FILE_STREAM_SOCKET="stream.sock"' -Isdk -Igen -Iview view/iq_capture.c /p/tests/fake_radio.c -o radio -lpthread -lm
sh /p/native/build.sh /tmp/w/rxlive rxlive
export TG_RUN_DIR=/tmp/run TG_RUN_ROOT=/tmp/run LIVEVIDEO_NO_SCREEN=1 FAKE_FRAMES=/d/frames FAKE_PACE=700 FAKE_WAIT=/tmp/run/go
for way in ring socket; do
    rm -f /tmp/run/go
    if [ $way = ring ]; then exec 9<>/tmp/run/ring; rm /tmp/run/ring; export LIVEVIDEO_RING=9; else exec 9>&-; unset LIVEVIDEO_RING; fi
    ./radio & radio=$!
    sleep 1
    ./rxlive -t 2 -o /tmp/run/$way.out > /tmp/run/$way.txt & rx=$!
    sleep 0.7; touch /tmp/run/go
    wait $rx; kill $radio; wait $radio
    sed "s/^/$way: /" /tmp/run/$way.txt
    python3 -c "$CONTENTS" /tmp/run/$way.out
done
cat /tmp/run/open_ofdm.log 2>/dev/null | tail -5 >&2
"""


@unittest.skipUnless(ready(), "needs Docker, the image and the sources")
class RadioRing(unittest.TestCase):
    def test_the_patched_server_and_our_receiver(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("TEST_TMP")) as d:
            data = frames(on_air([video(n) for n in range(150)], gap=3000))
            (Path(d) / "frames").write_bytes(b"".join(struct.pack("<I", len(f)) + f for f in data))
            mounts = {ROOT: "/p", d: "/d", os.environ["OPENOFDM"]: "/o", Path(os.environ["TINKERGLASS"]) / "device/sdk": "/t",
                      os.environ["TG_STREAM"]: "/s"}
            done = subprocess.run(["docker", "run", "--rm", "--network", "none", "--cap-drop", "ALL"] +
                                  [x for a, b in mounts.items() for x in ("-v", f"{a}:{b}:ro")] +
                                  ["-e", "CONTENTS=" + CONTENTS, "--entrypoint", "sh", IMAGE, "-c", SCRIPT], capture_output=True, text=True, timeout=110)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("shared memory", done.stdout.split("socket:")[0])
        sums = re.findall(r"packets: (\w+)", done.stdout)
        self.assertEqual(sums[0], sums[1], done.stdout)
        for line, good in zip(re.findall(r"^\w+: (seconds=.*)", done.stdout, re.M), (150, 149), strict=True):
            got = {k: float(v) for k, v in re.findall(r"(\w+)=([\d.]+)", line)}
            self.assertEqual((got["good"], got["bad"], got["missing"], got["dropped"], got["radio_lost"]), (good, 0, 0, 0, 0), done.stdout)


if __name__ == "__main__":
    unittest.main()
