#!/usr/bin/env python3
# Copyright (c) 2025 Ainekko, Co.
# SPDX-License-Identifier: Apache-2.0
"""Run the Maxion boot stub image in Unicorn and check its device traces.

Each scenario boots one or more harts on a model of the Maxion boot RAM,
mailbox, UART1 and CLINT, and records every device access, UART byte, wfi,
dret, exception and handoff. The trace must match emulate.expected. The
checks also reject:

  - mailbox accesses that aren't 32 bits wide
  - boot RAM writes outside the hart's own stack slot
  - exceptions in debug mode, and dret with an unexpected dcsr

Unicorn (QEMU) has no debug mode and doesn't deliver guest exceptions to
mtvec, so the code hook emulates csrw dcsr/dpc, dret, the read-only ID CSRs
and an illegal-instruction trap at BAD_ENTRY. Any other exception fails the
run. Requires the unicorn Python package.

usage: emulate.py [--update] gs_maxion_bootrom.bin
"""
import json
import os
import struct
import sys

from unicorn import (UC_ARCH_RISCV, UC_HOOK_CODE, UC_HOOK_INTR, UC_HOOK_MEM_READ,
                     UC_HOOK_MEM_WRITE, UC_MEM_WRITE, UC_MODE_RISCV64, Uc, UcError)
from unicorn.riscv_const import UC_RISCV_REG_A0, UC_RISCV_REG_MTVEC, UC_RISCV_REG_PC, \
    UC_RISCV_REG_SP, UC_RISCV_REG_X0

BOOT_RAM, BOOT_RAM_SIZE = 0x10000, 0x2000
PARAM, PARAM_MAGIC = 0x11F80, 0x3150544F4F42584D
STACK_TOP, STACK_SIZE = PARAM, 0x200
MBOX, UART, CLINT, MTIME = 0x30000000, 0x12007000, 0x02000000, 0x0200BFF8
MB_MTVEC = 0xC0
PROBE, PROBE_VALUE = 0x8000001000, 0x1122334455667788
ENTRY, BAD_ENTRY, DTB = 0x8004200000, 0x8005000000, 0x8004000000
MTIME_VALUE = 0x12345678
IDS = {0xF11: 0x5E5, 0xF12: 0x8000000000000002, 0xF13: 1}  # mvendorid, marchid, mimpid
CSR_MHARTID, CSR_DCSR, CSR_DPC = 0xF14, 0x7B0, 0x7B1
CSR_TRAP = {0x341: 'mepc', 0x342: 'mcause', 0x343: 'mtval'}
ILLEGAL_INSN = 0xC0001073  # unimp
DRET, WFI = 0x7B200073, 0x10500073
MAX_INSNS = 200000


class Failure(Exception):
    pass


class Machine:
    """Devices shared by all harts of one scenario."""

    def __init__(self, image, params):
        self.image = image
        self.params = dict(params)
        self.mbox = bytearray(0x1000)
        self.trace = []

    def param_block(self):
        p = self.params
        return struct.pack('<6Q', p.get('magic', PARAM_MAGIC), p.get('entry', 0), DTB,
                           p.get('hartmask', 0), p.get('flags', 0), p.get('probe', 0))


