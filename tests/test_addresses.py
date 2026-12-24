import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, NAK, OUT, SETUP
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token

A, B = 5, 9     # DEVICE_A and DEVICE_B in test_addresses/src/check.c


def pattern(length, seed):
    """Payload matching test_addresses/src/check.c"""
    return bytes((seed + i) & 0xff for i in range(length))


# (kind, device address, endpoint, data PID, payload), in the order check.c
# makes the transfers
SCRIPT = [
    ("setup", 0, 0, DATA0, pattern(8, 0x10)),
    ("in", 0, 0, DATA1, b""),
    # The same endpoint numbers on two devices, each with its own data toggle
    ("out", A, 2, DATA0, pattern(8, 0x20)),
    ("out", B, 2, DATA0, pattern(8, 0x30)),
    ("out", A, 2, DATA1, pattern(8, 0x28)),
    ("in", B, 2, DATA0, pattern(8, 0x40)),
    ("in", A, 2, DATA0, pattern(8, 0x50)),
    ("out", B, 2, DATA1, pattern(8, 0x38)),
    ("in", A, 2, DATA1, pattern(5, 0x58)),
    ("in", B, 2, DATA1, pattern(3, 0x48)),
    # A third device at address 0, on other slots, while an IN from A waits
    ("setup", 0, 0, DATA0, pattern(8, 0x60)),
    ("in", 0, 0, DATA1, pattern(8, 0x68)),
    ("out", 0, 0, DATA1, b""),
    # The same slots at that device's new address
    ("setup", B, 0, DATA0, pattern(8, 0x70)),
    ("in", B, 0, DATA1, pattern(8, 0x78)),
    ("in", B, 0, DATA1, pattern(3, 0x80)),
    ("out", B, 0, DATA1, b""),
    # The default control slots still have A's address
    ("setup", A, 0, DATA0, pattern(8, 0x88)),
    ("in", A, 0, DATA1, b""),
    ("in", A, 2, DATA0, pattern(6, 0x90)),      # The IN that waited
    ("out", A, 3, DATA0, pattern(8, 0x98)),     # A slot that was B's
]
HELD = ("in", A, 2)
HELD_FROM, HELD_STEP = 10, 19


class Bus(HighSpeedDevice):
    """Every device on one high-speed bus, as below a hub: a token for any
    other address or endpoint than the script's fails the test."""

    def run_script(self):
        pids = {"setup": SETUP, "out": OUT, "in": IN}
        held = token(IN, *HELD[1:])
        nak_steps = []
        for step, (kind, address, endpoint, pid, payload) in enumerate(self.script):
            expected = token(pids[kind], address, endpoint)
            while True:
                packet = self.next_token()
                if packet == expected or packet != held:
                    break
                # The transfer that waits: refuse it until its step
                self.send(bytes((NAK,)))
                nak_steps.append(step)
            assert packet == expected, f"Step {step}: token {packet.hex()} != {expected.hex()}"
            if kind == "in":
                self.send(data_packet(pid, payload))
                assert self.receive(timeout_us=10) == bytes((ACK,)), f"Step {step}: no ACK"
            else:
                data = self.receive(timeout_us=10)
                assert data == data_packet(pid, payload), f"Step {step}: data {data.hex()}"
                self.send(bytes((ACK,)))
        assert nak_steps.count(HELD_FROM) >= 2, f"The held IN was refused at steps {nak_steps}"
        assert set(nak_steps) <= set(range(HELD_FROM, HELD_STEP + 1)), \
            f"The held IN was refused at steps {nak_steps}"


def test_addresses(build_dir, capfd):
    """Slots with different device addresses, and control slots other than
    slot 0, on one high-speed bus."""
    xe = build_dir / "bin/test_addresses.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = Bus(clock, address=None, script=SCRIPT)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        f"PASS: USB device completed {len(SCRIPT)} high-speed transactions",
        "PASS: each slot uses its own device address",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "20000000"], timeout=1800)
