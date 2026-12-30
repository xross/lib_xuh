import sys

import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_bus import (REQUEST_MODEL, REQUEST_PATTERN, REQUEST_QUEUE, REQUEST_STORE,
                             STATUS_CONNECTION, STATUS_ENABLE, STATUS_POWER, VENDOR_IN, VENDOR_OUT, Bus,
                             Device, Hub, configuration_descriptor, device_descriptor)
from support.usb_clock import UsbClock

HUB, FULL_SPEED_DEVICE, HIGH_SPEED_DEVICE = 3, 9, 5     # Addresses, as in test_split/src/check.c


def pattern(length, seed):
    return bytes((seed + i) & 0xff for i in range(length))


class SplitBus(Bus):
    """A hub with a full-speed device on port 2, and a high-speed device.
    All have their addresses and the port is enabled, as after enumeration."""

    def __init__(self, clock):
        endpoints = configuration_descriptor([(0xff, 0, 0, [(0x02, 2, 64, 0), (0x82, 2, 64, 0)])])
        self.full = Device("the full-speed device", device_descriptor(0x4444, 4, max_packet_0=8),
                           endpoints, address=FULL_SPEED_DEVICE)
        self.high = Device("the high-speed device", device_descriptor(0x2222, 2), endpoints,
                           address=HIGH_SPEED_DEVICE)
        self.hub = Hub("the hub", device_descriptor(0x1111, 1, device_class=9, protocol=1),
                       configuration_descriptor([(9, 0, 0, [(0x81, 3, 1, 12)])]), [None, self.full])
        self.hub.address = HUB
        self.hub.status[1] = STATUS_POWER | STATUS_CONNECTION | STATUS_ENABLE
        self.full.tt = self.hub
        # What the hub and the device refuse or damage first
        self.hub.busy = 2
        self.hub.slow = 6       # The first control transfer: a SETUP, three IN and an OUT
        self.hub.corrupt = 1
        self.full.refuse = {0x02: 2, 0x82: 1}
        self.full.to_send[2] = [pattern(64, 0x60), pattern(5, 0xa0), b""]
        super().__init__(clock, [self.hub, self.full, self.high])

    def control_complete(self, device, request):
        """REQUEST_MODEL to the high-speed device: the hub gives no answer to
        the next start-split (wValue 1) or complete-split (wValue 2). The
        full-speed device refuses the transaction of that complete-split, so
        that the lost result changes no data toggle. With wValue 3, the
        full-speed device sends its bulk IN packet of before one more time.
        With wValue 4, the hub answers ERR to the next complete-split that
        has a result, which the device also refuses."""
        if request[:2] == (VENDOR_OUT, REQUEST_MODEL):
            if request[2] == 1:
                self.hub.silent_starts = 1
            elif request[2] == 3:
                self.full.repeat[0x82] = 1
                self.starts_before_repeat = self.hub.starts
            elif request[2] == 4:
                self.hub.err_completes = 1
                self.full.refuse[0x82] = 1
            else:
                self.hub.silent_completes = 1
                self.full.refuse[0x02] = self.full.refuse[0x82] = 1

    def run_script(self):
        super().run_script()
        full, high, hub = self.full, self.high, self.hub
        requests = [request[:3] for request in full.requests]
        assert requests == [(VENDOR_IN, REQUEST_PATTERN, 0x20), (VENDOR_OUT, REQUEST_STORE, 0),
                            (0x80, 6, 0x300), (VENDOR_IN, REQUEST_PATTERN, 0x28),
                            (VENDOR_OUT, REQUEST_QUEUE, 3), (VENDOR_OUT, REQUEST_QUEUE, 2),
                            (VENDOR_OUT, REQUEST_QUEUE, 2), (VENDOR_OUT, REQUEST_QUEUE, 2)], \
            f"Requests to the full-speed device: {requests}"
        assert full.stored == [pattern(10, 0x30)], f"Control OUT data: {full.stored}"
        # The packets that got a timeout (0xd0) did not go to the device: the
        # hub lost one, and the device refused the other
        expected = [pattern(8, seed) for seed in (0x40, 0x48, 0x50, 0x58, 0x60, 0x68, 0x70)]
        assert full.received == {2: expected}, f"OUT data of the full-speed device: {full.received}"
        assert high.received == {2: [pattern(8, seed) for seed in (0xb0, 0xb8, 0xc0)]}, \
            f"OUT data of the high-speed device: {high.received}"
        assert not full.to_send[2] and not full.to_send[3], "IN data that the host did not take"
        # The packet that the device sent again took one start-split more: the
        # SETUP, data and status of the request that queued the next packet,
        # the repeated packet, and that next packet
        assert full.repeat == {0x82: 0}, "The device did not send a packet again"
        assert hub.starts - self.starts_before_repeat >= 5, \
            f"{hub.starts - self.starts_before_repeat} start-splits after the repeated packet"
        assert hub.busy == 0 and hub.corrupt == 0 and not hub.silent_starts and not hub.silent_completes and \
            not hub.err_completes, \
            "A refusal of the hub that the host did not meet"
        # A result that stays in the hub is a start-split with no complete-split
        assert hub.results == {}, f"Results that the host did not collect: {list(hub.results)}"
        print(f"Split transactions: {hub.starts} start-splits, {hub.nyets} NYET answers", file=sys.stderr)
        assert hub.starts > 40 and hub.nyets >= 6 and not hub.slow, \
            f"{hub.starts} start-splits and {hub.nyets} NYET answers"


def test_split(build_dir, capfd):
    """Control and bulk transfers to a full-speed device behind a high-speed
    hub are made with split transactions."""
    xe = build_dir / "bin/test_split.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    bus = SplitBus(clock)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: USB device completed 0 high-speed transactions",
        "PASS: split transactions",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, bus], capfd=capfd,
                      simargs=["--max-cycles", "60000000"], timeout=1800)