def run_hart(machine, hartid, wakes):
    """Boot one hart. wakes maps the n-th wfi (1-based) to a parameter update,
    or None to continue; the hart stops at the first wfi not in wakes."""
    uc = Uc(UC_ARCH_RISCV, UC_MODE_RISCV64)
    trace = machine.trace
    slot = hartid & 3
    st = {'debug': True, 'dcsr': None, 'dpc': None, 'wfi': 0, 'low_sp': STACK_TOP,
          'uart': '', 'mepc': 0, 'mcause': 0, 'mtval': 0}

    def ev(*e):
        if e[0] != 'uart' and st['uart']:
            trace.append(('uart', st['uart']))
            st['uart'] = ''
        if e[0] == 'uart':
            st['uart'] += e[1]
        else:
            trace.append(e)

    uc.mem_map(BOOT_RAM, BOOT_RAM_SIZE)
    uc.mem_write(BOOT_RAM, b'\xa5' * BOOT_RAM_SIZE)
    uc.mem_write(BOOT_RAM, machine.image)
    uc.mem_write(PARAM, machine.param_block())
    for page in (PROBE, ENTRY, BAD_ENTRY):
        uc.mem_map(page & ~0xFFF, 0x1000)
    uc.mem_write(PROBE, struct.pack('<Q', PROBE_VALUE))
    uc.mem_write(ENTRY, struct.pack('<I', 0x0000006F))  # j . (the hook stops first)
    uc.mem_write(BAD_ENTRY, struct.pack('<I', ILLEGAL_INSN))

    def mbox_read(uc_, off, size, _):
        return int.from_bytes(machine.mbox[off:off + size], 'little')

    def mbox_write(uc_, off, size, value, _):
        machine.mbox[off:off + size] = value.to_bytes(size, 'little')

    def uart_read(uc_, off, size, _):
        if off != 0x14:
            raise Failure(f'UART read at +{off:#x}')
        return 0x20

    def uart_write(uc_, off, size, value, _):
        if off == 0x00:
            ev('uart', chr(value & 0xFF))
        elif off == 0x04:
            ev('uart_ier', value)
        else:
            raise Failure(f'UART write at +{off:#x}')

    def clint_read(uc_, off, size, _):
        return (MTIME_VALUE >> (8 * (off - (MTIME - CLINT)))) & ((1 << (8 * size)) - 1)

    def clint_write(uc_, off, size, value, _):
        ev('clint_w', off, value)

    uc.mmio_map(MBOX, 0x1000, mbox_read, None, mbox_write, None)
    uc.mmio_map(UART, 0x1000, uart_read, None, uart_write, None)
    uc.mmio_map(CLINT, 0x10000, clint_read, None, clint_write, None)

    def mem(uc_, access, addr, size, value, _):
        write = access == UC_MEM_WRITE
        if MBOX <= addr < MBOX + 0x1000:
            if size != 4:
                raise Failure(f'{size}-byte mailbox access at +{addr - MBOX:#x}')
            if write:
                ev('mb_w', addr - MBOX, value & 0xFFFFFFFF)
            else:
                ev('mb_r', addr - MBOX)
        elif addr == MTIME and not write:
            ev('mtime_r', size)
        elif CLINT <= addr < CLINT + 0x10000 and not write:
            raise Failure(f'CLINT read at {addr:#x}')
        elif PARAM <= addr < PARAM + 0x80:
            if write:
                raise Failure(f'stub wrote the parameter block at {addr:#x}')
            ev('param_r', addr - PARAM, size)
        elif BOOT_RAM <= addr < PARAM and write:
            lo, hi = STACK_TOP - (slot + 1) * STACK_SIZE, STACK_TOP - slot * STACK_SIZE
            if not lo <= addr < hi:
                raise Failure(f'boot RAM write at {addr:#x} outside slot {slot} stack')
            st['low_sp'] = min(st['low_sp'], addr)
        elif PROBE <= addr < PROBE + 8:
            ev('probe_r', size)

    uc.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, mem)

    def code(uc_, addr, size, _):
        if addr == ENTRY:
            ev('jump', *(uc_.reg_read(UC_RISCV_REG_A0 + i) for i in range(3)))
            uc_.emu_stop()
            return
        if addr == BAD_ENTRY:
            ev('exception', 2)
            st.update(mepc=addr, mcause=2, mtval=ILLEGAL_INSN)
            uc_.reg_write(UC_RISCV_REG_PC, uc_.reg_read(UC_RISCV_REG_MTVEC))
            return
        if size != 4:
            return
        word = int.from_bytes(uc_.mem_read(addr, 4), 'little')
        if word == DRET:
            if not st['debug'] or st['dcsr'] != 0x603 or st['dpc'] is None:
                raise Failure(f'dret at {addr:#x}: debug={st["debug"]} dcsr={st["dcsr"]}')
            st['debug'] = False
            ev('dret')
            uc_.reg_write(UC_RISCV_REG_PC, st['dpc'])
            return
        if word == WFI:
            st['wfi'] += 1
            ev('wfi')
            if st['wfi'] not in wakes:
                uc_.emu_stop()
                return
            update = wakes[st['wfi']]
            if update is not None:
                machine.params.update(update)
                uc_.mem_write(PARAM, machine.param_block())
            uc_.reg_write(UC_RISCV_REG_PC, addr + 4)
            return
        if word & 0x7F != 0x73:
            return
        csr, funct3, rd, rs1 = word >> 20, (word >> 12) & 7, (word >> 7) & 31, (word >> 15) & 31
        if csr not in (CSR_MHARTID, CSR_DCSR, CSR_DPC, *IDS, *CSR_TRAP) or funct3 == 0:
            return
        if csr in (CSR_DCSR, CSR_DPC):
            if funct3 != 1 or rd != 0 or not st['debug']:
                raise Failure(f'unexpected access to CSR {csr:#x} at {addr:#x}')
            st['dcsr' if csr == CSR_DCSR else 'dpc'] = uc_.reg_read(UC_RISCV_REG_X0 + rs1)
        else:
            if funct3 != 2 or rs1 != 0:
                raise Failure(f'unexpected write to CSR {csr:#x} at {addr:#x}')
            if rd:
                value = hartid if csr == CSR_MHARTID else IDS.get(csr) or st[CSR_TRAP.get(csr)]
                uc_.reg_write(UC_RISCV_REG_X0 + rd, value)
        uc_.reg_write(UC_RISCV_REG_PC, addr + 4)

    uc.hook_add(UC_HOOK_CODE, code)

    def intr(uc_, intno, _):
        mode = 'debug mode' if st['debug'] else 'the stub'
        raise Failure(f'exception {intno} in {mode} at pc={uc_.reg_read(UC_RISCV_REG_PC):#x}')

    uc.hook_add(UC_HOOK_INTR, intr)

    ev('hart', hartid)
    try:
        uc.emu_start(BOOT_RAM, 0, count=MAX_INSNS)
    except UcError as e:
        raise Failure(f'hart {hartid}: {e} at pc={uc.reg_read(UC_RISCV_REG_PC):#x}') from e
    if not trace[-1][0] in ('jump', 'wfi'):
        ev('stopped', 'instruction limit')
    ev('end')
    mtvec = uc.reg_read(UC_RISCV_REG_MTVEC)
    return {'mtvec': mtvec, 'stack': STACK_TOP - slot * STACK_SIZE - st['low_sp'],
            'sp': uc.reg_read(UC_RISCV_REG_SP)}


