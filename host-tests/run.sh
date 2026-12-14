#!/bin/sh
# Builds and runs the host-side protocol tests (no hardware needed).
# Usage: ./host-tests/run.sh   (from the repository root or this folder)
set -e
cd "$(dirname "$0")"
mkdir -p build
${CXX:-g++} -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -g \
    -I stubs -I ../include \
    -DREALMESH_HOST test_main.cpp ../src/RealMeshPacket.cpp ../src/RealMeshRouter.cpp \
    ../src/RealMeshKeys.cpp ../src/RealMeshChannels.cpp ../src/RealMeshAdmin.cpp ../src/RealMeshCrypto.cpp -lcrypto \
    -o build/realmesh_host_tests
./build/realmesh_host_tests
