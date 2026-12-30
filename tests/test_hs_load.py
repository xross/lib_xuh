import re
import sys
from collections import Counter
from pathlib import Path

import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, NAK
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import DATA0, IN, SOF, token

HEADER = (Path(__file__).parent / "test_hs_load/src/lengths.h").read_text()
BURST = int(re.search(r"#define LOAD_BURST (\d+)", HEADER).group(1))
LENGTHS = [int(n) for n in re.search(r"#define LOAD_LENGTHS (.*)", HEADER).group(1).split(",")]


def pattern(packet, length):
    """Payload matching expected() in test_hs_load/src/check.c"""
    return bytes((packet * 16 + i * 7 + (i >> 8)) & 0xff for i in range(length))


SCRIPT = [("out", 2, (DATA1 if packet & 1 else DATA0, b"\xff" * 512)) for packet in range(BURST)]
SCRIPT += [(kind, endpoint, (DATA1 if packet & 1 else DATA0, pattern(packet, length)))
           for kind, endpoint in (("out", 2), ("in", 4))
           for packet, length in enumerate(LENGTHS)]


# In the test_hs_load_interval build: interrupt IN endpoints, and the service
# interval of each in microframes. The device refuses each of their packets.
INTERVALS = {6: 1, 7: 2, 8: 4, 9: 8, 10: 16}


class LoadDevice(HighSpeedDevice):
    intervals = {}

    def receive(self, *args, **kwargs):
        """Keep the frame number of each start of frame"""
        packet = super().receive(*args, **kwargs)
        if packet[0] == SOF and len(packet) == 3:
            self.sof_frames.append(packet[1] | ((packet[2] & 7) << 8))
        return packet

    def host_ticks(self):
        """The tick number of the host for each microframe of this device.
        The host counts eight ticks to a frame, and a start of frame has the
        frame number: the first microframe with a new frame number is tick 0
        of that frame."""
        frames = self.sof_frames
        change = next(i for i in range(1, len(frames)) if frames[i] != frames[i - 1])
        return [frames[change] * 8 + i - change for i in range(len(frames))]

    def next_token(self):
        """Answer NAK to the tokens of the interrupt endpoints, which are not
        in the script, and keep their times"""
        refused = {token(IN, self.address, endpoint): endpoint for endpoint in self.intervals}
        while True:
            packet = super().next_token()
            if packet not in refused:
                return packet
            self.interval_tokens.append((refused[packet],) + tuple(self.tokens.pop()))
            self.send(bytes((NAK,)))

    def check_intervals(self):
        """The interrupt slots were served at their intervals during the load"""
        ticks = len(self.sof_starts)
        host = self.host_ticks()
        for endpoint, interval in self.intervals.items():
            tried = [host[frame] for which, frame, _ in self.interval_tokens if which == endpoint]
            assert tried, f"No token for interrupt endpoint {endpoint}"
            # The first try is at once. After a refusal the slot sleeps until
            # the next tick whose number is a multiple of its interval: the
            # next try is in that tick, or later when other slots fill it,
            # but never sooner.
            for before, after in zip(tried, tried[1:]):
                wake = (before // interval + 1) * interval
                assert after >= wake, \
                    f"Endpoint {endpoint}, interval {interval}: tokens in ticks {before} and {after}"
            # With the load, a slot is not served many times less than that
            assert len(tried) >= (ticks - (tried[0] - host[0])) // interval // 2, \
                f"Endpoint {endpoint}, interval {interval}: only {len(tried)} tokens in {ticks} microframes"
        for endpoint, frame, offset in self.interval_tokens:
            assert offset <= 95_000, f"Late token for endpoint {endpoint} in microframe {frame}: SOF + {offset:.0f} ns"
        counts = Counter(endpoint for endpoint, _, _ in self.interval_tokens)
        print(f"Interrupt tokens in {ticks} microframes: {dict(sorted(counts.items()))}", file=sys.stderr)

    def check_timing(self):
        super().check_timing()
        if self.intervals:
            self.check_intervals()
        # Check actual token times at UTMI, not the host's scheduling decisions.
        burst = self.tokens[:BURST]
        counts = Counter(frame for frame, _ in burst)
        assert len(counts) > 1, "Burst did not cross a microframe boundary"
        assert max(counts.values()) >= 2, f"No back-to-back full packets: {counts}"
        assert max(offset for _, offset in burst) >= 75_000, "Burst did not exercise late starts"
        # Leave room for a full packet and timeout even at the end of the burst.
        for frame, offset in self.tokens:
            assert offset <= 95_000, f"Late token in microframe {frame}: SOF + {offset:.0f} ns"


@pytest.mark.parametrize("app, offset_ns", [("test_hs_load", 0), ("test_hs_load", 5.6),
                                            ("test_hs_load", 11.1), ("test_hs_load_14", 0),
                                            ("test_hs_load_interval", 0)],
                         ids=lambda value: value if isinstance(value, str) else f"clock+{value}ns")
def test_hs_load(build_dir, capfd, app, offset_ns):
    """High-speed packets without gaps, at the lowest thread speed supported,
    at three phases of the 16.7 ns USB clock, with a scan of 14 slots, and
    with five interrupt slots that sleep and wake meanwhile."""
    xe = build_dir / f"bin/{app}.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock(offset_ns)
    device = LoadDevice(clock, address=5, script=SCRIPT)
    device.interval_tokens = []
    device.sof_frames = []
    if app == "test_hs_load_interval":
        device.intervals = INTERVALS
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        f"PASS: USB device completed {len(SCRIPT)} high-speed transactions",
        "PASS: high-speed packets with other threads busy",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "20000000"], timeout=1800)
