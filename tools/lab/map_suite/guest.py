"""The update feed check still imports these helpers by their original names."""


class Failed(Exception):
    """An outcome that was seen and is wrong."""
    expected = True


def channel(tag):
    return 'nightly' if tag.endswith('-nightly') else 'stable'


if __name__ == '__main__':
    raise SystemExit('Guest checks have been retired.')
