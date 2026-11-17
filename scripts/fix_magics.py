"""Restore 4/8-byte magic widths after the rename.

Run from the repository root: it walks `git ls-files` and rewrites the files it reports, so the
paths it prints are relative to the current directory. This is a one-off repair for the
`ELN` -> `WHALE` rename that has already been applied; it stays in the tree so the mapping is
documented rather than mysterious, but a normal build never calls it.

`ELN` is three bytes and `WHALE` is five, so a blanket rename silently grew every on-disk magic and the
`&[u8; 8]`/`u32` declarations stopped compiling. The fix keeps the widths by mapping `ELN` -> `WHL` (three
letters for three letters) and recomputing the little-endian u32 value plus the comment that documents it.
"""

import io
import os
import re
import struct
import subprocess

SKIP_DIRS = {'build', 'build-smoke', 'resources', '.git', 'out', 'node_modules', 'target', '.vs'}
TEXT_EXT = {'.h', '.hpp', '.cpp', '.cc', '.rs', '.cs', '.md', '.py', '.cmake', '.txt', '.json', '.yml'}
U32_LITERAL = re.compile(r'(0x[0-9A-Fa-f]{8})u?\b(\s*;\s*//\s*")([A-Z0-9]{2,8})(")')
STRING_MAGIC = [('WHALEMANIF', 'WHLMANIF'), ('WHALEPATCH', 'WHLPATCH'), ('WHALEPAK', 'WHLPAK'),
                ('b"WHALEM"', 'b"WHLM"'), ('b"WHALET"', 'b"WHLT"'), ('b"WHALED"', 'b"WHLD"'),
                ('b"WHALES"', 'b"WHLS"'), ('b"WHALEV"', 'b"WHLV"'), ('b"WHALEP"', 'b"WHLP"'),
                ('WHALEPAK', 'WHLPAK')]
DOC_TOKENS = [('WHALEMANIF', 'WHLMANIF'), ('WHALEPATCH', 'WHLPATCH'), ('WHALEPAK', 'WHLPAK')]


def candidates():
    seen = set(subprocess.run(['git', 'ls-files'], capture_output=True, text=True).stdout.splitlines())
    for root, dirs, names in os.walk('.'):
        dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
        for name in names:
            path = os.path.join(root, name).replace('\\', '/')
            if path.startswith('./'):
                path = path[2:]
            if path.startswith('.') or os.path.splitext(name)[1].lower() not in TEXT_EXT:
                continue
            seen.add(path)
    return sorted(p for p in seen if not p.startswith('resources/'))


def fix_u32(match):
    value, separator, comment, quote = match.groups()
    raw = struct.pack('<I', int(value, 16))
    decoded = raw.decode('latin-1')
    if 'ELN' not in decoded:
        return match.group(0)
    renamed = decoded.replace('ELN', 'WHL')
    new_hex = f'0x{struct.unpack("<I", renamed.encode("latin-1"))[0]:08X}'
    return f'{new_hex}{separator}{renamed}{quote}'


def main():
    changed = []
    for path in candidates():
        if not os.path.isfile(path):
            continue
        try:
            text = io.open(path, 'rb').read().decode('utf-8')
        except (OSError, UnicodeDecodeError):
            continue
        crlf = '\r\n' in text
        original = text.replace('\r\n', '\n')
        updated = U32_LITERAL.sub(fix_u32, original)
        for old, new in STRING_MAGIC + DOC_TOKENS:
            updated = updated.replace(old, new)
        if updated == original:
            continue
        changed.append(path)
        out = updated.replace('\n', '\r\n') if crlf else updated
        tmp = path + '.magic.tmp'
        io.open(tmp, 'w', encoding='utf-8', newline='').write(out)
        os.replace(tmp, path)
    print(f'magics: {len(changed)} file(s)')
    for path in changed:
        print('  ', path)


if __name__ == '__main__':
    main()
