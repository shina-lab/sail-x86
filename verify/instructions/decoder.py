"""Find decoder keys without a review group. This does not test execution."""

import re
from collections import Counter
from pathlib import Path
from subprocess import check_output

import iced_x86 as x

from cases import CODES


MODEL = Path(__file__).resolve().parents[2] / 'model'


def scalar_opcodes(text, indent):
    # The scalar dispatchers use literals, contiguous ranges and disjunctions
    # of opcode tests. Read only the outer match, before the nested groups.
    result = set()
    for line in text.splitlines():
        if not line.startswith(' ' * indent) or line[indent:][:1] in (' ', '/'):
            continue
        arm = line.strip().split('=>')[0].strip()
        if arm.isdecimal():
            result.add(int(arm))
        elif arm.startswith('op if '):
            bounds = re.fullmatch(r'op if (\d+) <= op & op <= (\d+)', arm)
            if bounds:
                result.update(range(int(bounds[1]), int(bounds[2]) + 1))
            else:
                choices = re.findall(r'op == (\d+)', arm)
                if not choices:
                    raise ValueError(f'Unknown opcode test {arm}')
                result.update(map(int, choices))
    return result


def scalar_keys():
    dispatch = (MODEL / 'insn_dispatch.sail').read_text()
    base = (MODEL / 'insn_baseline.sail').read_text()
    primary = scalar_opcodes(dispatch.split('function decode_execute() =')[1], 6)
    primary.update(i for i in range(64) if i % 8 <= 5)  # dispatch_alu_opcode
    primary.remove(0x0f)  # escape
    secondary = scalar_opcodes(base.split('function dispatch_2byte_gpr(')[1], 4)
    extra = dispatch.split('function dispatch_opcode_2byte(')[1].split('check_legacy_simd(2,')[0]
    tertiary = set(map(int, re.findall(r'op3 == (\d+)', extra)))
    for table, opcodes in enumerate((primary, secondary, tertiary)):
        for op in opcodes:
            yield f'scalar {table} {op:02x}'


def catalog_keys(indexed):
    for value, name in CODES.items():
        op = x.OpCodeInfo(value)
        if op.encoding not in (x.EncodingKind.LEGACY, x.EncodingKind.VEX, x.EncodingKind.EVEX):
            continue
        family = ('legacy', 'vex', 'evex')[op.encoding]
        table = {x.OpCodeTableKind.MAP5: 5, x.OpCodeTableKind.MAP6: 6}.get(op.table, op.table)
        prefix = max(0, op.mandatory_prefix - x.MandatoryPrefix.PNP)
        first = op.op_code >> (8 * (op.op_code_len - 1))
        size = 8 if '+r' in indexed[name]['Opcode'] else 1
        for byte in range(first, first + size):
            yield f'{family} {table} {prefix} {byte:02x}'
            if family == 'legacy':
                yield f'scalar {table} {byte:02x}'


def check_decoder(program, indexed):
    catalog = set(catalog_keys(indexed))
    observed = set(check_output([program.resolve()], text=True).splitlines())
    observed.update(scalar_keys())
    print('Sail decoder keys', dict(Counter(k.split()[0] for k in sorted(observed))))
    missing = set()
    for key in observed:
        if key.startswith('x87 '):
            data = bytes.fromhex(key[4:]) + bytes(8)
            insn = x.Decoder(64, data).decode()
            if insn.is_invalid or CODES[insn.code] not in indexed:
                missing.add(key)
        elif key not in catalog:
            missing.add(key)
    # The four AMX entries in vex_forms_0f38 delegate all prefixes to
    # dispatch_amx. It raises #UD for these unassigned pp combinations.
    reserved = {'vex 2 2 49', 'vex 2 0 4b', 'vex 2 0 5c', 'vex 2 1 5c'}
    if missing != reserved:
        raise ValueError(f'Unexpected unmapped keys {sorted(missing - reserved)}, '
                         f'recheck reserved keys {sorted(reserved - missing)}')
    print('AMX keys for reserved prefixes', sorted(reserved))
