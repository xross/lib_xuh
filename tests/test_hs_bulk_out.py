import re
from pathlib import Path

import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_device import BulkOutDevice

LENGTHS = [int(n) for n in re.search(r"#define OUT_LENGTHS (.*)",
           (Path(__file__).parent / "test_hs_bulk_out/src/lengths.h").read_text()).group(1).split(",")]


def pattern(length):
    """Payload matching pattern() in test_hs_bulk_out/src/main.xc"""
    return bytes((length * 16 + i * 7) & 0xff for i in range(length))


def test_hs_bulk_out(build_dir, capfd):
    """High-speed OUT packets of every tail length, checked by the device peer."""
    xe = build_dir / "bin/test_hs_bulk_out.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = BulkOutDevice(clock, address=5, endpoint=2, payloads=[pattern(n) for n in LENGTHS])
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        f"PASS: USB device checked {len(LENGTHS)} OUT packets and their CRC16",
        "PASS: bulk OUT slot=1 endpoint=2 address=5, every tail length",
    ])
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "20000000"], timeout=1800)
