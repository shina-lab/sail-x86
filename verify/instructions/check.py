"""Check the instruction review index and optionally refresh its KVM columns."""

import argparse
import csv
import re
from collections import Counter, defaultdict
from contextlib import ExitStack
from itertools import groupby
from pathlib import Path

import iced_x86 as x

from cases import CODES, index_cases


DOCS = Path(__file__).resolve().parents[2] / 'docs'
FORMS = DOCS / 'instruction-forms.tsv'
HEADINGS = DOCS / 'instruction-review.md'


def review_order(text):
    """Read the status and evidence attached to each ordered group."""
    entries = []
    titles = {}
    statuses = {}
    for source, name, rest in re.findall(r'^\| ([^|]+) \| `([^`]+)` \| (.*)$', text, re.M):
        status, sep, evidence = rest.partition(' | ')
        if not sep or status not in ('Pending', 'Partial', 'Reviewed', 'Out of scope'):
            raise ValueError(f'Invalid review status for {source} {name}: {status}')
        if status != 'Pending' and not re.search(r'\[[^\]]+\]\([^)]+\)', evidence):
            raise ValueError(f'Missing evidence link for {source} {name}')
        if re.fullmatch(r'[3-8]-\d+', source):
            entries.append(source)
            titles[source] = name.split(' (')[0]
        else:
            entries.append(name)
        statuses[entries[-1]] = status
    if len(entries) != len(set(entries)):
        raise ValueError('Duplicate review key')
    return entries, titles, statuses


def read_index():
    entries, titles, statuses = review_order(HEADINGS.read_text())
    with FORMS.open() as f:
        rows = list(csv.DictReader(f, delimiter='\t'))
    keys = [r['Review'] for r in rows]
    if [k for k, _ in groupby(keys)] != entries:
        raise ValueError('Missing or unordered review group in the form index')

    indexed = {}
    refs = defaultdict(set)
    pages = set()
    for row in rows:
        code = row['Code']
        if not all(row.values()) or code in indexed:
            raise ValueError(f'Empty field or duplicate code in {row}')
        if code.startswith(('RAW32_', 'RAW64_')) and code != f"RAW{row['Modes']}_{row['Opcode']}":
            raise ValueError(f'Byte string and key differ for {code}')
        indexed[code] = row
        if row['Rows'] != '-':
            for ref in row['Rows'].split(','):
                refs[row['Review']].add(int(ref.split('=')[0]))
        if row['APM'] != '-':
            pages.update(map(int, row['APM'].split(',')))
    for value, code in CODES.items():
        if code not in indexed:
            raise ValueError(f'Missing decoder form {code}')
        op = x.OpCodeInfo(value)
        modes = ','.join(str(b) for b in (16, 32, 64) if op.is_available_in_mode(b))
        row = indexed[code]
        if (row['Opcode'], row['Instruction'], row['Modes']) != (
                op.op_code_string, op.instruction_string, modes):
            raise ValueError(f'Decoder metadata changed for {code}')
    for key, numbers in refs.items():
        if numbers != set(range(1, max(numbers) + 1)):
            raise ValueError(f'Gap in the opcode table for {key}')
    # Baselines refer to specific editions. Check each page against its PDF
    # with --manuals before accepting a new edition.
    totals = len(refs), sum(map(len, refs.values())), len(pages)
    if totals != (822, 4227, 1163):
        raise ValueError(f'Unexpected SDM heading, opcode row or APM page count {totals}')
    print(f'{len(entries)} groups, {len(rows)} forms, {len(CODES)} iced codes')
    groups = Counter(statuses.values())
    forms = Counter(statuses[key] for key in keys)
    for status in ('Reviewed', 'Partial', 'Out of scope', 'Pending'):
        print(f'{status}: {groups[status]} groups, {forms[status]} form keys')
    print(f'{totals[0]} SDM headings, {totals[1]} SDM rows, {totals[2]} APM pages')
    return indexed, titles, refs, pages


def check_cases(args, indexed):
    with ExitStack() as stack:
        writer = None
        if args.undecoded:
            writer = csv.writer(stack.enter_context(args.undecoded.open('w')),
                                delimiter='\t', lineterminator='\n')
            writer.writerow(['vendor', 'bits', 'code', 'expect_fault', 'may_fault',
                             'template', 'name'])
        amd, intel = args.cases
        results = {
            'AMD': index_cases(amd, 'AuthenticAMD', indexed.keys(), writer),
            'Intel': index_cases(intel, 'GenuineIntel', indexed.keys(), writer),
        }
    changed = []
    for code, row in indexed.items():
        for column, seen in results.items():
            current = seen.get(code, '-')
            if row[column] != current:
                changed.append((column, code, row[column], current))
                row[column] = current
    if changed and not args.update:
        raise ValueError(f'{len(changed)} KVM cells changed, first changes {changed[:5]}')
    if changed:
        with FORMS.open('w') as f:
            rows = list(indexed.values())
            writer = csv.DictWriter(f, fieldnames=list(rows[0]), delimiter='\t',
                                    lineterminator='\n')
            writer.writeheader()
            writer.writerows(rows)
        print(f'Updated {len(changed)} KVM cells')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--decoder', type=Path, help='Executable built from forms.cpp')
    parser.add_argument('--manuals', type=Path, help='Directory with 2a–2d.pdf and apm.pdf')
    parser.add_argument('--cases', nargs=2, type=Path, metavar=('AMD', 'INTEL'))
    parser.add_argument('--update', action='store_true', help='Write the two KVM columns')
    parser.add_argument('--undecoded', type=Path, help='Log undecoded fault/variant inputs')
    args = parser.parse_args()
    if (args.update or args.undecoded) and not args.cases:
        parser.error('--update and --undecoded require --cases')
    indexed, titles, refs, pages = read_index()
    if args.manuals:
        from manuals import check_manuals
        check_manuals(args.manuals, titles, refs, pages, indexed.values())
    if args.decoder:
        from decoder import check_decoder
        check_decoder(args.decoder, indexed)
    if args.cases:
        check_cases(args, indexed)
    for column in ('AMD', 'Intel'):
        present = sum(r[column] != '-' for r in indexed.values())
        normal = sum(bool(re.search('[RMBP]', r[column])) for r in indexed.values())
        print(f'{column} lists {present} forms, {normal} with a normal single-instruction input')


if __name__ == '__main__':
    main()
