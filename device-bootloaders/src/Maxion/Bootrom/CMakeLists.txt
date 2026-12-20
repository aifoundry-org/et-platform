# Copyright (c) 2025 Ainekko, Co.
# SPDX-License-Identifier: Apache-2.0

# Maxion boot stub, embedded in SP BL2 as gs_maxion_bootrom_bin from
# maxion_bootrom.h. See README.md.

# No library calls, no writable data, no FP (mstatus.FS is off), stack per
# function bounded; stub.ld checks the placement.
set(MX_STUB_FLAGS -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -Os -std=gnu11
                  -Wall -Wextra -Werror -Wstack-usage=256
                  -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -fno-common -fno-pic
                  -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
                  -ffunction-sections -fdata-sections -g
                  -I${CMAKE_CURRENT_SOURCE_DIR} -nostdlib -nostartfiles -static
                  -T ${CMAKE_CURRENT_SOURCE_DIR}/stub.ld -Wl,--gc-sections -Wl,--no-warn-rwx-segments)

set(MX_STUB_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/entry.S ${CMAKE_CURRENT_SOURCE_DIR}/stub.c)
set(MX_STUB_HEADERS ${CMAKE_CURRENT_SOURCE_DIR}/maxion_stub.h
                    ${CMAKE_CURRENT_SOURCE_DIR}/maxion_stub_layout.h
                    ${CMAKE_CURRENT_SOURCE_DIR}/stub_hw.h)

# Run in the build directory so xxd names the array gs_maxion_bootrom_bin.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/maxion_stub.elf
                          ${CMAKE_CURRENT_BINARY_DIR}/gs_maxion_bootrom.bin
                          ${CMAKE_CURRENT_BINARY_DIR}/maxion_bootrom.h
                   COMMAND ${CMAKE_C_COMPILER} ${MX_STUB_FLAGS} ${MX_STUB_SOURCES} -o maxion_stub.elf
                   COMMAND ${CMAKE_OBJCOPY} -O binary -j .text maxion_stub.elf gs_maxion_bootrom.bin
                   COMMAND xxd -i gs_maxion_bootrom.bin > maxion_bootrom.h
                   COMMAND sed -i "s/unsigned/static unsigned/g" maxion_bootrom.h
                   DEPENDS ${MX_STUB_SOURCES} ${MX_STUB_HEADERS} ${CMAKE_CURRENT_SOURCE_DIR}/stub.ld
                   WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                   VERBATIM)

add_custom_target(maxion_boot_rom ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/maxion_bootrom.h)

# bootrom-dv.S is the RTL cosimulation boot ROM. BL2 does not use it; it is
# assembled here only so that it keeps building. See README.md.
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/maxion_bootrom_dv.elf
                          ${CMAKE_CURRENT_BINARY_DIR}/maxion_bootrom_dv.bin
                   COMMAND ${CMAKE_C_COMPILER} -march=rv64gc -mabi=lp64 -O2 -Wall -nostartfiles -nostdlib
                           -static -fno-common -g -Ttext=10000
                           ${CMAKE_CURRENT_SOURCE_DIR}/bootrom-dv.S -o maxion_bootrom_dv.elf
                   COMMAND ${CMAKE_OBJCOPY} -O binary -j .text maxion_bootrom_dv.elf maxion_bootrom_dv.bin
                   DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bootrom-dv.S
                   WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                   VERBATIM)

add_custom_target(maxion_boot_rom_dv ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/maxion_bootrom_dv.bin)
