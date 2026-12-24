import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, NAK, OUT, STALL
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token


def payload(length):
    return bytes((i * 7 + 3) & 0xff for i in range(length))


def corrupt(length):
    packet = data_packet(DATA0, payload(length))
    return packet[:-1] + bytes((packet[-1] ^ 0xff,))


class IsoDevice(HighSpeedDevice):
    def expect_token(self, direction, ep):
        # Any unwanted ACK or retry appears here instead of the next token.
        packet = self.next_token()
        assert packet == token(direction, self.address, ep), f"Unexpected packet: {packet.hex()}"
        return self.tokens[-1][0]

    def expect_out(self, pid, length):
        frame = self.expect_token(OUT, 2)
        assert self.receive(timeout_us=10, max_bytes=1027) == data_packet(pid, payload(length))
        return frame

    def run(self):
        self.attach()
        self.expect_out(DATA0, 4)
        self.send(bytes((ACK,)))
        previous = None
        for length in (0, 1, 2, 3, 48, 192, 1024):
            frame = self.expect_out(DATA0, length)  # No handshake on ISO OUT
            if previous is not None:
                assert frame == previous + 1, f"OUT service at {previous}, {frame}"
            previous = frame
            assert self.expect_token(IN, 4) == frame, "IN and OUT must share the microframe"
            self.send(data_packet(DATA0, payload(length)))

        for reply in (data_packet(DATA0, payload(49)), data_packet(DATA0, payload(1056)),
                      corrupt(5), corrupt(6),
                      data_packet(DATA1, payload(4)), bytes((NAK,)), bytes((STALL,)),
                      None, data_packet(DATA0, payload(48))):
            frame = self.expect_token(IN, 4)
            assert frame > previous, "Repeated ISO IN in one microframe"
            previous = frame
            if reply is not None:
                self.send(reply)

        first = self.expect_token(IN, 5)
        self.send(data_packet(DATA0, payload(4)))
        second = self.expect_token(IN, 5)
        assert first % 8 == 0 and second == first + 8, f"Feedback at {first}, {second}"
        self.send(data_packet(DATA0, payload(4)))

        for pid in (DATA0, DATA1):
            self.expect_token(IN, 4)
            self.send(data_packet(pid, payload(4)))
            assert self.receive(timeout_us=10) == bytes((ACK,))
            self.expect_out(pid, 4)
            self.send(bytes((ACK,)))
        self.check_timing()
        print("PASS: ISO packets, service intervals and handshakes")


@pytest.mark.parametrize("offset_ns", [0, 5.6, 11.1], ids=lambda offset_ns: f"clock+{offset_ns}ns")
def test_hs_iso(build_dir, capfd, offset_ns):
    """Single-transaction high-speed ISO at the minimum supported thread speed."""
    xe = build_dir / "bin/test_hs_iso.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock(offset_ns)
    device = IsoDevice(clock, address=5, script=[])
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: ISO packets, service intervals and handshakes",
        "PASS: ISO lengths, errors, feedback and bulk rebind",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd, verbosity=2,
                      simargs=["--max-cycles", "40000000"], timeout=1800)
