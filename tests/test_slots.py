import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, FS_PER_NS, NAK, OUT, FullSpeedDevice
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token

REFUSED = 1             # The endpoint that answers every OUT with NAK
RECOVERY_NS = 1_000_000  # XUH_RESET_RECOVERY_TICKS in test_slots/CMakeLists.txt
MAX_REFUSALS = 3        # Between two other transactions

# The other transactions, in the order check.c makes them
SCRIPT = [step for n in range(3) for step in (
    ("out", 3, (DATA1 if n & 1 else DATA0, bytes(n * 16 + i for i in range(8)))),
    ("in", 4, (DATA1 if n & 1 else DATA0, bytes(0x80 + n * 16 + i for i in range(8)))))]


def refusing(device_type):
    """A device that refuses one endpoint's packets for as long as it is asked"""
    class RefusingDevice(device_type):
        def run_script(self):
            refused = token(OUT, self.address, REFUSED)
            refusals = total = 0
            recovery = None
            for step, (kind, endpoint, (pid, payload)) in enumerate(self.script):
                while True:
                    packet = self.next_token()
                    if recovery is None:
                        recovery = (self.xsi.get_time() - self.sof_starts[0]) / FS_PER_NS
                        assert recovery >= RECOVERY_NS, f"First transaction {recovery:.0f} ns after a SOF"
                    if packet != refused:
                        break
                    self.receive(timeout_us=10)
                    self.send(bytes((NAK,)))
                    refusals += 1
                    total += 1
                    assert refusals <= MAX_REFUSALS, f"Step {step}: only the refused slot is served"
                refusals = 0
                expected = token(IN if kind == "in" else OUT, self.address, endpoint)
                assert packet == expected, f"Step {step}: token {packet.hex()} != {expected.hex()}"
                if kind == "in":
                    self.send(data_packet(pid, payload))
                    assert self.receive(timeout_us=10) == bytes((ACK,)), f"Step {step}: no ACK"
                else:
                    assert self.receive(timeout_us=10) == data_packet(pid, payload), f"Step {step}: data"
                    self.send(bytes((ACK,)))
            assert total >= len(self.script) // 2, f"The refused slot was served only {total} times"
    return RefusingDevice


@pytest.mark.parametrize("device_type", [HighSpeedDevice, FullSpeedDevice],
                         ids=lambda device_type: device_type.speed)
def test_slots(build_dir, capfd, device_type):
    """Every slot gets its turn while one is answered NAK, and none gets one
    until the device has had time to recover from the reset."""
    xe = build_dir / "bin/test_slots.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = refusing(device_type)(clock, address=5, script=SCRIPT)
    attached = {
        "high-speed": ["USB device: attach and host chirp complete"],
        "full-speed": ["USB device: full-speed attach and reset complete", "XUH full-speed device"],
    }[device.speed]
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        *attached,
        f"PASS: USB device completed {len(SCRIPT)} {device.speed} transactions",
        "PASS: the last slots are served while another is refused",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "40000000"], timeout=900)
