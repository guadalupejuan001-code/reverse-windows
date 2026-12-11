#!/usr/bin/env python3
"""Verify that the guest oracle detects wrong data-dependent search results."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

mutations = {
    'last-round': ('return {total + j + 1, true};', 'return {total + j, true};',
                   'one data-search dispatch must retire through the first matching word once'),
    'predicate': ('if ((word == key) == stop_on_equal)', 'if ((word == key) != stop_on_equal)',
                  'dense first-match result requires an actual admitted search'),
    'second-frame': ('const auto high = read_piece(*second, width - left);',
                     'const auto high = read_piece(*first + left, width - left);',
                     'unaligned match across two physical pages: differs from single steps'),
    'rule-phase': ('const auto shift = unsigned(bus % 8) * 8;', 'const auto shift = 0U;',
                   'one search grant must stop at the matching phase of the second QRAM rule'),
}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='Mundo X source tree')
    parser.add_argument('case', choices=['control', *mutations, 'all'])
    args = parser.parse_args()
    source = args.source.resolve()
    names = ['control', *mutations] if args.case == 'all' else [args.case]
    with tempfile.TemporaryDirectory(prefix='laplace-search-') as tmp:
        root = Path(tmp)
        native = root / 'pc-android' / 'native'
        shutil.copytree(source / 'pc-android' / 'native', native)
        probe = root / 'probe.cpp'
        probe.write_text('#define main complete_law_suite\n'
                         '#include "tests/x86_memory_law_test.cpp"\n#undef main\n'
                         'int main() { try { data_exit_searches(); } catch (const std::exception& e) {'
                         ' std::cerr << e.what() << "\\n"; return 5; } }\n')
        unit = native / 'x86_memory_law.inc'
        original = unit.read_text()
        for name in names:
            changed = original
            if name != 'control':
                old, new, expected = mutations[name]
                if original.count(old) != 1:
                    raise RuntimeError(f'{name}: point of mutation is ambiguous')
                changed = original.replace(old, new)
            unit.write_text(changed)
            subprocess.run([os.environ.get('CXX','c++'), '-std=c++17','-O1','-DNDEBUG',
                            '-DMUNDO_X_PC_STATE_RAM=1','-DMUNDO_X_RAM_BUS_BITS=512',
                            '-I', str(native), '-I', str(source/'native/include'), str(probe),
                            '-lz','-pthread','-o',str(root/'probe')], check=True)
            run = subprocess.run([str(root/'probe')], text=True, capture_output=True)
            output = (run.stdout+run.stderr).strip()
            if name == 'control':
                if run.returncode or 'DATA_EXIT_SEARCH_PASS' not in output:
                    raise RuntimeError(f'control failed: {output}')
            elif run.returncode != 5 or expected not in output:
                raise RuntimeError(f'{name}: incorrect outcome ({run.returncode}): {output}')
            print(f'{name} PASS {output}', flush=True)

if __name__ == '__main__':
    main()
