from collections import Counter

import Pyxsim
import pytest
from Pyxsim.testers import ComparisonTester

from support.usb_clock import UsbClock
from support.usb_fs_device import DATA1, NAK, OUT, SETUP
from support.usb_hs_device import HighSpeedDevice
from support.usb_packets import ACK, DATA0, IN, data_packet, token


class AsyncDevice(HighSpeedDevice):
    def run(self):
        self.attach()
        assert self.next_token() == token(SETUP, self.address, 0)
        assert self.receive(10) == data_packet(DATA0, bytes([1, 11, 1, 0, 1, 0, 0, 0]))
        self.send(bytes([ACK]))
        assert self.next_token() == token(IN, self.address, 0)
        self.send(data_packet(DATA1, b""))
        assert self.receive(10) == bytes([ACK])

        playback = token(OUT, self.address, 2)
        capture = token(IN, self.address, 4)
        feedback = token(IN, self.address, 5)
        bulk = token(OUT, self.address, 3)
        for tick in range(10):
            # Check the service interval without assuming which slot wins the scan.
            due = {playback, capture}
            if tick < 2:
                due.add(bulk)
            if tick == 8:
                due.add(feedback)
            while due:
                packet = self.next_token()
                if packet == bulk and len(self.sof_starts) == 1 and (tick or bulk not in due):
                    # The bulk packet is refused in microframe 0 each time
                    # the host tries it again there
                    assert self.receive(10) == data_packet(DATA0, bytes([1, 2, 3, 4]))
                    self.send(bytes([NAK]))
                    continue
                assert len(self.sof_starts) == tick + 1, f"Missing transaction in tick {tick}"
                assert packet in due, f"Unexpected packet in tick {tick}: {packet.hex()}"
                due.remove(packet)
                if packet == playback:
                    assert self.receive(10) == data_packet(DATA0, bytes([tick]) + bytes(47))
                elif packet == capture:
                    reply = data_packet(DATA0, bytes(range(tick, tick + 48)))
                    if tick == 4:
                        reply = reply[:-1] + bytes([reply[-1] ^ 1])
                    self.send(reply)
                elif packet == feedback:
                    self.send(data_packet(DATA0, bytes([0, 0, 6, 0])))
                else:
                    assert self.receive(10) == data_packet(DATA0, bytes([1, 2, 3, 4]))
                    self.send(bytes([NAK if tick == 0 else ACK]))

        assert self.next_token() == bulk
        assert self.receive(10) == data_packet(DATA1, bytes([1, 2, 3, 4]))
        self.send(bytes([ACK]))
        # Tick 10 must remain empty, including the expired OUT request.
        for tick, order in [(11, (capture, playback)), (12, (playback, capture))]:
            for expected, offset in zip(order, (20000, 60000 if tick == 11 else 112040)):
                assert self.next_token() == expected
                actual_tick, actual_offset = self.tokens[-1]
                assert actual_tick == tick, self.tokens[-1]
                assert abs(actual_offset - offset) < 500, self.tokens[-1]
                if expected == playback:
                    assert self.receive(10) == data_packet(DATA0, bytes([9]) + bytes(47))
                else:
                    self.send(data_packet(DATA0, bytes(48)))
        # A bulk OUT packet of 512 bytes, which is refused each time, and two
        # timed packets 8 us apart in one microframe. The bulk packet takes
        # 10 us: the host must not try it again between the two.
        refused = data_packet(DATA0, bytes(i & 0xff for i in range(512)))
        refused_ticks, timed, refused_in_tick = set(), [], Counter()
        while True:
            packet = self.next_token()
            if packet == bulk:
                assert self.receive(10) == refused
                if len(timed) == 2:
                    # After the timed packets the host tries the bulk packet
                    # again in the same microframe: it has time for it
                    assert self.tokens[-1][0] == timed[0][0], \
                        f"Bulk packet tried again in tick {self.tokens[-1][0]}, not {timed[0][0]}"
                    self.send(bytes([ACK]))
                    break
                refused_ticks.add(self.tokens[-1][0])
                refused_in_tick[self.tokens[-1][0]] += 1
                self.send(bytes([NAK]))
                continue
            assert len(timed) < 2 and packet == (playback, capture)[len(timed)], \
                f"Unexpected packet {packet.hex()} after {len(timed)} timed packets"
            timed.append(self.tokens[-1])
            if packet == playback:
                # The bulk packet was refused in this microframe before
                assert timed[0][0] in refused_ticks, f"No refused bulk packet in tick {timed[0][0]}"
                assert self.receive(10) == data_packet(DATA0, bytes([9]) + bytes(47))
            else:
                # One time, and not again before the two timed packets: a
                # short retry could also leave them at their offsets
                assert refused_in_tick[timed[0][0]] == 1, \
                    f"{refused_in_tick[timed[0][0]]} refused bulk packets before the timed packets"
                self.send(data_packet(DATA0, bytes(48)))
        assert timed[0][0] == timed[1][0], f"Timed packets in ticks {timed[0][0]} and {timed[1][0]}"
        for (tick, actual), offset in zip(timed, (30000, 38000)):
            assert abs(actual - offset) < 500, f"Timed packet at {actual} ns, not {offset}"
        self.check_timing()
        print("PASS: ten duplex microframes with feedback and bulk retry")


@pytest.mark.parametrize("offset_ns", [0, 5.6, 11.1], ids=lambda offset_ns: f"clock+{offset_ns}ns")
def test_async(build_dir, capfd, offset_ns):
    xe = build_dir / "bin/test_async.xe"
    Pyxsim.build(xe, build_dir=build_dir)
    clock = UsbClock(offset_ns)
    device = AsyncDevice(clock, address=5, script=[])
    tester = ComparisonTester([
        "XUH waiting for device...",
        "FULL speed dev detected!",
        "USB device: attach and host chirp complete",
        "PASS: ten duplex microframes with feedback and bulk retry",
        "PASS: asynchronous transfers and service ticks",
    ], ordered=False)
    assert Pyxsim.run(xe, tester, [clock, device], capfd=capfd, verbosity=2,
                      simargs=["--max-cycles", "20000000"], timeout=1800)
