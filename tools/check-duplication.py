#!/usr/bin/env python3
"""Report repeated source blocks in the working tree (Python 3.8+, Git)."""

import argparse
from collections import defaultdict
import io
import os
from pathlib import Path
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parent.parent
SOURCE_SUFFIXES = {'.c', '.h', '.m', '.s', '.rc', '.zig', '.zon', '.lua',
                   '.ts', '.ps1', '.sh', '.py'}
HASH_COMMENT_SUFFIXES = {'.ps1', '.sh', '.py'}
BLOCK_LINES = 8
BLOCK_CHARS = 130


def git(*args):
    result = subprocess.run(['git', *args], cwd=ROOT, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode:
        raise ValueError(result.stderr.decode(errors='replace').strip())
    return result.stdout


def source_suffix(path):
    name = Path(path)
    if name.suffix == '.in':
        name = name.with_suffix('')
    return name.suffix.lower()


def source_paths(*args):
    return sorted({path for path in map(os.fsdecode, git(*args).split(b'\0'))
                   if source_suffix(path) in SOURCE_SUFFIXES})


def working_sources():
    for path in source_paths('ls-files', '-z', '--cached', '--others', '--exclude-standard'):
        file = ROOT / path
        if not file.is_symlink() and file.is_file():
            yield path, file.read_text(encoding='utf-8-sig')


def baseline_sources(tree):
    paths = source_paths('ls-tree', '-rz', '--name-only', tree)
    if not paths:
        return
    data = git('--literal-pathspecs', 'archive', '--format=tar', tree, '--', *paths)
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:') as archive:
        for entry in archive:
            if entry.isfile():
                with archive.extractfile(entry) as source:
                    yield entry.name, source.read().decode('utf-8-sig')


def index_blocks(sources):
    line_numbers = {}
    blocks = defaultdict(list)
    for path, text in sources:
        prefixes = ('//', '--', '/*', '*/', '* ')
        if source_suffix(path) in HASH_COMMENT_SUFFIXES:
            prefixes += ('#',)
        lines = []
        positions = []
        for number, line in enumerate(text.splitlines(), 1):
            line = line.strip()
            if line and not line.startswith(prefixes):
                lines.append(line)
                positions.append(number)
        line_numbers[path] = positions
        lengths = [sum(not char.isspace() for char in line) for line in lines]
        size = sum(lengths[:BLOCK_LINES - 1])
        for end in range(BLOCK_LINES - 1, len(lines)):
            start = end + 1 - BLOCK_LINES
            size += lengths[end]
            if size >= BLOCK_CHARS:
                blocks[tuple(lines[start:end + 1])].append((path, start))
            size -= lengths[start]
    return line_numbers, blocks


def repeated_ranges(blocks, baseline):
    # Combine adjacent windows only when all their occurrences advance together.
    matches = {tuple(hits) for block, hits in blocks.items()
               if len(hits) > max(1, len(baseline.get(block, ())))}
    for hits in sorted(matches):
        if tuple((path, start - 1) for path, start in hits) in matches:
            continue
        extra = 0
        while tuple((path, start + extra + 1) for path, start in hits) in matches:
            extra += 1
        yield hits, BLOCK_LINES + extra


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--base', metavar='REF',
                        help='only show blocks with more copies than at the merge base with REF')
    args = parser.parse_args()
    try:
        baseline = {}
        if args.base:
            ref = git('rev-parse', '--verify', '--end-of-options', args.base + '^{commit}')
            tree = git('merge-base', ref.decode().strip(), 'HEAD').decode().strip()
            _, baseline = index_blocks(baseline_sources(tree))
        positions, blocks = index_blocks(working_sources())
    except (OSError, ValueError, tarfile.TarError) as error:
        print('Duplication check failed: {}'.format(error), file=sys.stderr)
        return 1

    count = 0
    for hits, length in repeated_ranges(blocks, baseline):
        count += 1
        locations = ['{}:{}-{}'.format(path, positions[path][start],
                                       positions[path][start + length - 1])
                     for path, start in hits]
        print('{} lines: {}'.format(length, ' = '.join(locations)))
    scope = 'more copies than at the merge base' if args.base else 'working tree'
    print('{} candidate group(s) across {} source files ({})'.format(count, len(positions), scope))
    return 0


if __name__ == '__main__':
    sys.exit(main())
