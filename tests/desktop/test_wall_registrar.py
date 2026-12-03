"""The wall registrar shows Tier 1 guests on the display wall and retires their tiles (#2200)."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
import unittest.mock
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.lab import wall_registrar as wr  # noqa: E402

PHYSICAL = [{'name': 'Fedora 44 GNOME - build server', 'port': 5970, 'type': 'physical', 'ip': '192.168.68.70'},
            {'name': 'Debian 13 KDE Plasma - build server', 'port': 5979, 'type': 'physical', 'ip': '192.168.68.69'}]


def guest(run, profile, display=46, heads=1):
    return {'pid': 4242, 'run': f'/home/patrick/nd/work/lab-runs/{run}', 'profile': profile,
            'heads': [{'head': h, 'port': 5900 + display + h} for h in range(heads)]}


def free(_port):
    return True


class Reconcile(unittest.TestCase):
    def test_a_new_guest_gets_a_tunnel_and_a_named_tile(self):
        state, actions = wr.reconcile({}, {'d69': [guest('n0123abcd', 'gnome-wayland')]}, free)
        self.assertEqual([verb for verb, _ in actions], ['start'])
        slot = actions[0][1]
        self.assertEqual((slot['unit'], slot['local'], slot['remote']), ('putgd-vm-t1-d69-5946', 5980, 5946))
        self.assertEqual(wr.entries(state), [{'name': 'Tier1 Ubuntu GNOME d69', 'port': 5980, 'type': 'vm',
                                              'hostIp': '192.168.68.69'}])
        command = wr.tunnel_command(slot)
        for option in ('BatchMode=yes', 'IdentitiesOnly=yes', 'StrictHostKeyChecking=yes', 'ExitOnForwardFailure=yes'):
            self.assertIn(option, command)
        self.assertIn('127.0.0.1:5980:127.0.0.1:5946', command)
        self.assertEqual(command[-1], 'patrick@192.168.68.69')

    def test_the_next_row_on_the_same_port_renames_the_tile_and_keeps_its_port(self):
        state, _ = wr.reconcile({}, {'d69': [guest('n0123abcd', 'gnome-wayland')]}, free)
        state, actions = wr.reconcile(state, {'d69': [guest('n9999ffff', 'fedora45-budgie')]}, free)
        self.assertEqual(actions, [])
        self.assertEqual(wr.entries(state), [{'name': 'Tier1 Budgie d69', 'port': 5980, 'type': 'vm',
                                              'hostIp': '192.168.68.69'}])

    def test_a_guest_is_retired_only_after_two_misses_in_a_row(self):
        state, _ = wr.reconcile({}, {'m74': [guest('n0123abcd', 'cinnamon-x11')]}, free)
        state, actions = wr.reconcile(state, {'m74': None}, free)  # ssh blip
        self.assertEqual(actions, [])
        self.assertEqual(len(wr.entries(state)), 1)
        state, actions = wr.reconcile(state, {'m74': [guest('n0123abcd', 'cinnamon-x11')]}, free)
        self.assertEqual(actions, [])  # seen again: the miss count resets
        state, _ = wr.reconcile(state, {'m74': []}, free)
        state, actions = wr.reconcile(state, {'m74': []}, free)
        self.assertEqual([(verb, slot['unit']) for verb, slot in actions], [('stop', 'putgd-vm-t1-m74-5946')])
        self.assertEqual(wr.entries(state), [])

    def test_an_unpolled_builder_keeps_its_tiles(self):
        state, _ = wr.reconcile({}, {'k72': [guest('n0123abcd', 'kde-wayland')]}, free)
        for _ in range(3):
            state, actions = wr.reconcile(state, {'d69': []}, free)
        self.assertEqual(actions, [])
        self.assertEqual(len(wr.entries(state)), 1)

    def test_guests_outside_tier1_runs_are_ignored(self):
        other = dict(guest('x', 'kde-wayland'), run='/home/patrick/work/put.gd/work/lab-runs/fuzz-1')
        state, actions = wr.reconcile({}, {'aurora-amd': [other]}, free)
        self.assertEqual((actions, wr.entries(state)), ([], []))

    def test_ports_skip_physical_tiles_busy_ports_and_existing_slots(self):
        busy = {5980, 5981}
        guests = {'d69': [guest('n00000001', 'gnome-wayland')], 'm74': [guest('n00000002', 'omarchy-hyprland')],
                  'f44': [guest('n00000003', 'fedora-gnome-wayland')]}
        with patch.object(wr, 'PORTS', range(5968, 5990)):
            state, _ = wr.reconcile({}, guests, lambda p: p < 5978 and p not in busy)
            ports = sorted(e['port'] for e in wr.entries(state))
            self.assertEqual(ports, [5968, 5969, 5971])
            self.assertFalse(set(ports) & wr.PHYSICAL_PORTS)
            more, _ = wr.reconcile(state, dict(guests, k72=[guest('n00000004', 'kde-wayland')]),
                                   lambda p: p < 5978)
            self.assertEqual(sorted(e['port'] for e in wr.entries(more)), [5968, 5969, 5971, 5973])

    def test_a_multi_head_guest_gets_one_grouped_tile_per_head(self):
        state, actions = wr.reconcile({}, {'f44': [guest('n0123abcd', 'cinnamon-x11-dual', display=60, heads=2)]}, free)
        self.assertEqual(len(actions), 2)
        self.assertEqual([(e['port'], e['group'], e['head']) for e in wr.entries(state)],
                         [(5980, 't1-f44-n0123abcd', 0), (5981, 't1-f44-n0123abcd', 1)])


class WallFile(unittest.TestCase):
    def test_only_owned_entries_change_and_foreign_ones_survive(self):
        foreign = {'name': 'Tier1 Budgie d69', 'port': 5990, 'type': 'vm'}  # hand-made, same name
        mine_before = [{'name': 'Tier1 Ubuntu GNOME d69', 'port': 5980, 'type': 'vm', 'hostIp': '192.168.68.69'}]
        mine_now = [{'name': 'Tier1 Budgie d69', 'port': 5980, 'type': 'vm', 'hostIp': '192.168.68.69'}]
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch)/'remote-displays.json'
            path.write_text(json.dumps(PHYSICAL + [foreign] + mine_before))
            path.chmod(0o644)
            self.assertTrue(wr.write_remotes(path, mine_before, mine_now))
            self.assertEqual(json.loads(path.read_text()), PHYSICAL + [foreign] + mine_now)
            self.assertEqual(path.stat().st_mode & 0o777, 0o644)
            self.assertFalse(wr.write_remotes(path, mine_now, mine_now))
            self.assertTrue(wr.write_remotes(path, mine_now, []))
            self.assertEqual(json.loads(path.read_text()), PHYSICAL + [foreign])
            self.assertEqual(sorted(p.name for p in Path(scratch).iterdir()),
                             ['remote-displays.json', 'remote-displays.json.lock'])

    def test_a_unit_it_did_not_create_is_never_stopped(self):
        with self.assertRaises(ValueError):
            wr.stop_unit('putgd-vm-fedora-run1')

    def test_a_unit_counts_as_stopped_only_on_a_definite_answer(self):
        for answer, stopped in (('inactive\n', True), ('failed\n', True), ('', False), ('deactivating\n', False)):
            reply = unittest.mock.Mock(stdout=answer, returncode=0)
            with patch.object(wr, 'systemctl', return_value=reply):
                self.assertIs(wr.stop_unit('putgd-vm-t1-d69-5946'), stopped, answer)


class Poll(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.dir = Path(scratch.name)
        (self.dir/'remote-displays.json').write_text(json.dumps(PHYSICAL))
        self.guests = {'d69': [guest('n0123abcd', 'gnome-wayland')]}
        self.stopped, self.ensured = [], []
        for name, value in (('REMOTES', self.dir/'remote-displays.json'), ('STATE', self.dir/'state.json'),
                            ('probe', lambda host: self.guests.get(host, [])), ('ensure_tunnel', self.ensured.append),
                            ('port_free', lambda port: True), ('stop_unit', self.stop_unit)):
            patcher = patch.object(wr, name, value)
            patcher.start()
            self.addCleanup(patcher.stop)
        self.stop_works = True

    def stop_unit(self, unit):
        self.stopped.append(unit)
        return self.stop_works

    def names(self):
        return [e['name'] for e in json.loads(wr.REMOTES.read_text())[len(PHYSICAL):]]

    def test_a_failed_wall_write_is_finished_by_the_next_poll(self):
        wr.poll_once(['d69'])
        self.guests = {'d69': [guest('n9999ffff', 'fedora45-budgie')]}
        with patch.object(wr, 'write_remotes_locked', side_effect=OSError('disk full')):
            with self.assertRaises(OSError):
                wr.poll_once(['d69'])
        wr.poll_once(['d69'])
        self.assertEqual(self.names(), ['Tier1 Budgie d69'])
        self.assertNotIn('pending', json.loads(wr.STATE.read_text()))

    def test_a_unit_that_did_not_stop_stays_owned_and_is_stopped_again(self):
        wr.poll_once(['d69'])
        self.guests = {'d69': []}
        self.stop_works = False
        wr.poll_once(['d69'])
        wr.poll_once(['d69'])
        self.assertEqual(self.names(), [])
        self.assertEqual(json.loads(wr.STATE.read_text())['retiring'], ['putgd-vm-t1-d69-5946'])
        self.stop_works = True
        wr.poll_once(['d69'])
        self.assertEqual(self.stopped, ['putgd-vm-t1-d69-5946'] * 2)
        self.assertEqual(json.loads(wr.STATE.read_text())['retiring'], [])


    def test_a_guest_returning_while_its_unit_retires_waits_for_the_stop(self):
        wr.poll_once(['d69'])
        self.guests, self.stop_works = {'d69': []}, False
        wr.poll_once(['d69'])
        wr.poll_once(['d69'])
        self.guests = {'d69': [guest('n0123abcd', 'gnome-wayland')]}
        self.ensured.clear()
        wr.poll_once(['d69'])
        self.assertEqual(self.ensured, [])
        self.stop_works = True
        wr.poll_once(['d69'])
        self.assertEqual([slot['unit'] for slot in self.ensured], ['putgd-vm-t1-d69-5946'])

    def test_a_port_another_writer_took_is_given_up_and_reallocated(self):
        wr.poll_once(['d69'])
        port = json.loads(wr.STATE.read_text())['owned'][0]['port']
        wall = json.loads(wr.REMOTES.read_text())
        wall[-1] = {'name': 'Hand VM', 'port': port}
        wr.REMOTES.write_text(json.dumps(wall))
        with patch.object(wr, 'port_free', lambda p: p != port):
            wr.poll_once(['d69'])
        entries = json.loads(wr.REMOTES.read_text())[len(PHYSICAL):]
        self.assertEqual([(e['name'], e['port'] == port) for e in entries], [('Hand VM', True), ('Tier1 Ubuntu GNOME d69', False)])
        self.assertIn('putgd-vm-t1-d69-5946', self.stopped)


if __name__ == '__main__':
    unittest.main()
