import sys

import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_bus import (REQUEST_MODEL, STATUS_CONNECTION, STATUS_ENABLE, STATUS_POWER, VENDOR_OUT,
                             Bus, Device, Hub, configuration_descriptor, device_descriptor)
from support.usb_clock import UsbClock
from support.usb_packets import DATA0

HUB, FULL_SPEED_DEVICE, HIGH_SPEED_DEVICE = 3, 9, 5     # Addresses, as in the test's check.c
MODEL_INTERVAL_4, MODEL_STALL, MODEL_START_AGAIN = 4, 0x100, 0x300      # REQUEST_MODEL values, as in check.c


def pattern(length, seed):
    return bytes((seed + i) & 0xff for i in range(length))


LOST = pattern(4, 0x68)     # The packet that the host does not get: see check.c


class InterruptBus(Bus):
    """A hub with a full-speed device on port 2, which has an interrupt IN
    endpoint with an interval of 1 frame, and a high-speed device. All have
    their addresses and the port is enabled, as after enumeration."""

    def __init__(self, clock):
        endpoints = configuration_descriptor([(0xff, 0, 0, [(0x81, 3, 16, 1)])])
        self.full = Device("the full-speed device", device_descriptor(0x4444, 4, max_packet_0=8),
                           endpoints, address=FULL_SPEED_DEVICE)
        self.high = Device("the high-speed device", device_descriptor(0x2222, 2), endpoints,
                           address=HIGH_SPEED_DEVICE)
        self.hub = Hub("the hub", device_descriptor(0x1111, 1, device_class=9, protocol=1),
                       configuration_descriptor([(9, 0, 0, [(0x81, 3, 1, 12)])]), [None, self.full])
        self.hub.address = HUB
        self.hub.status[1] = STATUS_POWER | STATUS_CONNECTION | STATUS_ENABLE
        self.full.tt = self.hub
        self.full.interrupt = {1: 1}
        self.full.to_send[1] = [pattern(5, 0x10), pattern(13, 0x20), pattern(11, 0x30), pattern(4, 0x40),
                                pattern(6, 0x50), pattern(7, 0x80), pattern(11, 0x90), pattern(9, 0xa0),
                                pattern(16, 0xb0)]
        # What the hub does with the start-split for each of those packets.
        # It does not see the first start-split for the fifth one. The last
        # four are in two parts, with a part that ends at a word boundary
        # when its CRC is included: 5 + 2, 5 + 6, 2 + 7 and 6 + 10 bytes.
        # Then come the packets that the host queues: the first is for a
        # host that makes its first complete-split as soon as it can, and
        # gets the data only with the third.
        # Two packets that the hub gives with no change, and two for which
        # the host gets data with a bad CRC: one packet in one part, and one
        # first part of 5 bytes.
        self.hub.periodic = [None, 5, 8, "late", "missed", None, 5, 5, 2, 6, "last", None, None, "corrupt", -5]
        self.left = []      # Answers that the hub had at each MODEL_START_AGAIN
        self.starts_before = 0
        super().__init__(clock, [self.hub, self.full, self.high])

    def control_complete(self, device, request):
        if request[:2] != (VENDOR_OUT, REQUEST_MODEL):
            return
        if request[2] == MODEL_INTERVAL_4:
            # The host had no turn in the microframes of the complete-splits
            # for the last packet, so the hub still has that result. A hub
            # does not keep it.
            lost = [answers for answers, started, last in self.hub.results.values()]
            assert len(lost) == 1 and lost[0][0][1] == LOST, f"Results in the hub: {lost}"
            self.hub.results.clear()
            # The host binds the slot again, which starts with DATA0
            self.full.interrupt[1] = 4
            self.full.toggles[0x81] = DATA0
            self.starts_before = self.hub.periodic_starts
        elif request[2] == MODEL_STALL:
            self.full.stalled.add(0x81)
        elif request[2] == MODEL_START_AGAIN:
            # After a lost packet: the host binds the slot again, and the
            # device starts with DATA0 too. A hub does not keep a result.
            self.left.append([len(answers) for answers, started, last in self.hub.results.values()])
            self.hub.results.clear()
            self.full.toggles[0x81] = DATA0

    def run_script(self):
        super().run_script()
        hub = self.hub
        assert not self.full.to_send[1], "Interrupt data that the host did not take"
        assert hub.periodic == [], f"What the hub did not do: {hub.periodic}"
        # No complete-split after data with a bad CRC: the rest of the packet
        # in two parts stayed in the hub
        assert self.left == [[], [1]], f"Answers that the hub had after the bad CRCs: {self.left}"
        assert hub.results == {}, f"Results that the host did not collect: {list(hub.results)}"
        slow = hub.periodic_starts - self.starts_before
        print(f"Interrupt start-splits: {self.starts_before} with an interval of 1 frame, {slow} with 4",
              file=sys.stderr)
        # 3 ms and more with no data at 1 frame. Then 10 ms and more, and
        # 5 ms and more, at 4 frames.
        assert self.starts_before >= 8 and 4 <= slow <= 14, \
            f"{self.starts_before} and {slow} interrupt start-splits"


def test_split_interrupt(build_dir, capfd):
    """An interrupt IN endpoint of a full-speed device behind a high-speed
    hub is read with periodic split transactions."""
    xe = build_dir / "bin/test_split_interrupt.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    bus = InterruptBus(clock)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: USB device completed 0 high-speed transactions",
        "PASS: interrupt split transactions",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, bus], capfd=capfd,
                      simargs=["--max-cycles", "80000000"], timeout=1800)
