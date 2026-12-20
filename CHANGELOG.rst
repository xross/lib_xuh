lib_xuh change log
==================

UNRELEASED
----------

  * FIXED:     The high-speed transport cleared the ready flag of IN slot 0
    after any IN transfer, so the slot actually served was polled again
  * FIXED:     The high-speed transport faulted sending an OUT packet of 4
    bytes or more whose length is 1 or 2 more than a multiple of 4
  * FIXED:     The high-speed transport faulted after sending a 1-byte OUT
    packet

0.1.0
-----

  * Initial release
