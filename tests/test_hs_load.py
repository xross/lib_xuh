import re
from pathlib import Path

import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import DATA0

LENGTHS = [int(n) for n in re.search(r"#define LOAD_LENGTHS (.*)",
           (Path(__file__).parent / "test_hs_load/src/lengths.h").read_text()).group(1).split(",")]


def pattern(packet, length):
    """Payload matching expected() in test_hs_load/src/check.c"""
    return bytes((packet * 16 + i * 7 + (i >> 8)) & 0xff for i in range(length))


SCRIPT = [(kind, endpoint, (DATA1 if packet & 1 else DATA0, pattern(packet, length)))
          for kind, endpoint in (("out", 2), ("in", 4))
          for packet, length in enumerate(LENGTHS)]


@pytest.mark.parametrize("offset_ns", [0, 5.6, 11.1], ids=lambda offset_ns: f"clock+{offset_ns}ns")
def test_hs_load(build_dir, capfd, offset_ns):
    """High-speed packets without gaps, at the lowest thread speed supported,
    at three phases of the 16.7 ns USB clock."""
    xe = build_dir / "bin/test_hs_load.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock(offset_ns)
    device = HighSpeedDevice(clock, address=5, script=SCRIPT)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        f"PASS: USB device completed {len(SCRIPT)} high-speed transactions",
        "PASS: high-speed packets with other threads busy",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "20000000"], timeout=900)
