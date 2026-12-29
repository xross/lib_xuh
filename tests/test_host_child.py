import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_bus import (CLEAR_FEATURE, REQUEST_PATTERN, SET_CONFIGURATION, VENDOR_IN, Bus, Device,
                             configuration_descriptor, device_descriptor)
from support.usb_clock import UsbClock

FIRST_ADDRESS = 3       # XUH_DEVICE_ADDRESS


def pattern(length, seed):
    return bytes((seed + i) & 0xff for i in range(length))


class ThreeDevices(Bus):
    """The first device and two more. Each of those comes onto the bus, at
    address 0, when the device before it has its configuration: as when a hub
    port is reset."""

    def __init__(self, clock):
        first = Device("the first device", device_descriptor(0x1111, 1, device_class=9),
                       configuration_descriptor([(9, 0, 0, [(0x81, 3, 1, 12)])]), address=0)
        child_a = Device("child A", device_descriptor(0x2222, 2),
                         configuration_descriptor([(8, 6, 0x50, [(0x02, 2, 512, 0), (0x82, 2, 512, 0)])]))
        # Control packets of 8 bytes, as a full-speed device can have: the
        # host core keeps the size for each device
        child_b = Device("child B", device_descriptor(0x3333, 3, max_packet_0=8),
                         configuration_descriptor([(0xff, 0, 0, [(0x02, 2, 512, 0), (0x81, 2, 512, 0)])]))
        first.to_send[1] = [bytes([0x02])]
        child_a.to_send[2] = [pattern(8, 0x80)]
        child_b.no_halt = {0x02}    # STALL for ClearFeature(ENDPOINT_HALT) of this endpoint
        super().__init__(clock, [first, child_a, child_b])
        self.order = []     # The device of each control transfer

    def control_complete(self, device, request):
        self.order.append(device)
        if request[:2] == (0x00, SET_CONFIGURATION):
            index = self.devices.index(device)
            if index + 1 < len(self.devices):
                self.devices[index + 1].address = 0

    def run_script(self):
        super().run_script()
        first, child_a, child_b = self.devices
        addresses = [device.address for device in self.devices]
        assert addresses == [FIRST_ADDRESS, FIRST_ADDRESS + 1, FIRST_ADDRESS + 2], f"Addresses {addresses}"
        assert [device.configuration for device in self.devices] == [1, 1, 1], "Configurations"
        assert child_a.stored == [pattern(10, 0x40)] and child_b.stored == [pattern(10, 0x50)], \
            f"Control OUT data: {child_a.stored} and {child_b.stored}"
        assert first.received == {} and not first.to_send[1], "Data transfers of the first device"
        assert child_a.received == {2: [pattern(8, seed) for seed in (0x60, 0x68, 0x58, 0x48, 0x40)]} \
            and not child_a.to_send[2], f"Data transfers of child A: {child_a.received}"
        # ClearFeature(ENDPOINT_HALT) for each endpoint that got a slot again,
        # and for no other: it sets the data toggle of the endpoint to DATA0
        cleared = [(device.name, request[3]) for device in self.devices for request in device.requests
                   if request[:3] == (0x02, CLEAR_FEATURE, 0)]
        assert cleared == [("child A", 0x82), ("child A", 0x02), ("child B", 0x02)], \
            f"Endpoints cleared: {cleared}"
        assert child_b.received == {2: [pattern(8, seed) for seed in (0x70, 0x78, 0x7c)]}, \
            f"Data transfers of child B: {child_b.received}"
        # The requests of the two tasks, each to its own device
        for device, seed in ((first, 0x90), (child_b, 0xa0)):
            values = [request[2] for request in device.requests
                      if request[:2] == (VENDOR_IN, REQUEST_PATTERN) and request[2] >= 0x90]
            assert values == [seed + n for n in range(6)], f"Requests to {device.name}: {values}"
        # The test needs the two tasks to want the control slots at the same
        # time: one task must not complete all its transfers before the other
        # starts. The order in which the lock serves them is not specified.
        tail = [device.name for device in self.order[-13:-1]]
        switches = sum(a != b for a, b in zip(tail, tail[1:]))
        assert switches >= 2, f"The two tasks did not run at the same time: {tail}"


def test_host_child(build_dir, capfd):
    """Devices behind a hub share the control slots and the data slots of the
    first device, each with its own address."""
    xe = build_dir / "bin/test_host_child.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    bus = ThreeDevices(clock)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: USB device completed 0 high-speed transactions",
        "PASS: three devices share the control slots",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, bus], capfd=capfd,
                      simargs=["--max-cycles", "60000000"], timeout=1800)
