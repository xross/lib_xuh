lib_xuh simulator tests
=======================

The simulator tests run the real XUH manager and transfer code against small
Python device peers at the digital UTMI boundary. They do not model a physical
cable, enumerate a complete device, or require attached hardware.

Activate XTC Tools 15.3.1 and a Python virtual environment, then run from the
repository root::

    python -m pip install -r tests/requirements.txt
    cmake -G "Unix Makefiles" -S tests -B build-tests
    python -m pytest tests --build-dir build-tests -v

The XS3 fixture uses a 600 MHz system clock, a 100 MHz reference clock and a
60 MHz Python-driven USB clock. Its FB265 simulator package exposes the pins
used to observe UTMI traffic. It is compiled in single-issue mode to match the
host assembly entry points. A simulator-only define reduces connection debounce
to 100 microseconds; normal builds keep the existing 100 millisecond debounce.

Each simulation ends at its ``--max-cycles`` limit at the latest. The process
timeout of 30 minutes is only a guard against a simulator that does not end: a
loaded host can run a simulation several times slower than an idle one.

``test_short_bulk_in`` binds endpoint slot 1 to endpoint 4 at address 5. The peer
checks the host's IN token and CRC5, returns a seven-byte DATA0 packet with CRC16,
and checks the host ACK. The application checks the byte count, payload and guard
bytes around receive storage, and the peer checks that only start-of-frame
packets follow the transfer. Both peer waits and the simulator run are bounded;
success requires the packet checks and application completion messages, not just
reaching the cycle limit.

``test_host_child`` runs the host core against a peer with three devices on
one high-speed bus (``support/usb_bus.py``), which answer control transfers.
It enumerates the first device and two children, and checks that control
transfers and data slots use the address of their device, that a control
endpoint with 8-byte packets works beside ones with 64, and that two tasks
that make control transfers to two devices do not mix their stages. The peer
fails the test if a control transfer starts while another is in progress. It
also fails the test for a data packet with the wrong data toggle: the test
gives back the slot of an endpoint after three packets and claims it again,
and checks that the host core sends ``ClearFeature(ENDPOINT_HALT)`` for the
endpoints that get a slot again, and for no other. A claim of an endpoint
that has a slot fails with no request to the device, and a claim is good
when the device answers that request with STALL.

``test_hub_find`` checks ``XUH_Host_WaitForClass()`` for a mass storage
device in five cases: the device is on the host port, it is behind a hub
(after a port with no device and a device of another class, and before a
device that must not be reset), no such device is behind the hub (and the
ports with no device do not change the device that the call describes), a
device behind the hub gives no answer (the call then goes on to the other
ports and gives that fault as its result), and the device on the host port is
neither.

``test_hub`` runs the hub driver against a peer with a seven-port hub
(``Hub`` in ``support/usb_bus.py``): high-speed devices on ports 1 and 4, no
device on port 2, a full-speed device on port 3, a device on port 5 that
leaves during the reset of its port, a device on port 6 that gives no answer
and a low-speed device on port 7. It checks the port power, that the driver
waits for the end of each port reset, the enumeration of the two high-speed
devices and, with split transactions, of the full-speed device, control and
bulk transfers to that device, the results for the other ports, that a port
with a device that is not used is disabled again, and the status change
reports after the peer takes a device off its port and puts a new device on
a port. The connection of the new device changes again at first, and the
test checks that the driver resets the port only when it is stable. The
full-speed device and one high-speed device give no answer after their first
port reset, and one device at each try: the test checks that the driver
resets the port again, three times at most. One status read fails during a
port reset: the test checks that the next call, for another port, waits for
the end of that reset and disables the port, and the peer fails the test for
a port reset during the reset of a port.

In the same test, the device on port 1 connects only a moment before the
driver clears the connection reports at the open. The peer fails the test if a
port is reset less than ``XUH_HUB_CONNECT_TICKS`` (1 ms in this build) after
its connection changed. The first status change report of the peer has no
data: the test checks that the driver gives an error for it, and gets the
change with the next report. Three more cases are for a connection that
changes at a bad time. After the device on port 5 left during its reset, the
connection report stays, and the next call clears it. The connection of port
6 changes during a try that fails: the driver does not reset the port again
in that call. The device that the test takes off port 4 comes back just
before the driver clears the report of that: the driver reads the status
again after the clear and enumerates the device.

``test_hs_bulk_out`` sends high-speed OUT packets of 0 to 10, 13 and 18 bytes
to a peer that checks each token, data PID, payload and CRC16, and ACKs it.

