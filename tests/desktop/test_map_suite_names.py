"""Every name that the lab's checks use exists: one that is missing only shows when the check runs on a desktop."""
import builtins
import dis
from pathlib import Path

import pytest

LAB = Path(__file__).resolve().parents[2] / 'tools/lab'
OURS = {*dir(builtins), '__file__', '__path__', '__annotations__', '__conditional_annotations__'}


def undefined(source, name='<test>'):
    """The global names that the code reads and never sets."""
    read, made, left = set(), set(), [compile(source, name, 'exec')]
    while left:
        code = left.pop()
        left += [part for part in code.co_consts if hasattr(part, 'co_code')]
        for step in dis.get_instructions(code):
            if step.opname in ('LOAD_GLOBAL', 'LOAD_NAME'):
                read.add((step.argval, code.co_qualname if hasattr(code, 'co_qualname') else code.co_name))
            elif step.opname in ('STORE_GLOBAL', 'STORE_NAME'):
                made.add(step.argval)
    return sorted('%s in %s' % part for part in read if part[0] not in made | OURS)


@pytest.mark.parametrize('folder', ['map_suite', 'surface_driver'])
def test_every_name_exists(folder):
    files = sorted((LAB / folder).rglob('*.py'))
    assert files and not {str(f.relative_to(LAB)): found for f in files if (found := undefined(f.read_text(encoding='utf-8'), str(f)))}


def test_a_missing_name_is_found():
    assert undefined('import os\ndef one(): return os.sep + two()\n') == ['two in one']
