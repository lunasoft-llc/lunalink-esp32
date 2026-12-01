#!/bin/sh
# Configure, build and run the host test suite. Used inside the ll-host container.
set -e
cmake -S host -B build-host >/dev/null
cmake --build build-host -j 4
ctest --test-dir build-host --output-on-failure
