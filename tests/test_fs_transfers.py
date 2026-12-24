import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, NAK, STALL, FullSpeedDevice
from support.usb_packets import DATA0


def pattern(length, seed):
    """Payload matching pattern() in test_fs_transfers/src/check.c"""
    return bytes((seed + i * 7) & 0xff for i in range(length))


# One step for each host transaction, in the order check.c makes them
SCRIPT = [
    ("in", 4, NAK),                          # Retried in a later tick
    ("in", 4, (DATA0, pattern(7, 0x10))),
    ("in", 4, (DATA1, pattern(18, 0x20))),
    ("in", 4, (DATA1, bytes([0xee] * 18))),  # Repeated toggle: ACKed and dropped
    ("in", 4, (DATA0, pattern(5, 0x30), "bad-crc")),  # Not ACKed: sent again
    ("in", 4, (DATA0, pattern(5, 0x30))),
    ("in", 4, (DATA1, pattern(64, 0x40))),
    ("out", 2, (DATA0, pattern(13, 0x50))),
    ("out", 2, (DATA1, b"")),
    ("out", 2, (DATA0, pattern(6, 0x70))),
    ("in", 4, STALL),
    ("in", 4, None),                         # Silent: the host times out
]


def test_fs_transfers(build_dir, capfd):
    """The full-speed host loop against a full-speed device peer."""
    xe = build_dir / "bin/test_fs_transfers.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = FullSpeedDevice(clock, address=5, script=SCRIPT)
    # Lines from the host and the device peer interleave, so order is not
    # checked. "FULL speed dev detected!" is the attach message, as in
    # test_bulk_in.py; "XUH full-speed device" reports that no chirp came.
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "XUH full-speed device",
        "USB device: full-speed attach and reset complete",
        f"PASS: USB device completed {len(SCRIPT)} full-speed transactions",
        "PASS: full-speed IN tails, NAK, repeat, OUT tails, STALL and timeout",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "30000000"], timeout=1800)
