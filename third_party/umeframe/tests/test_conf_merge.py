#!/usr/bin/env python3
"""Tests for installer/conf_merge.py (run by ctest, or: python3 tests/test_conf_merge.py)."""
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'installer'))
import conf_merge as cm  # noqa: E402

EX = """# --- Motion ---
# Shared intro.

# What a does.
a = 1
b = 2
# What c does.
c = auto
# optional = 5   (unset: picked by the tracker)

# --- Other ---
# What d does.
d = x
"""


def check(cond, what):
    if not cond:
        print('FAIL', what)
        sys.exit(1)


def main():
    # Nothing missing: unchanged; the example against itself adds nothing.
    check(cm.merge(EX, EX) == (EX, []), 'example against itself')
    # The user's values stay; missing ones go next to their neighbours, with their comments.
    user = "# --- Motion ---\n# Shared intro.\n\n# What a does.\na = 7\n# c = 3\n\n# --- Other ---\n"
    out, added = cm.merge(EX, user)
    check(added == ['b', 'optional', 'd'], f'added {added}')
    check('a = 7' in out and '# c = 3' in out and 'c = auto' not in out, 'values and commented keys kept')
    check(out.index('b = 2') == out.index('a = 7') + len('a = 7\n'), 'b right after a')
    check('# optional = 5' in out, 'optional key added commented out')
    check(out.index('d = x') > out.index('# --- Other ---') and '# What d does.' in out, 'd under its heading')
    check(cm.merge(EX, out)[1] == [], 'second run adds nothing')
    # A file without the section: appended under the heading. Windows line endings kept.
    out, added = cm.merge(EX, 'a = 1\r\nb = 2\r\nc = 1\r\n# optional = 1\r\n')
    check(added == ['d'] and '\r\n# --- Other ---\r\n# What d does.\r\nd = x\r\n' in out, 'missing section')
    check(out.count('\n') == out.count('\r\n'), 'CRLF kept')
    # Prose that looks like "key = ..." isn't a setting.
    check(cm.key_of('# window_ms = how much motion it is measured over') == (None, None), 'prose')
    # The real examples: every setting found once, and a merge of each into itself adds nothing.
    for rel in ('drivers/steamvr/driver.example.txt', 'config/handtracking.example.conf'):
        with open(os.path.join(REPO, rel), encoding='utf-8') as f:
            text = f.read()
        keys = [cm.key_of(l)[0] for l in text.split('\n') if cm.key_of(l)[0]]
        check(len(keys) == len(set(keys)), f'{rel}: a setting appears twice')
        check(cm.merge(text, text)[1] == [], f'{rel}: merge into itself')
    print('conf_merge: all tests passed')


if __name__ == '__main__':
    main()
