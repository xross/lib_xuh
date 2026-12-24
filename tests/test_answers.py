import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, NAK, STALL, FullSpeedDevice
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, data_packet

NYET = 0x96


def pattern(length, seed):
    """Payload matching test_answers/src/check.c"""
    return bytes((seed + i * 7) & 0xff for i in range(length))


# The device's answers, in the order check.c makes the transfers
SCRIPT = [
    ("in", 4, (DATA0, b"")),
    ("in", 4, NAK),
    ("in", 4, (DATA1, pattern(2, 0x10))),
    ("in", 4, (DATA1, pattern(2, 0x10))),               # Repeated: ACKed and dropped
    ("in", 4, (DATA0, pattern(18, 0x20))),
    ("in", 4, (DATA1, pattern(5, 0x30), "bad-crc")),    # Not ACKed: sent again
    ("in", 4, (DATA1, pattern(6, 0x30))),
    ("in", 4, (DATA0, pattern(6, 0x38), "bad-crc")),
    ("in", 4, (DATA0, pattern(6, 0x38))),
    ("in", 4, STALL),
    ("in", 4, (DATA1, pattern(5, 0x40))),
    ("in", 4, None),
    ("in", 4, (DATA0, pattern(9, 0x50))),
    ("in", 4, bytes((ACK,))),
    ("in", 4, (DATA1, pattern(7, 0x60))),
    ("out", 2, (DATA0, pattern(9, 0x70), NAK)),
    ("out", 2, (DATA0, pattern(9, 0x70))),
    ("out", 2, (DATA1, pattern(6, 0x80), STALL)),       # An error keeps the toggle
    ("out", 2, (DATA1, pattern(6, 0x80))),
    ("out", 2, (DATA0, pattern(3, 0x90), None)),
    ("out", 2, (DATA0, pattern(3, 0x90))),
    ("out", 2, (DATA1, pattern(8, 0xa0), data_packet(DATA0, pattern(9, 0xf0)))),
    ("out", 2, (DATA1, pattern(8, 0xa0))),
    ("out", 2, (DATA0, pattern(4, 0xb0), NYET)),
    ("out", 2, (DATA1, pattern(5, 0xc0))),
    ("in", 0, (DATA1, pattern(8, 0xd0))),
    ("in", 0, (DATA1, pattern(8, 0xe0))),
    ("out", 0, (DATA0, b"")),
]


@pytest.mark.parametrize("device_type", [HighSpeedDevice, FullSpeedDevice],
                         ids=lambda device_type: device_type.speed)
def test_answers(build_dir, capfd, device_type):
    """Every answer a device can give, and recovery from it, at both speeds."""
    xe = build_dir / "bin/test_answers.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = device_type(clock, address=5, script=SCRIPT)
    attached = {
        "high-speed": ["USB device: attach and host chirp complete"],
        "full-speed": ["USB device: full-speed attach and reset complete", "XUH full-speed device"],
    }[device.speed]
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        *attached,
        f"PASS: USB device completed {len(SCRIPT)} {device.speed} transactions",
        f"PASS: every answer, at {device.speed}",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "40000000"], timeout=1800)
