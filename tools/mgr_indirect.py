"""Install the Switch 2 dispatch override only in units containing selected sites."""
from pathlib import Path
import re
import sys

header = Path(__file__).resolve().parents[1] / 'app/mgr_src/mgr_indirect.h'
wanted = {(pc, str(i)) for pc, count in re.findall(r'\{0x([0-9A-F]{8}), (\d+)\}', header.read_text())
          for i in range(int(count))}
include = '#include "mgr_src/mgr_indirect.h"\n#line 2\n'
site = re.compile(r'REX_CALL_INDIRECT_FUNC_AT\(0x([0-9A-F]{8}), (\d+),')
found = []
changes = {}
for path in Path(sys.argv[1]).glob('sa2_recomp.*.cpp'):
    old = path.read_text()
    first, body = old.split('\n', 1)
    body = body.removeprefix(include)
    matches = [key for key in site.findall(body) if key in wanted]
    found.extend(matches)
    new = first + '\n' + (include if matches else '') + body
    if old != new:
        changes[path] = new
if not wanted or sorted(found) != sorted(wanted):
    print(f'mgr_indirect: check regenerated sites, missing {wanted - set(found)}, duplicates {len(found)-len(set(found))}')
for path, text in changes.items():
    path.write_text(text)
print(f'mgr_indirect: {len(found)} sites, {len(changes)} files changed')
