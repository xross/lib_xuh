
# XMOS Library Agent Guidance

Before making changes, read the repository-specific guidance below and the
[XMOS agent instructions](https://github.com/xmos/xskills/blob/main/AGENTS.md).
Follow the central instructions to identify and consult relevant xskills guidance.

If central guidance is inaccessible, use this repository's README and relevant
documentation, preserve existing APIs and compatibility requirements, and report
the access limitation and any material verification gaps.

## Repository-Specific Guidance

<!--
Add only information specific to this repository, such as supported targets,
required toolchain versions, hardware constraints, build and test commands,
and compatibility or legacy requirements. Link to existing repository
documentation where appropriate; do not duplicate shared xskills instructions.
-->

- Targets XCORE.AI (XK-EVK-XU316) with XTC Tools 15.3.1. Build applications
  with `-mno-dual-issue`: the assembly entry points use the single-issue
  calling convention.
- `XUH_Manager.xc`, `XUH_EpFun.c` and the I/O loop share the endpoint
  structure in `xuh_ep_info.h` (documented in `XUH_Manager_IoLoop.S`).
  Append fields; never insert or reorder them.
- Tests: see `tests/README.rst`.
- `CHANGELOG.rst`: the items of each section are in alphabetical order of
  their first word (`ADDED`, `CHANGED`, `FIXED`, ...) and then of their
  text. Put a new item at its place in that order, not at the top: two
  branches that each add an item then do not change the same lines.
- Say "thread", not "logical core", in comments and documents.
- The XS3 `crc32`/`crc8` instructions shift data in behind the CRC. USB CRC16
  starts from `0xf335` and ends with 32 zero bits; a good received packet then
  leaves `0xb001` (see `XUH_Manager_IoLoop.S`).
- One I/O loop serves both bus speeds. After changing it run
  `tests/test_hs_load.py`, which checks high-speed timing at 85 MIPS: a pass
  with few threads busy, or a few packets, does not show that it is met.
- On XS3 the line-state flags are swapped, so a full-speed attach prints
  `LOW speed dev detected!` on hardware (and `FULL speed` in the simulator).