``test_fs_transfers`` runs the transport against a full-speed peer
(``support/usb_fs_device.py``), which does not chirp during the reset and moves
one byte every 40 UTMI clocks in each direction, as a full-speed PHY does, and
drops RxActive one clock after the last byte, as the high-speed peer does. One
run makes a scripted sequence of transfers: IN packets that end at each
position in a word, a NAK, a repeated data toggle, a corrupted CRC, a 64-byte
packet, OUT packets of 13, 0 and 6 bytes, a STALL and a device that does not
answer. Its build shortens the reset and the period after it. It takes about
a minute.

``test_answers`` runs at both speeds, with one application and script. The peer
gives each answer that a device can: data packets of several lengths, NAK, NYET,
STALL, silence, a repeated toggle, a bad CRC and an unexpected packet. A good
transfer after each error checks that the transport recovers.

``test_addresses`` binds slots to two device addresses on one high-speed bus,
with the same endpoint numbers. The peer checks the address in every token and
the data toggle of each slot. It also checks control transfers on slots other
than slot 0, to address 0 and then to a new address, while it answers an IN
from the other device with NAK. It checks that the host tries that IN again
in the microframe of a refusal, and not sooner than 10 µs after it.

``test_async`` uses one polling client and five busy threads. With the
manager, this gives seven active threads (85.7 MIPS each). The test runs at
USB clock offsets of 0, 5.6 and 11.1 ns. The peer checks the ACK time for a
zero-length DATA1 status packet after SETUP. It then checks 48-byte ISO IN
and OUT packets in each of ten consecutive microframes. It injects a CRC
error, checks feedback in microframe eight, and NAKs a bulk OUT once. The
client leaves the bulk result unread during duplex traffic, checks the
original service tick, and switches back to blocking OUT with the next
data PID. The peer then checks that an expired ISO request sends no token.
At the end the peer refuses a bulk OUT packet of 512 bytes each time, and the
client queues two timed ISO packets 8 µs apart in one microframe: the peer
checks that both are at their offsets, so the host did not try the bulk
packet again between them.
It checks a request with insufficient timer lead time, followed by timed
ISO pairs in both orders (20 and 60 µs, then 20 and 112.04 µs). The
UTMI tolerance is 500 ns. A 48-byte IN request one reference tick beyond
the latest allowed offset must be rejected.

``test_hs_load`` sends and receives high-speed packets of 512 bytes and of every
tail length while six other threads run without waiting. That leaves the host
600 / 7 = 85.7 MIPS during a transfer, close to the least it supports. A burst
of 16 full OUT packets crosses a microframe boundary. The peer checks that
multiple packets fit in one microframe, that some start at least 75 µs after
SOF and that no token starts in the last 30 µs. The test runs at three USB
clock offsets. The UTMI peer models byte transfers, not physical bit stuffing.
``test_hs_load_14`` is the same application with seven slots in each direction,
for a long slot scan, at one clock offset.
``test_hs_load_interval`` is that application with five of the IN slots as
interrupt endpoints with service intervals of 1, 2, 4, 8 and 16 microframes.
The peer refuses each of their packets, so the slots sleep, and the scheduler
wakes them at their intervals while the load runs. The peer makes the same
timing checks, also for the tokens of those slots. It gets the tick number of
the host from the frame number in each start of frame, and checks that no
slot is tried again before the next tick that is a multiple of its interval,
and that no slot is starved.

``test_hs_iso`` alternates ISO OUT and IN in the same high-speed microframe
with six busy threads at the same three clock offsets as ``test_hs_load``.
It checks DATA0, no handshakes or retries, packet
lengths from zero to 1024 bytes, feedback every eight microframes, and
recovery after size, CRC, PID, handshake and timeout errors. The peer also
sends a malformed 1056-byte payload. The client checks the buffer guard,
then rebinds both slots for bulk transfers and checks ACKs and toggles.

``test_hs_iso_hbw`` checks high-bandwidth ISO endpoints with two and three
transactions in a microframe, with six busy threads at the same three clock
offsets. For OUT, the peer checks the tokens, the data PIDs (MDATA, then
DATA0, DATA1 or DATA2 for the number of transactions) and the bytes of each
transaction, for lengths at each limit and for a transaction size that is
not a multiple of four. For IN, the peer answers with DATA2, DATA1 and DATA0
packets of different lengths, also lengths that are not whole words, and the
client checks that the data is in one piece. The test has data PIDs that are
out of order, one transaction more than the endpoint has, a transaction with
too many bytes, a transaction with no answer and a transaction with a bad
CRC. The peer checks that all the transactions of an interval are in one
microframe, that the host sends no token after an error, and the gap before
each token after the first. Timed intervals are at the latest offset that
``XUH_SubmitIsoAt()`` accepts. Then the client asks for intervals of three
full transactions at different times in a microframe: the peer checks that
the host starts none that it cannot complete before the next start of frame.

