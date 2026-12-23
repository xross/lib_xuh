"""Full-speed UTMI device peer for the real XUH host transport.

Like BulkInDevice, this models the digital PHY boundary, not a cable. A
full-speed PHY moves one byte every 40 clocks of the 60 MHz UTMI clock, so the
peer accepts transmitted bytes (TxReady) and presents received bytes (RxValid)
at that rate. All waits are bounded in simulated time.

The peer follows a script: one step for each host transaction after the
start-of-frame packets, which it checks and otherwise ignores.
"""
import sys

from Pyxsim import SimThread

from .usb_packets import ACK, DATA0, IN, SOF, crc5, crc16, data_packet, token

OUT, SETUP, DATA1, NAK, STALL = 0xe1, 0x2d, 0x4b, 0x5a, 0x1e
FS_BYTE_CLOCKS = 40
FS_PER_NS = 1_000_000  # Femtoseconds, the unit of simulated time


class FullSpeedDevice(SimThread):
    txd = "tile[0]:XS1_PORT_8A"
    txv = "tile[0]:XS1_PORT_1K"
    txrdy = "tile[0]:XS1_PORT_1H"
    speed = "full-speed"
    sof_period_ns = 1_000_000

    def __init__(self, clock, address, script, eop_clocks=1):
        """`script`: (kind, endpoint, argument) steps, in order:
          ("in", ep, (pid, payload)): answer the IN token with a DATA packet
                                     and expect an ACK
          ("in", ep, (pid, payload, "bad-crc")): answer with a corrupted CRC;
                                     the host must not answer, so the next
                                     packet after any SOFs is another token
          ("in", ep, NAK) or ("in", ep, STALL): answer with that handshake
          ("in", ep, None): do not answer
          ("in", ep, bytes): answer with this packet, and expect no ACK
          ("out", ep, (pid, payload)): expect this DATA packet, answer ACK
          ("out", ep, (pid, payload, answer)): the same, but answer with this
                                     handshake, or bytes, or None for silence
        """
        self.clock = clock
        self.address = address
        self.script = script
        # UTMI clocks from the last byte's RxValid to RxActive falling. One,
        # as for the high-speed peer: RxActive falls as the last byte arrives,
        # so the host sees the two events together.
        self.eop_clocks = eop_clocks
        self.sof_starts = []

    def until(self, predicate, timeout_us, reason):
        deadline = self.xsi.get_time() + timeout_us * 1_000_000_000
        self.wait(lambda xsi: predicate() or xsi.get_time() >= deadline)
        assert predicate(), f"USB device timed out: {reason}"

    def cycles(self, count):
        for _ in range(count):
            self.until(lambda: self.clock.high, 1, "clock high")
            self.until(lambda: not self.clock.high, 1, "clock low")

    def receive(self, timeout_us, max_bytes=1100):
        """One host packet, accepting a byte every FS_BYTE_CLOCKS clocks."""
        self.until(lambda: self.xsi.sample_port_pins(self.txv) == 1, timeout_us, "host packet")
        start = self.xsi.get_time()
        packet = bytearray()
        while True:
            self.until(lambda: not self.clock.high, 1, "packet clock low")
            self.xsi.drive_port_pins(self.txrdy, 1)
            self.until(lambda: self.clock.high, 1, "packet sample edge")
            if not self.xsi.sample_port_pins(self.txv):
                break
            assert len(packet) < max_bytes, "Host packet exceeded its bound"
            packet.append(self.xsi.sample_port_pins(self.txd))
            self.until(lambda: not self.clock.high, 1, "packet clock low")
            self.xsi.drive_port_pins(self.txrdy, 0)
            self.cycles(FS_BYTE_CLOCKS - 1)
        self.xsi.drive_port_pins(self.txrdy, 0)
        if packet[0] == SOF:
            self.sof_starts.append(start)
        return bytes(packet)

    def send(self, packet):
        """One device packet, presenting a byte every FS_BYTE_CLOCKS clocks."""
        self.cycles(4)
        self.xsi.drive_periph_pin("XS1_USB_RXA", 1)
        self.cycles(5)
        for index, byte in enumerate(packet):
            assert not self.xsi.sample_port_pins(self.txv), "Host transmitted during device reply"
            self.xsi.drive_periph_pin("XS1_USB_RXD", byte)
            self.xsi.drive_periph_pin("XS1_USB_RXV", 1)
            self.cycles(1)
            self.xsi.drive_periph_pin("XS1_USB_RXV", 0)
            if index < len(packet) - 1:
                self.cycles(FS_BYTE_CLOCKS - 1)
        self.cycles(self.eop_clocks - 1)  # End of packet
        self.xsi.drive_periph_pin("XS1_USB_RXA", 0)

    def attach(self):
        for pin in ("XS1_USB_RXA", "XS1_USB_RXV", "XS1_USB_RXE", "XS1_USB_RXD", "XS1_USB_LS"):
            self.xsi.drive_periph_pin(pin, 0)
        self.xsi.drive_port_pins(self.txrdy, 0)
        self.until(lambda: self.xsi.sample_periph_pin("XS1_USB_XCVRSEL") == 1 and
                   self.xsi.sample_periph_pin("XS1_USB_TERMSEL") == 1, 500, "host attach detection")
        self.xsi.drive_periph_pin("XS1_USB_LS", 1)  # Pull-up on D+: a full-speed device
        self.until(lambda: self.xsi.sample_periph_pin("XS1_USB_XCVRSEL") == 0 and
                   self.xsi.sample_periph_pin("XS1_USB_TERMSEL") == 0, 500, "host reset")
        self.xsi.drive_periph_pin("XS1_USB_LS", 0)  # SE0 during reset; no chirp
        self.until(lambda: self.xsi.sample_periph_pin("XS1_USB_XCVRSEL") == 1 and
                   self.xsi.sample_periph_pin("XS1_USB_TERMSEL") == 1, 500,
                   "host full-speed mode after reset")
        self.xsi.drive_periph_pin("XS1_USB_LS", 1)  # Idle J
        print("USB device: full-speed attach and reset complete")

    def next_token(self):
        """The next host packet that is not a start of frame"""
        for _ in range(16):
            packet = self.receive(timeout_us=1200)
            if packet[0] != SOF:
                return packet
            assert len(packet) == 3, f"Malformed SOF: {packet.hex()}"
            frame = packet[1] | ((packet[2] & 7) << 8)
            assert packet[2] >> 3 == crc5(frame), "Incorrect SOF CRC5"
        raise AssertionError("Host sent SOFs but no transaction")

    def run(self):
        self.attach()
        self.run_script()
        self.check_timing()
        print(f"PASS: USB device completed {len(self.script)} {self.speed} transactions")

    def check_timing(self):
        """SOFs start every sof_period_ns, without drift."""
        period = self.sof_period_ns
        errors = [(t - self.sof_starts[0]) / FS_PER_NS % period for t in self.sof_starts]
        errors = [t if t < period / 2 else t - period for t in errors]
        worst = max(errors, key=abs)
        print(f"SOFs within {abs(worst):.0f} ns of their times, over {len(errors)}", file=sys.stderr)
        assert abs(worst) <= 100, f"SOF {worst:.0f} ns from its time"

    def run_script(self):
        for step, (kind, endpoint, argument) in enumerate(self.script):
            packet = self.next_token()
            expected = token(IN if kind == "in" else OUT, self.address, endpoint)
            assert packet == expected, f"Step {step}: token {packet.hex()} != {expected.hex()}"
            if kind == "in":
                if argument is None:
                    continue  # Silent: the host must time out
                if argument in (NAK, STALL):
                    argument = bytes((argument,))
                if isinstance(argument, bytes):
                    self.send(argument)
                    continue
                pid, payload = argument[:2]
                packet = data_packet(pid, payload)
                if argument[2:] == ("bad-crc",):
                    self.send(packet[:-1] + bytes((packet[-1] ^ 0xff,)))
                    continue
                self.send(packet)
                reply = self.receive(timeout_us=10)
                assert reply == bytes((ACK,)), f"Step {step}: host did not ACK: {reply.hex()}"
            else:
                pid, payload = argument[:2]
                answer = argument[2] if len(argument) > 2 else ACK
                reply = self.receive(timeout_us=10)
                assert reply[0] == pid, f"Step {step}: data PID {reply[0]:02x} != {pid:02x}"
                assert reply[1:-2] == payload, f"Step {step}: OUT data {reply[1:-2].hex()}"
                assert int.from_bytes(reply[-2:], "little") == crc16(payload), \
                    f"Step {step}: OUT data CRC16"
                if answer is not None:
                    self.send(answer if isinstance(answer, bytes) else bytes((answer,)))
