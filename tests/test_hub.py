import sys

import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_bus import (PORT_ENABLE, PORT_POWER, PORT_RESET, Bus, Device, Hub,
                             configuration_descriptor, device_descriptor)
from support.usb_clock import UsbClock

FIRST_ADDRESS = 3       # XUH_DEVICE_ADDRESS


class HubBus(Bus):
    """A six-port hub: high-speed devices on ports 1 and 4, none on port 2,
    a full-speed device on port 3, a device on port 5 that leaves during the
    reset of its port, and a device on port 6 that gives no answer."""

    def __init__(self, clock):
        stick = configuration_descriptor([(8, 6, 0x50, [(0x02, 2, 512, 0), (0x82, 2, 512, 0)])])
        self.on_1 = Device("the device on port 1", device_descriptor(0x2222, 2), stick)
        self.on_3 = Device("the device on port 3", device_descriptor(0x4444, 4), stick, speed="full")
        self.on_4 = Device("the device on port 4", device_descriptor(0x3333, 3), stick)
        self.on_5 = Device("the device on port 5", device_descriptor(0x5555, 5), stick)
        # No answer, at each try
        self.on_6 = Device("the device on port 6", device_descriptor(0x6666, 6), stick)
        # Put on port 2 later. Its connection changes one more time.
        self.spare = Device("the spare device", device_descriptor(0x7777, 7), stick)
        # A status change endpoint with an interval of 8 microframes
        self.hub = Hub("the hub", device_descriptor(0x1111, 1, device_class=9, protocol=1),
                       configuration_descriptor([(9, 0, 0, [(0x81, 3, 1, 4)])]),
                       [self.on_1, None, self.on_3, self.on_4, self.on_5, self.on_6],
                       leaves_in_reset=(5,), spares={2: self.spare},
                       # The device on port 4 gives no answer after its first reset
                       deaf={4: 1, 6: -1},
                       # The device on port 1 connects at the end of the time
                       # that the driver gives the devices to connect
                       late=(1,))
        self.hub.bounces[1] = 1
        self.hub.stable_ns = 1_000_000  # XUH_HUB_CONNECT_TICKS of the test: 1 ms
        # The first status change report after the test takes a device off
        # has no data
        self.hub.short_reports_on_unplug = 1
        # The connection of port 6 changes while the driver tries its device
        self.hub.flaps = {6}
        # The device that the test takes off port 4 comes back just before
        # the driver clears the report of that
        self.hub.reconnect_on_clear = {4: self.on_4}
        # The first status read in the reset of port 2 fails
        self.hub.stall_reset_read = {2}
        super().__init__(clock, [self.hub, self.on_1, self.on_3, self.on_4, self.on_5, self.on_6,
                                 self.spare])

    def run_script(self):
        super().run_script()
        print(f"Port 1 reset {self.hub.reset_after_ns[1] / 1000:.0f} us after its device connected",
              file=sys.stderr)
        assert self.hub.short_reports == 0 and self.hub.short_reports_on_unplug == 0, \
            "The hub sent no status change report with no data"
        addresses = [device.address for device in self.devices]
        # The device on port 4 has its second address
        assert addresses == [FIRST_ADDRESS, FIRST_ADDRESS + 1, None, FIRST_ADDRESS + 3, None, None,
                             FIRST_ADDRESS + 4], \
            f"Addresses {addresses}"
        features = self.hub.features
        power = [("set", PORT_POWER, port) for port in (1, 2, 3, 4, 5, 6)]
        assert features[:6] == power, f"The first hub requests were {features[:6]}"
        resets = [port for kind, feature, port in features if (kind, feature) == ("set", PORT_RESET)]
        # Port 4 two times: the retry. Port 6 one time, before its connection
        # changed, and three times in the second call. Port 4 again when its
        # device came back. Port 2 again after the reset in which a status
        # read failed.
        assert resets == [1, 3, 4, 4, 5, 6, 6, 6, 6, 4, 2, 2], f"Port resets: {resets}"
        disabled = [port for kind, feature, port in features if (kind, feature) == ("clear", PORT_ENABLE)]
        # Port 2 one time, after the end of that reset: a request during
        # the reset does not keep the hub from enabling the port
        assert disabled == [3, 5, 6, 6, 2], f"Ports disabled: {disabled}"
        assert not self.hub.flaps and not self.hub.reconnect_on_clear and not self.hub.stall_reset_read, \
            "A port event of the model did not occur"
        assert self.on_3.requests == [], f"Requests to the full-speed device: {self.on_3.requests}"
        assert self.on_5.requests == [], f"Requests to the device that left: {self.on_5.requests}"


def test_hub(build_dir, capfd):
    """The hub driver gives power to the ports, resets one port at a time and
    enumerates the high-speed devices behind the hub."""
    xe = build_dir / "bin/test_hub.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    bus = HubBus(clock)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: USB device completed 0 high-speed transactions",
        "PASS: devices behind the hub enumerated",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, bus], capfd=capfd,
                      simargs=["--max-cycles", "60000000"], timeout=1800)
