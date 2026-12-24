import re
from collections import Counter
from pathlib import Path

import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import DATA0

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


class LoadDevice(HighSpeedDevice):
    def check_timing(self):
        super().check_timing()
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
                                            ("test_hs_load", 11.1), ("test_hs_load_14", 0)],
                         ids=lambda value: value if isinstance(value, str) else f"clock+{value}ns")
def test_hs_load(build_dir, capfd, app, offset_ns):
    """High-speed packets without gaps, at the lowest thread speed supported,
    at three phases of the 16.7 ns USB clock, and with a scan of 14 slots."""
    xe = build_dir / f"bin/{app}.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock(offset_ns)
    device = LoadDevice(clock, address=5, script=SCRIPT)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        f"PASS: USB device completed {len(SCRIPT)} high-speed transactions",
        "PASS: high-speed packets with other threads busy",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "20000000"], timeout=1800)
