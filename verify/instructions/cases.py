"""Index KVM_LIST inputs by instruction form. No instruction is executed here."""

import csv
import re
from collections import Counter, defaultdict
from functools import lru_cache

import iced_x86 as x


CODES = {v: k for k, v in vars(x.Code).items()
         if k.isupper() and x.OpCodeInfo(v).is_instruction}


@lru_cache(maxsize=65536)
def decode(bits, data, amd):
    options = x.DecoderOptions.AMD if amd else x.DecoderOptions.NONE
    instructions = []
    for insn in x.Decoder(bits, data, options):
        if insn.is_invalid:
            return ()
        key = CODES[insn.code]
        # Count REP string instructions separately from unprefixed strings.
        if insn.is_string_instruction:
            if insn.has_repne_prefix:
                key = 'REPNE_' + key
            elif insn.has_rep_prefix:
                key = ('REPE_' if key.startswith(('CMPS', 'SCAS')) else 'REP_') + key
        form = 'R'
        if any(insn.op_kind(i) >= x.OpKind.MEMORY_SEG_SI
               for i in range(insn.op_count)):
            form = 'B' if insn.is_broadcast else 'M'
        instructions.append((key, form))
        for flag, prefix in [(insn.has_lock_prefix, 'LOCK'),
                             (insn.has_xacquire_prefix, 'XACQUIRE'),
                             (insn.has_xrelease_prefix, 'XRELEASE')]:
            if flag:
                instructions.append((prefix, 'P'))
    return tuple(instructions)


def index_cases(path, vendor, codes, rejected):
    """Keep sequence membership separate from single-instruction inputs."""
    stats = Counter()
    seen = defaultdict(set)
    with path.open() as f:
        header = f.readline()
        count = int(re.search(r'(\d+) cases', header)[1])
        if f.readline().strip() != '# host vendor: ' + vendor:
            raise ValueError(f'{path} does not describe {vendor}')
        for row in csv.DictReader((s for s in f if not s.startswith('#')), delimiter='\t'):
            bits = 32 if row['compat_mode'] == '1' else 64
            data = bytes.fromhex(row['code'])
            decoded = decode(bits, data, vendor == 'AuthenticAMD')
            if not decoded:
                raw = f'RAW{bits}_{data.hex().upper()}'
                if raw in codes:
                    decoded = ((raw, 'X'),)
                elif row['expect_fault'] == '1' or row['may_fault'] == '1':
                    stats['undecoded fault or variant'] += 1
                    if rejected:
                        rejected.writerow([vendor, bits, row['code'], row['expect_fault'],
                                           row['may_fault'], row['template'], row['name']])
                    continue
                else:
                    raise ValueError(f"Unmapped normal input {raw} in {row['name']}")
            if sum(kind != 'P' for _, kind in decoded) > 1:
                status = 'sequence'
            elif row['expect_fault'] == '1':
                status = 'fault'
            elif row['may_fault'] == '1':
                status = 'either'
            else:
                status = 'normal'
            stats[status] += 1
            for code, kind in decoded:
                suffix = {'sequence': 'S', 'fault': 'F', 'either': '?',
                          'normal': kind}[status]
                seen[code].add(str(bits) + suffix)
    if sum(stats.values()) != count:
        raise ValueError(f'{path} lists {count} cases but contains {sum(stats.values())}')
    if unknown := seen.keys() - codes:
        raise ValueError(f'Unmapped cases on {vendor} {sorted(unknown)}')
    print(vendor, dict(stats))
    return {code: ','.join(sorted(values)) for code, values in seen.items()}
