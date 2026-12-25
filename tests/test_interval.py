import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, FS_PER_NS, NAK, OUT, FullSpeedDevice
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token

TICK_NS = 125_000
# Ticks between tries, for the bInterval that test_interval/src/check.c gives
PERIOD = {"high-speed": 8, "full-speed": 16}
REFUSALS = 3            # Of each interrupt IN that the peer refuses
BULK_PACKETS = 9        # BULK_PACKETS in check.c, and the first packet


def polled(device_type):
    """A device with an interrupt IN endpoint that it refuses some times, and
    a bulk OUT endpoint. It records the tick of every try."""
    class PolledDevice(device_type):
        def run_script(self):
            interrupt = token(IN, self.address, 1)
            bulk = token(OUT, self.address, 2)
            period = PERIOD[self.speed]
            # (payload, refusals) of each interrupt IN transfer, in order
            transfers = [(bytes(range(0x40, 0x44)), REFUSALS), (bytes(range(0x50, 0x54)), 0),
                         (bytes(range(0x60, 0x64)), REFUSALS)]
            tries = [[] for _ in transfers]     # Ticks of the tries of each
            bulk_ticks = []
            current = 0
            while current < len(transfers) or len(bulk_ticks) < BULK_PACKETS:
                packet = self.next_token()
                tick = (self.xsi.get_time() - self.sof_starts[0]) // FS_PER_NS // TICK_NS
                if packet == bulk:
                    n = len(bulk_ticks)
                    expected = data_packet(DATA1 if n & 1 else DATA0, bytes(n * 16 + i for i in range(8)))
                    assert self.receive(timeout_us=10) == expected, f"Bulk packet {n}"
                    self.send(bytes((ACK,)))
                    bulk_ticks.append(tick)
                    continue
                assert packet == interrupt, f"Unexpected token {packet.hex()}"
                assert current < len(transfers), "Interrupt IN with no transfer"
                payload, refusals = transfers[current]
                tries[current].append(tick)
                if len(tries[current]) <= refusals:
                    self.send(bytes((NAK,)))
                    continue
                self.send(data_packet(DATA1 if current & 1 else DATA0, payload))
                assert self.receive(timeout_us=10) == bytes((ACK,)), "No ACK of the interrupt data"
                current += 1

            first, second, unpaced = tries
            assert len(first) == REFUSALS + 1 and len(second) == 1, f"Tries at ticks {tries}"
            # After a NAK: only in ticks that are multiples of the period, and
            # in each of those
            assert 0 < first[1] - first[0] <= period, f"First retry at ticks {first}"
            for earlier, later in zip(first[1:], first[2:]):
                assert later - earlier == period, f"Tries at ticks {first}"
            assert all(tick % period == 0 for tick in first[1:]), f"Tries at ticks {first}"
            # A new transfer is tried at once. The client submits it in the
            # middle of an interval, and checks the time to its result.
            assert second[0] % period, f"New transfer tried at tick {second[0]}, the start of an interval"
            # The other slot is served while the interrupt slot waits
            waiting = [tick for tick in bulk_ticks if first[1] < tick < first[-1]]
            assert len(waiting) >= 2, f"Bulk at ticks {bulk_ticks}, interrupt at {first}"
            # With no interval, a refused transfer is tried again in the next
            # tick that can have a transaction
            gaps = [later - earlier for earlier, later in zip(unpaced, unpaced[1:])]
            assert len(unpaced) == REFUSALS + 1 and max(gaps) <= 2, f"Tries with no interval at ticks {unpaced}"
    return PolledDevice


@pytest.mark.parametrize("device_type", [HighSpeedDevice, FullSpeedDevice],
                         ids=lambda device_type: device_type.speed)
def test_interval(build_dir, capfd, device_type):
    """An interrupt IN that is answered NAK is tried again at its service
    interval, and other transfers continue meanwhile."""
    xe = build_dir / "bin/test_interval.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = polled(device_type)(clock, address=5, script=[])
    attached = {
        "high-speed": ["USB device: attach and host chirp complete"],
        "full-speed": ["USB device: full-speed attach and reset complete", "XUH full-speed device"],
    }[device.speed]
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        *attached,
        f"PASS: USB device completed 0 {device.speed} transactions",
        "PASS: interrupt IN at its service interval",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "40000000"], timeout=1800)