``test_interval`` runs at both speeds. One IN slot has a service interval.
The peer refuses its packet three times, and checks that the host tries again
only in ticks that are a multiple of the interval, in each of those, and that
bulk OUT packets on another slot go out meanwhile. It also checks that a new
transfer is tried at once, and that a slot bound again has no interval.

``test_cancel`` runs at both speeds. The peer refuses each packet until the
client cancels the transfer, and checks that the host then stops its tries.
The cases are a polled IN, an IN that is waited for, an IN on a slot that
sleeps for its service interval, an OUT (the next OUT has the same data
toggle), a blocking IN cancelled from another task and, at high speed, a timed
ISO IN. It also checks that the slot works afterwards, and that a request that
comes after the transfer completed changes neither that result nor the next
transfer.

``test_split`` makes control and bulk transfers with split transactions to a
full-speed device behind the hub of ``support/usb_bus.py``, whose model of a
transaction translator keeps the result of each start-split until a
complete-split collects it. The peer checks each SPLIT token and the gap to
the token after it, that the host sends no handshake for the data of a
complete-split, and that no result stays in the hub. The test has start-splits
that the hub refuses, packets that the device refuses, a complete-split that
comes before the hub has the result, data with a bad CRC, a STALL, transfers
to a high-speed device meanwhile, a cancelled transfer, and a hub that gives
no answer to a start-split or to a complete-split, an ERR answer to a
complete-split of a bulk IN, which is an error, and a bulk IN packet that
the device sends a second time, which the host must drop with no handshake
before it gets the next packet with a new start-split. The peer also checks that
each complete-split comes in a later microframe than the split before it.

``test_split_interrupt`` reads an interrupt IN endpoint of the full-speed
device with split transactions. The peer checks that each start-split is in
the first microframe of a frame at the interval of the endpoint, and each
complete-split two to four microframes after it. The test has data in one
part and in two parts (which the hub gives with the PID MDATA first), a result
that the hub has late, a start-split that the hub does not see, frames with
no data, intervals of 1 and 4 frames, a cancelled transfer and a STALL, with
control transfers to the same device meanwhile. The two parts have lengths
that end at a word boundary and lengths that do not. In the simulator the
I/O loop always takes the event of the last word of a packet before the event
of the end of the packet, so the other order, which hardware can have, is not
tested here. The test also gives the
slots no turn for one, three and four microframes after a start-split, as
when other slots fill the bus: it changes the time that the scheduler keeps
free in each tick. The peer checks that the complete-splits are still two to
four microframes after the start-split, and the test checks that the transfer
ends with ``XUH_XFER_ERR_MISSED`` when there was no turn in all of them. For
data with a bad CRC from the hub, in a packet in one part and in the first of
two parts, the test checks that the transfer ends with ``XUH_XFER_ERR_CRC``,
and the peer checks that no complete-split comes after it.

``test_slots`` runs at both speeds. The peer refuses every packet of a transfer
on one slot, and checks that transfers on the last OUT and IN slots still get
their turn. It checks the reset recovery period (shortened to 1 ms in this
build). At high speed, the peer also refuses the first packet on the last OUT
slot. It checks that a refused slot is tried again in the same microframe,
but not sooner than 10 µs after the refusal, and that other transfers can
complete in a microframe with a NAK. At full speed
it checks at most one transaction per tick and none in the last tick of a frame.
``test_slots_14`` is the same application with seven slots in each direction,
at high speed: the transfers are then on the seventh slots. It also checks
the latest offset that a timed ISO packet can have with that number of slots.

During the second bus reset the high-speed peers give a K of 1 us before their
chirp, which the host must ignore.

The peers for these tests and ``test_fs_transfers`` also check that
start-of-frame packets do not drift, and the high-speed one
(``support/usb_hs_device.py``) that the host's ACK and data packets come within
400 ns.

``test_in_transfer_wait`` checks IN transfers that are started and waited for
separately, against a full-speed peer with two endpoints that NAKs until it is
due to answer: a wait that times out and leaves the transfer active, a wait on
two transfers that neither, then each, completes, a STALL returned to
``XUH_InTransfer_Complete()``, and waits on slots with no transfer started.

``pytest.ini`` selects this library suite by default. The player's native and
pipeline fixtures live in the separate ``sw_usb_media_player`` repository.
