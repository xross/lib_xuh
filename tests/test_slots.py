import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, FS_PER_NS, NAK, OUT, FullSpeedDevice
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token

REFUSED = 1             # The endpoint that answers every OUT with NAK
RECOVERY_NS = 1_000_000  # XUH_RESET_RECOVERY_TICKS in test_slots/CMakeLists.txt
TICK_NS = 125_000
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
            previous_tick = -1
            refused_ticks = set()
            served_ticks = set()
            retry_tick = None
            for step, (kind, endpoint, (pid, payload)) in enumerate(self.script):
                expected = token(IN if kind == "in" else OUT, self.address, endpoint)
                while True:
                    packet = self.next_token()
                    # Include retries. Measure at the end of the token, before the data stage.
                    elapsed_ns = (self.xsi.get_time() - self.sof_starts[0]) // FS_PER_NS
                    assert elapsed_ns >= RECOVERY_NS, f"Transaction during recovery at {elapsed_ns} ns"
                    tick = elapsed_ns // TICK_NS
                    if self.speed == "full-speed":
                        assert tick > previous_tick, f"Two transactions in tick {tick}"
                        assert tick % 8 != 7, f"Transaction in the full-speed guard tick {tick}"
                    previous_tick = tick
                    if packet != refused:
                        assert packet == expected, f"Step {step}: token {packet.hex()} != {expected.hex()}"
                        # Defer two slots at once. The last OUT slot must retry the
                        # same packet next microframe, then make progress alongside
                        # the slot that never succeeds.
                        if self.speed == "high-speed" and step == 0:
                            if retry_tick is None:
                                assert self.receive(timeout_us=10) == data_packet(pid, payload)
                                self.send(bytes((NAK,)))
                                retry_tick = tick
                                continue
                            assert tick == retry_tick + 1, f"OUT retry in tick {tick} after {retry_tick}"
                        served_ticks.add(tick)
                        break
                    assert tick not in refused_ticks, f"Repeated NAK in tick {tick}"
                    refused_ticks.add(tick)
                    self.receive(timeout_us=10)
                    self.send(bytes((NAK,)))
                    refusals += 1
                    total += 1
                    assert refusals <= MAX_REFUSALS, f"Step {step}: only the refused slot is served"
                refusals = 0
                if kind == "in":
                    self.send(data_packet(pid, payload))
                    assert self.receive(timeout_us=10) == bytes((ACK,)), f"Step {step}: no ACK"
                else:
                    assert self.receive(timeout_us=10) == data_packet(pid, payload), f"Step {step}: data"
                    self.send(bytes((ACK,)))
            if self.speed == "high-speed":
                assert len(refused_ticks) >= 2, "The refused slot did not get another turn"
                assert refused_ticks & served_ticks, "No progress in a microframe with a NAK"
                assert len(served_ticks) < len(self.script), "Only one success per microframe"
            else:
                assert total >= len(self.script) // 2, f"The refused slot was served only {total} times"
    return RefusingDevice


@pytest.mark.parametrize("app, device_type", [("test_slots", HighSpeedDevice),
                                              ("test_slots", FullSpeedDevice),
                                              ("test_slots_14", HighSpeedDevice)],
                         ids=lambda value: value if isinstance(value, str) else value.speed)
def test_slots(build_dir, capfd, app, device_type):
    """Every slot gets its turn while one is answered NAK, and none gets one
    until the device has had time to recover from the reset. test_slots_14
    has seven slots in each direction, and uses the last of them."""
    xe = build_dir / f"bin/{app}.xe"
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
                      simargs=["--max-cycles", "40000000"], timeout=1800)
