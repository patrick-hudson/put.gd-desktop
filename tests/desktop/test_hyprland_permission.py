"""The permission block that tools/lab/hyprland_permission.py keeps in a guest's hyprland.lua."""
from pathlib import Path
import sys

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/lab'))
import hyprland_permission as permission
import lab


def test_the_block_is_replaced_and_taken_out_and_the_rest_stays():
    own = '-- a person\'s own lines\nrequire("hypr.bindings")'
    denied = permission.edited(own, 'deny')
    allowed = permission.edited(denied, 'allow')
    assert denied.startswith(own + '\n') and allowed.startswith(own + '\n')
    assert denied.count(permission.BEGIN) == allowed.count(permission.BEGIN) == 1
    assert 'mode = "deny"' in denied and 'mode = "deny"' not in allowed
    assert permission.edited(allowed, 'off') == own + '\n'


def test_a_block_without_its_end_is_not_guessed_at():
    with pytest.raises(lab.LabError):
        permission.edited(permission.BEGIN + 'deny\nhl.config({})\n', 'allow')
