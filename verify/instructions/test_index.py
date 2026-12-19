import csv
import io
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import check
from cases import decode, index_cases
from manuals import check_apm_links


class IndexTests(unittest.TestCase):
    def test_review_evidence(self):
        text = ('| 3-1 | `AAA` | Reviewed | [Review](review-a.md) |\n'
                '| Legacy | `Fence aliases` | Pending |  |\n')
        entries, titles, statuses = check.review_order(text)
        self.assertEqual(entries, ['3-1', 'Fence aliases'])
        self.assertEqual(titles, {'3-1': 'AAA'})
        self.assertEqual(statuses, {'3-1': 'Reviewed', 'Fence aliases': 'Pending'})
        with self.assertRaisesRegex(ValueError, 'Invalid review status'):
            check.review_order(text.replace('Reviewed', 'Reviewd'))
        for status in ('Partial', 'Reviewed', 'Out of scope'):
            with self.assertRaisesRegex(ValueError, 'Missing evidence link'):
                check.review_order(text.replace('Pending', status))

    def test_apm_links(self):
        outline = [(3, 'VPERMI2Q', 3418), (3, 'VPERMI2PD', 3414),
                   (3, 'VFMADD132PH VFMADD213PH VFMADD231PH', 3109)]
        rows = [{'Instruction': 'VPERMI2Q xmm1, xmm2, xmm3', 'APM': '3418'},
                {'Instruction': 'VPERMI2PD xmm1, xmm2, xmm3', 'APM': '3414'},
                {'Instruction': 'VFMADD213PH xmm1, xmm2, xmm3', 'APM': '3109'}]
        starts = {3109, 3414, 3418}
        check_apm_links(rows, outline, starts)
        rows[0]['APM'], rows[1]['APM'] = rows[1]['APM'], rows[0]['APM']
        with self.assertRaisesRegex(ValueError, 'VPERMI2Q.*3414.*3418'):
            check_apm_links(rows, outline, starts)

    def test_unbookmarked_aesenc(self):
        rows = [row for row in check.read_index()[0].values() if row['Review'] == '3-45']
        self.assertEqual([row['APM'] for row in rows], ['2119'] * 6)

    def test_prefetch_level(self):
        rows = [row for row in check.read_index()[0].values() if row['Review'] == '4-414']
        self.assertEqual([row['APM'] for row in rows], ['1622'] * 6)

    def test_amd_evex_register_b(self):
        indexed = check.read_index()[0]
        aliases = [row for row in indexed.values()
                   if row['Review'] == 'Vendor encodings'
                   and row['Instruction'].endswith(' EVEX.b=1')]
        self.assertEqual(len(aliases), 60 * 3 * 2)
        for row in aliases:
            data = bytearray.fromhex(row['Opcode'])
            bits = int(row['Modes'])
            self.assertFalse(decode(bits, bytes(data), True))
            self.assertEqual(data[5] >> 6, 3)
            self.assertTrue(data[3] & 0x10)
            data[3] &= ~0x10
            (key, form), = decode(bits, bytes(data), True)
            self.assertEqual(form, 'R')
            self.assertEqual(row['Instruction'].split()[0], key.split('_')[1])

    def test_amd_vgetexp_v_prime(self):
        indexed = check.read_index()[0]
        for p1 in ('7D', 'FD'):
            for p2 in ('81', 'A1', 'C1'):
                encoding = f'62F2{p1}{p2}42C2'
                data = bytearray.fromhex(encoding)
                self.assertFalse(decode(32, bytes(data), True))
                row = indexed[f'RAW32_{encoding}']
                self.assertEqual(row['Review'], 'Vendor encodings')
                data[3] |= 8
                (key, kind), = decode(32, bytes(data), True)
                self.assertEqual(kind, 'R')
                self.assertEqual(row['Instruction'].split()[0], key.split('_')[1])

    def test_amd_vucomi_prefixes(self):
        indexed = check.read_index()[0]
        for bits in (32, 64):
            for p1 in ('7C', 'FD'):
                for p2 in (('00', '88') if bits == 32 else ('88',)):
                    encoding = f'62F1{p1}{p2}2ECA'
                    self.assertFalse(decode(bits, bytes.fromhex(encoding), True))
                    row = indexed[f'RAW{bits}_{encoding}']
                    self.assertEqual(row['Review'], 'Vendor encodings')
                    canonical = bytes.fromhex(f'62F1{p1}082ECA')
                    (key, kind), = decode(bits, canonical, True)
                    self.assertEqual(kind, 'R')
                    self.assertEqual(row['Instruction'].split()[0], key.split('_')[1])

    def test_count_only_f2_forms(self):
        indexed = check.read_index()[0]
        repeated = [code for code, row in indexed.items()
                    if row['Review'] == '4-563' and code.startswith('REP_')]
        self.assertEqual(len(repeated), 18)
        for code in repeated:
            f3 = indexed[code]
            f2 = indexed[code.replace('REP_', 'REPNE_')]
            self.assertEqual(f2['Opcode'], f3['Opcode'].replace('F3 ', 'F2 '))
            self.assertEqual(f2['Modes'], f3['Modes'])
            self.assertEqual(f2['Rows'], '-')

    def test_stac_and_clac_prefixes(self):
        indexed = check.read_index()[0]
        for bits in (32, 64):
            for encoding in ('660F01CA', '660F01CB', 'F20F01CB', 'F30F01CB'):
                self.assertFalse(decode(bits, bytes.fromhex(encoding), True))
                row = indexed[f'RAW{bits}_{encoding}']
                self.assertEqual(row['Review'], 'Vendor encodings')
                self.assertEqual(row['APM'], '1707' if encoding.endswith('CA') else '1806')

    def test_clac_aliases(self):
        indexed = check.read_index()[0]
        for prefix, opcode in [('F2', 'ERETS'), ('F3', 'ERETU')]:
            data = bytes.fromhex(prefix + '0F01CA')
            self.assertFalse(decode(32, data, True))
            self.assertEqual(decode(64, data, False), ((opcode, 'R'),))
            alias = indexed['RAW32_' + prefix + '0F01CA']
            self.assertEqual(alias['Review'], 'Vendor encodings')
            self.assertEqual(alias['Modes'], '32')

    def test_unlisted_string_prefixes(self):
        indexed = check.read_index()[0]
        for opcode in (0x6c, 0xac, 0xa4, 0x6e, 0xaa):
            normal, = decode(64, bytes([0x67, 0xf3, opcode]), False)
            alias, = decode(64, bytes([0x67, 0xf2, opcode]), False)
            self.assertNotEqual(normal, alias)
            self.assertEqual(indexed[alias[0]]['Rows'], '-')
            self.assertEqual(indexed[alias[0]]['Opcode'], f'F2 {opcode:02X}')
            self.assertEqual(indexed[normal[0]]['Opcode'], f'F3 {opcode:02X}')

    def test_addps(self):
        rows = [row for row in check.read_index()[0].values() if row['Review'] == '3-19']
        self.assertEqual(len(rows), 6)
        for row, opcode in zip(rows, ['0f58c1', 'c5f858c1', 'c5fc58c1',
                                      '62f1740858c2', '62f1742858c2', '62f1744858c2']):
            self.assertEqual(decode(64, bytes.fromhex(opcode), False), ((row['Code'], 'R'),))
        self.assertEqual(decode(64, bytes.fromhex('62f174585800'), False),
                         ((rows[-1]['Code'], 'B'),))

    def test_omitted_form(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'forms.tsv'
            path.write_text(''.join(line for line in check.FORMS.read_text().splitlines(True)
                                    if not line.startswith('3-19\t3\t')))
            with patch.object(check, 'FORMS', path):
                with self.assertRaisesRegex(ValueError, 'Missing decoder form'):
                    check.read_index()

    def test_iret_to_compatibility_mode(self):
        rows = check.read_index()[0]
        prefix = bytes.fromhex('48BC001001000000000048CF')
        for opcode, code in [(0x40, 'INC_R32'), (0x48, 'DEC_R32')]:
            data = prefix + bytes([opcode])
            key = 'RAW64_' + data.hex().upper()
            self.assertEqual(rows[key]['Review'], 'Mode switches')
            for amd in (False, True):
                self.assertEqual(decode(64, data, amd), ())
                self.assertEqual(decode(64, prefix, amd),
                                 (('MOV_R64_IMM64', 'R'), ('IRETQ', 'R')))
                self.assertEqual(decode(32, data[-1:], amd), ((code, 'R'),))

    def test_prefixes_and_modes(self):
        self.assertEqual(decode(32, b'\x40', False), (('INC_R32', 'R'),))
        self.assertEqual(decode(64, b'\x40', False), ())
        self.assertEqual(decode(64, b'\xf3\xa4', False), (('REP_MOVSB_M8_M8', 'M'),))
        self.assertEqual(decode(64, b'\xa4', False), (('MOVSB_M8_M8', 'M'),))
        self.assertIn(('LOCK', 'P'), decode(64, b'\xf0\x01\x08', False))

    def listing(self, cases, rejected=None):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'listing.tsv'
            with path.open('w') as f:
                f.write(f'# kvm_harness case listing: {len(cases)} cases\n')
                f.write('# host vendor: GenuineIntel\n')
                f.write('template\tname\tcode\tcompat_mode\texpect_fault\tmay_fault\n')
                for code, fault, either in cases:
                    f.write(f'file\tinput\t{code}\t0\t{fault}\t{either}\n')
            return index_cases(path, 'GenuineIntel', {'ADDPS_XMM_XMMM128', 'UD2'}, rejected)

    def test_case_kinds(self):
        rejected = io.StringIO()
        records = self.listing([('0f5801', 0, 0), ('0f58c1', 1, 0), ('0f58c1', 0, 1),
                                ('0f0b0f58c1', 1, 0), ('0f', 1, 0)], csv.writer(rejected))
        self.assertEqual(records['ADDPS_XMM_XMMM128'], '64?,64F,64M,64S')
        self.assertEqual(records['UD2'], '64S')
        self.assertIn('GenuineIntel,64,0f,1,0', rejected.getvalue())

    def test_msr_forms(self):
        for code, key in [('c4e77bf6c310000000', 'RDMSR_IMM'),
                          ('c4e77af6c3810000c0', 'WRMSRNS_IMM'),
                          ('c4e77bf8c2011b0000', 'URDMSR_IMM'),
                          ('c4c77af8c2011b0000', 'UWRMSR_IMM'),
                          ('f20f38f8ca', 'URDMSR'), ('f30f38f8ca', 'UWRMSR')]:
            data = bytes.fromhex(code)
            for amd in (False, True):
                self.assertEqual(decode(64, data, amd), (('SDM_' + key, 'R'),))
                self.assertFalse(decode(32, data, amd))
                self.assertFalse(decode(64, data[:-1], amd))
                self.assertFalse(decode(64, data + b'\x90', amd))
        for invalid in ['c4e77bf6cb10000000', 'c4e77bf60310000000',
                        'c4e77ff6c310000000', 'c4e7fbf6c310000000']:
            self.assertFalse(decode(64, bytes.fromhex(invalid), False))
        for rep, key in [('f2', 'ENQCMD_R64_M512'), ('f3', 'ENQCMDS_R64_M512')]:
            self.assertEqual(decode(64, bytes.fromhex(rep + '0f38f808'), False),
                             ((key, 'M'),))

    def test_unmapped_normal_input(self):
        with self.assertRaisesRegex(ValueError, 'Unmapped normal input'):
            self.listing([('0f', 0, 0)])
        with self.assertRaisesRegex(ValueError, 'Unmapped cases'):
            self.listing([('90', 0, 0)])


if __name__ == '__main__':
    unittest.main()
