from pathlib import Path

import pytest


def pytest_addoption(parser):
    parser.addoption("--build-dir", type=Path, default=Path(__file__).parent / "build",
                     help="Configured XCommon CMake build directory for library tests")
    parser.addoption("--adapter-id", default=None,
                     help="XTAG adapter ID of the board for hardware tests, which are "
                          "skipped without it")
    parser.addoption("--bt-build-dir", type=Path,
                     default=Path(__file__).parents[1] / "build-bt",
                     help="Configured XCommon CMake build directory of examples/app_xuh_bt")


@pytest.fixture(scope="session")
def adapter_id(request):
    adapter = request.config.getoption("--adapter-id")
    if not adapter:
        pytest.skip("Hardware test: give --adapter-id to run it")
    return adapter


@pytest.fixture(scope="session")
def build_dir(request):
    directory = request.config.getoption("--build-dir").resolve()
    if not (directory / "CMakeCache.txt").is_file():
        pytest.fail(f"Configure tests/ with XCommon CMake first: missing {directory / 'CMakeCache.txt'}")
    return directory