def run(image, scenario):
    machine = Machine(image, scenario['params'])
    info = [run_hart(machine, hartid, wakes) for hartid, wakes in scenario['harts']]
    # The trap vector address differs between images; compare it symbolically.
    mtvecs = {i['mtvec'] & 0xFFFFFFFF for i in info}
    trace = [('mb_w', MB_MTVEC, 'mtvec') if e[0] == 'mb_w' and e[1] == MB_MTVEC and e[2] in mtvecs
             else e for e in machine.trace]
    return trace, max(i['stack'] for i in info)


def wake_all(n):
    return {i: None for i in range(1, n + 1)}


VALID = {'entry': ENTRY, 'hartmask': 0xF, 'probe': PROBE}
SCENARIOS = {
    'cold boot, 4 harts': {'params': VALID,
                           'harts': [(0, {}), (1, wake_all(1)), (2, wake_all(1)), (3, wake_all(1))]},
    'quiet, slots 0 and 2': {'params': dict(VALID, flags=1, hartmask=0x5),
                             'harts': [(0, {}), (1, wake_all(3)), (2, wake_all(1))]},
    'no parameters, then late enable': {
        'params': {'magic': 0},
        'harts': [(0, {}), (5, {1: None, 2: dict(VALID, magic=PARAM_MAGIC, hartmask=0x2)})]},
    'no entry': {'params': dict(VALID, entry=0), 'harts': [(0, {}), (3, wake_all(2))]},
    'slot 0 disabled': {'params': dict(VALID, hartmask=0xE, probe=0), 'harts': [(4, {}), (7, wake_all(1))]},
    'trap after handoff': {'params': dict(VALID, entry=BAD_ENTRY, hartmask=0x3),
                           'harts': [(0, {}), (1, wake_all(1))]},
}


EXPECTED = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'emulate.expected')
HEADER = """\
# Device traces of the Maxion boot stub for the scenarios in emulate.py.
# Recorded from the assembly stub that the C stub replaced; both produced
# these traces. After an intended behavior change, regenerate the file with
# emulate.py --update IMAGE and review the diff.
"""


def fmt(event):
    return ' '.join(json.dumps(x) if isinstance(x, str) and i else
                    x if isinstance(x, str) else f'{x:#x}' for i, x in enumerate(event))


def load_expected():
    expected, name = {}, None
    with open(EXPECTED) as f:
        for line in f:
            line = line.rstrip('\n')
            if line.startswith('== '):
                name = line[3:]
                expected[name] = []
            elif line and not line.startswith('#'):
                expected[name].append(line)
    return expected


def main():
    args = sys.argv[1:]
    update = args[:1] == ['--update']
    if update:
        args = args[1:]
    if len(args) != 1:
        sys.exit(__doc__)
    image = open(args[0], 'rb').read()
    expected = {} if update else load_expected()
    failed, out = 0, [HEADER]
    for name, scenario in SCENARIOS.items():
        try:
            trace, stack = run(image, scenario)
        except Failure as e:
            print(f'FAIL  {name}: {e}')
            failed += 1
            continue
        lines = [fmt(e) for e in trace]
        out.append(f'== {name}\n' + ''.join(line + '\n' for line in lines))
        want = expected.get(name)
        if not update and lines != want:
            if want is None:
                print(f'FAIL  {name}: no expected trace')
            else:
                i = next((i for i, (a, b) in enumerate(zip(lines, want)) if a != b),
                         min(len(lines), len(want)))
                got = lines[i] if i < len(lines) else '<end>'
                exp = want[i] if i < len(want) else '<end>'
                print(f'FAIL  {name}: event {i}: got {got!r}, expected {exp!r}')
            failed += 1
            continue
        uart = sum(len(json.loads(line.split(' ', 1)[1])) for line in lines
                   if line.startswith('uart '))
        print(f'ok    {name}: {len(lines)} events, {uart} UART bytes, stack {stack} B')
    if update and not failed:
        with open(EXPECTED, 'w') as f:
            f.write('\n'.join(out))
        print(f'wrote {EXPECTED}')
    print(f'{len(SCENARIOS)} scenarios, {failed} failed')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
