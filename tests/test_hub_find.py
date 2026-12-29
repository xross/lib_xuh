import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_bus import Bus, Device, Hub, configuration_descriptor, device_descriptor
from support.usb_clock import UsbClock

FIRST_ADDRESS = 3       # XUH_DEVICE_ADDRESS
STORAGE = configuration_descriptor([(8, 6, 0x50, [(0x02, 2, 512, 0), (0x82, 2, 512, 0)])])
OTHER = configuration_descriptor([(0xff, 0, 0, [(0x02, 2, 512, 0), (0x82, 2, 512, 0)])])


def storage(address=None):
    return Device("the mass storage device", device_descriptor(0x2222, 2), STORAGE, address=address)


def other(vendor):
    return Device(f"device {vendor:04x}", device_descriptor(vendor, 3), OTHER)


def hub(ports, deaf=None):
    return Hub("the hub", device_descriptor(0x1111, 1, device_class=9, protocol=1),
               configuration_descriptor([(9, 0, 0, [(0x81, 3, 1, 12)])]), ports, deaf=deaf)


# The devices on the bus, what test_hub_find/src/check.c prints for them, and
# the devices that get no address
CASES = {
    "on the host port": (lambda: [storage(address=0)],
                         f"Status 0, device 2222 at address {FIRST_ADDRESS}, on the host port", []),
    # Port 1 has no device, port 2 one of another class, port 3 the device
    # and port 4 one more, which is not reset
    "behind a hub": (lambda: (lambda devices: [hub([None, devices[0], devices[1], devices[2]])] + devices)(
                         [other(0x3333), storage(), other(0x4444)]),
                     f"Status 0, device 2222 at address {FIRST_ADDRESS + 2}, behind the hub", ["device 4444"]),
    # XUH_ERR_UNSUPPORTED, with the last device that was enumerated: the
    # ports with no device do not change that
    "not behind the hub": (lambda: (lambda devices: [hub([devices[0], None, devices[1], None])] + devices)(
                               [other(0x3333), other(0x4444)]),
                           f"Status 3, device 4444 at address {FIRST_ADDRESS + 2}, not usable", []),
    # The device on port 1 gives no answer, so it can be the wanted one:
    # XUH_ERR_TIMEOUT, after the search of the other ports. Its address was
    # given back, so the device on port 2 has it.
    "no answer behind the hub": (lambda: (lambda devices: [hub([devices[0], devices[1], None],
                                                               deaf={1: -1})] + devices)(
                                     [storage(), other(0x4444)]),
                                 f"Status 5, device 4444 at address {FIRST_ADDRESS + 1}, not usable",
                                 ["the mass storage device"]),
    "not on the host port": (lambda: [Device("device 3333", device_descriptor(0x3333, 3), OTHER, address=0)],
                             f"Status 3, device 3333 at address {FIRST_ADDRESS}, not usable", []),
}


class FindBus(Bus):
    def run_script(self):
        super().run_script()
        # A device behind the hub after the one that was found is not reset
        untouched = [device.name for device in self.devices if device.address is None]
        assert untouched == self.untouched, f"Devices with no address: {untouched}"


@pytest.mark.parametrize("case", CASES, ids=lambda case: case.replace(" ", "-"))
def test_hub_find(build_dir, capfd, case):
    """XUH_Hub_WaitForDevice() gives the device with the wanted class, on the
    host port or behind a hub."""
    xe = build_dir / "bin/test_hub_find.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    devices, printed, untouched = CASES[case]
    clock = UsbClock()
    bus = FindBus(clock, devices())
    bus.untouched = untouched
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: USB device completed 0 high-speed transactions",
        printed,
        "PASS: device search complete",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, bus], capfd=capfd,
                      simargs=["--max-cycles", "60000000"], timeout=1800)
