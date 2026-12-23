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


def test_a_drag_that_is_off_counts_only_where_the_picture_is_compared():
    from types import SimpleNamespace
    from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
    from tools.lab.surface_driver.recipes import hyprland

    def blocked(why):
        raise RecipeBlocked(why)

    def ends(red, words):
        def check(ctx):
            raise RecipeFailed(words)
        hyprland._seen_in_the_picture(check)(SimpleNamespace(red=red, blocked=blocked))
    with pytest.raises(RecipeBlocked, match='before the picture was compared: the region selector opened'):
        ends(True, 'the region selector opened')
    with pytest.raises(RecipeFailed, match='every pixel of drag 1'):
        ends(True, 'every pixel of drag 1 is what the screen showed; it differs inside (0, 0, 1, 9)')
    with pytest.raises(RecipeFailed, match='the region selector opened'):
        ends(False, 'the region selector opened')
