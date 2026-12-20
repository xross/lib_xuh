lib_xuh simulator tests
=======================

The simulator tests run the real XUH manager and transfer code against small
Python device peers at the digital UTMI boundary. They do not model a physical
cable, enumerate a complete device, or require attached hardware. A hardware
test, skipped by default, is described below.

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

``test_short_bulk_in`` binds endpoint slot 1 to endpoint 4 at address 5. The peer
checks the host's IN token and CRC5, returns a seven-byte DATA0 packet with CRC16,
and checks the host ACK. The application checks the byte count, payload and guard
bytes around receive storage, and the peer checks that only start-of-frame
packets follow the transfer. Both peer waits and the simulator run are bounded;
success requires the packet checks and application completion messages, not just
reaching the cycle limit.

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

``test_hs_load`` sends and receives high-speed packets of 512 bytes and of every
tail length while six other threads run without waiting. That leaves the host
600 / 7 = 85.7 MIPS, close to the least it supports. The time at which its
thread gets its turn, relative to the USB clock, repeats every seven ticks, so
the test uses more packets than that: some timing faults show at only one
of those phases. It is run with the USB clock at three offsets from the core
clock.

``test_slots`` runs at both speeds. The peer refuses every packet of a transfer
on one slot, and checks that transfers on the last OUT and IN slots still get
their turn. It also checks that the host waits for the recovery period, which
its build shortens to 1 ms, between the reset and the first transaction.

During the second bus reset the high-speed peers give a K of 1 us before their
chirp, which the host must ignore.

The peers for these tests and ``test_fs_transfers`` also check that
start-of-frame packets do not drift, and the high-speed one
(``support/usb_hs_device.py``) that the host's ACK and data packets come within
400 ns.

``pytest.ini`` selects this library suite by default. The player's native and
pipeline fixtures live in the separate ``sw_usb_media_player`` repository.

Hardware test
-------------

``test_bt_hardware`` runs ``examples/app_xuh_bt`` on an XK-EVK-XU316 with a
Realtek RTL8761BU USB Bluetooth adapter (an ASUS USB-BT500) in its USB host
port, and checks the adapter, the firmware load, the controller's address, an
ACL packet looped back through the controller and the LE scan. It is skipped
unless ``--adapter-id`` names the board's XTAG. Configure
the example first, with the firmware files if they are to be loaded; the
default build directory is ``build-bt``::

    cmake -G "Unix Makefiles" -S examples/app_xuh_bt -B build-bt \
          -DXUH_BT_FIRMWARE=/path/to/rtl8761bu_fw.bin \
          -DXUH_BT_CONFIG=/path/to/rtl8761bu_config.bin
    python -m pytest tests/test_bt_hardware.py --adapter-id <XTAG ID> --bt-build-dir build-bt -v
