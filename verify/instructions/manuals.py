"""Check review keys against the headings and table rules in the pinned PDFs."""

import re
from collections import Counter, defaultdict


# Volume 2D starts each chapter's printed page numbers at 1.
CHAPTERS = [('2a', 3, 118, 697), ('2b', 4, 8, 771), ('2c', 5, 6, 782),
            ('2d', 6, 3, 76), ('2d', 7, 76, 119), ('2d', 8, 119, 158)]


def opcode_rows(page):
    # Count bands in the first column. A single left border can consist
    # of several segments and some headings span several columns.
    words = page.get_text('words')
    headers = [w for w in words if w[0] < 110 and w[4].startswith('Opcode')]
    if not headers:
        return 0
    lines = [d['rect'] for d in page.get_drawings()]
    left = [r for r in lines if r.x0 < 70 and r.width < 2 and r.height > 10]
    rules = sorted({round(r.y0, 1) for r in lines
                    if r.x0 < 70 and r.width > 45 and r.height < 2})
    rows = 0
    active = False
    for y, end in zip(rules, rules[1:]):
        if not any(r.y0 <= y + 2 and r.y1 >= end - 2 for r in left):
            active = False
        elif any(y < (w[1] + w[3]) / 2 < end for w in headers):
            active = True
        elif active:
            rows += 1
    return rows


def apm_starts(pdf):
    # Vol. 3 general-purpose and system, Vol. 4 SIMD, Vol. 5 MMX and x87.
    # Each entry starts with a 16 pt mnemonic near the top of the page.
    # The outline alone misses AESENC, VAESENC in the combined 4.11 PDF.
    sections = (range(1406, 1849), range(2091, 3853), range(4018, 4350))
    starts = set()
    for section in sections:
        for p in section:
            blocks = pdf[p - 1].get_text('dict', flags=0)['blocks']
            if any(15 <= span['size'] < 17 and 85 < span['bbox'][1] < 140
                   for block in blocks for line in block.get('lines', [])
                   for span in line['spans']):
                starts.add(p)
    outline = {p for level, _, p in pdf.get_toc()
               if level == 3 and any(p in section for section in sections)}
    if starts ^ outline != {2119} or 2119 not in starts:
        raise ValueError(f'Unexpected APM outline differences {sorted(starts ^ outline)}')
    return starts


def check_apm_links(rows, outline, starts):
    # Swapping two pages leaves the set of covered pages unchanged.
    # Require an overlapping mnemonic when an exact title is available.
    # Combined titles and instructions with several headings are common.
    by_name = defaultdict(set)
    for level, title, page in outline:
        if level == 3 and page in starts:
            for name in re.findall(r'[A-Za-z][A-Za-z0-9]+', title):
                by_name[name.upper()].add(page)
    for row in rows:
        if row['APM'] == '-':
            continue
        name = row['Instruction'].split()[0].upper()
        matches = by_name.get(name)
        if matches and matches.isdisjoint(map(int, row['APM'].split(','))):
            raise ValueError(f"{name} has APM pages {row['APM']}, expected one of {sorted(matches)}")


def check_manuals(directory, expected, refs, pages, rows):
    import pymupdf

    headings = {}
    counts = Counter()
    for volume, chapter, offset, end in CHAPTERS:
        with pymupdf.open(directory / (volume + '.pdf')) as pdf:
            titles = {p: title.split('—')[0].strip().replace('/ ', '/')
                      for _, title, p in pdf.get_toc() if '—' in title}
            key = None
            for p in range(offset + 1, end + 1):
                if p in titles:
                    key = f'{chapter}-{p - offset}'
                    headings[key] = titles[p]
                if key:
                    counts[key] += opcode_rows(pdf[p - 1])
    if list(headings) != list(refs):
        raise ValueError('SDM page order differs from review order')
    for key, title in headings.items():
        if expected[key] != title:
            raise ValueError(f'{key} is {title}, indexed {expected[key]}')
    for key, count in counts.items():
        if count != len(refs[key]):
            raise ValueError(f'{key} has {count} opcode rows, indexed {len(refs[key])}')

    with pymupdf.open(directory / 'apm.pdf') as pdf:
        starts = apm_starts(pdf)
        check_apm_links(rows, pdf.get_toc(), starts)
    if starts != pages:
        raise ValueError(f'APM references differ on PDF pages {sorted(starts ^ pages)}')
    print('Checked SDM table sizes and APM instruction start pages')
