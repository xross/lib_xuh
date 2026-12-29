import Pyxsim
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, NAK, STALL, FullSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token


def pattern(length, seed):
    """Payload matching check_data() in test_in_transfer_wait/src/check.c"""
    return bytes((seed + i * 7) & 0xff for i in range(length))


# The device's answers, in order: the endpoint, the tokens it NAKs first, on
# any endpoint, and the answer. The host makes one transaction every 125 us.
ANSWERS = [
    (4, 6, (DATA0, pattern(7, 0x10))),
    (3, 8, (DATA0, pattern(18, 0x20))),
    (4, 8, (DATA1, pattern(5, 0x30))),
    (3, 6, STALL),
    (4, 6, (DATA0, pattern(9, 0x40))),
]


class TwoEndpointDevice(FullSpeedDevice):
    """Answers IN tokens in the order of `script`, whichever endpoints the host
    polls meanwhile, and NAKs every other token."""

    def run(self):
        self.attach()
        endpoints = {bytes(token(IN, self.address, ep)): ep for ep, _, _ in self.script}
        for endpoint, naks, answer in self.script:
            sent = 0
            while True:
                packet = self.next_token()
                assert packet in endpoints, f"Unexpected packet {packet.hex()}"
                if sent >= naks and endpoints[packet] == endpoint:
                    break
                self.send(bytes((NAK,)))
                sent += 1
                assert sent < 40, f"Host stopped polling endpoint {endpoint}"
            if answer == STALL:
                self.send(bytes((STALL,)))
                continue
            self.send(data_packet(*answer))
            reply = self.receive(timeout_us=10)
            assert reply == bytes((ACK,)), f"Host did not ACK: {reply.hex()}"
        print(f"PASS: USB device gave {len(self.script)} answers")


def test_in_transfer_wait(build_dir, capfd):
    """IN transfers waited for with a timeout, one at a time and two together."""
    xe = build_dir / "bin/test_in_transfer_wait.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock()
    device = TwoEndpointDevice(clock, address=5, script=ANSWERS)
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "XUH full-speed device",
        "USB device: full-speed attach and reset complete",
        f"PASS: USB device gave {len(ANSWERS)} answers",
        "PASS: IN transfers waited for with timeouts, singly and in a pair",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd,
                      simargs=["--max-cycles", "30000000"], timeout=1800)
