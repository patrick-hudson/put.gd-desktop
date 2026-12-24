"""What the two update buttons' checks read: the updater's process, and the versions in the question."""
import unittest

from tools.lab.surface_driver.recipes import update_buttons as buttons


class Updaters(unittest.TestCase):
    def test_the_program_itself_is_the_updater(self):
        for command, updater in (('/usr/bin/plasma-discover --mode update', 'plasma-discover'),
                                 ('gnome-software --mode=updates', 'gnome-software'),
                                 ('/usr/bin/python3 /usr/lib/linuxmint/mintUpdate/mintUpdate.py show', 'mintupdate'),
                                 ('mintupdate', 'mintupdate')):
            self.assertTrue(buttons.is_updater(command, updater), command)

    def test_another_program_is_not(self):
        for command in ('', 'nemo /home/lab/mintupdate-notes', 'xed --new-window /tmp/x mintupdate', '/usr/bin/gnome-software --mode=updates'):
            self.assertFalse(buttons.is_updater(command, 'mintupdate'), command)


class Question(unittest.TestCase):
    SAYS = 'Switch to stable 26.101.1 (older than 26.1224.11411- nightly)? Replaces /x/put.gd.AppImage'

    def test_both_versions_are_named(self):
        self.assertTrue(buttons.asks_about(self.SAYS, 'stable 26.101.1', '26.1224.11411-nightly'))

    def test_a_missing_or_other_version_is_not_enough(self):
        self.assertFalse(buttons.asks_about(self.SAYS, 'stable 26.101.2', '26.1224.11411-nightly'))
        self.assertFalse(buttons.asks_about(self.SAYS, 'stable 26.101.1', '26.1224.11412-nightly'))
        self.assertFalse(buttons.asks_about('Switch to stable 26.101.1?', 'stable 26.101.1', '26.1224.11411-nightly'))


if __name__ == '__main__':
    unittest.main()
