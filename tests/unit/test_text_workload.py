"""Synthetic idle readings for the text benchmark. No resident or desktop needed."""
import pytest

from tests.performance.text.workload import idle_memory, idle_summary


ROLLUP = """Rss:               12348 kB
Pss:                7713 kB
Private_Clean:       100 kB
Private_Dirty:      6580 kB
Swap:                 12 kB
SwapPss:               6 kB
"""


def test_idle_receipt_matches_the_desktop_summary():
    forbidden = ['libgtk-3.so.0', 'libgdk-3.so.0', 'libqgtk3.so', 'KDEPlasmaPlatformTheme6.so',
                 'libssl.so.3', 'libQt6Network.so.6', 'libqopensslbackend.so', 'libqgnutlsbackend.so',
                 'libqcertonlybackend.so']
    names = ['libgdk_pixbuf-2.0.so.0', 'libcrypto.so.3', 'libQt6Core.so.6', *forbidden]
    reading = dict(rollup=ROLLUP, names=names, load=0.126, cpus=2)
    assert idle_summary(reading, 1.234, 20) == dict(
        rssKb=12348, pssKb=7713, ussKb=6680, swapKb=12,
        forbidden=forbidden, libcrypto=['libcrypto.so.3'],
        guestLoad=0.13, guestCpus=2, builderLoad=1.23, builderCpus=20)


def test_qtcore_excuses_only_the_exact_libssl_dependency():
    names = ['libssl.so.3', 'libssl.so.1.1', 'libQt6Network.so.6', 'libqopensslbackend.so']
    reading = dict(rollup=ROLLUP, names=names, load=0, cpus=2,
                   qtcoreNeeded=['libssl.so.3', 'libQt6Network.so.6', 'libqopensslbackend.so'])
    summary = idle_summary(reading, 0, 4)
    assert summary['libssl'] == 'qtcore-dt-needed'
    assert summary['forbidden'] == names[1:]


def test_missing_private_pages_cannot_be_counted_as_zero():
    reading = dict(rollup=ROLLUP.replace('Private_Clean', 'Shared_Clean'), names=[], load=0, cpus=2)
    with pytest.raises(KeyError, match='Private_Clean'):
        idle_summary(reading, 0, 4)


def test_text_workload_appends_its_own_forbidden_libraries(tmp_path):
    extra = ['libZXing.so.2', 'libarchive.so.13', 'libcurl.so.4', 'liblept.so.5',
             'libleptonica-1.85.so', 'libtesseract.so.5']
    names = [*extra, 'libgomp.so.1', 'libssl.so.3']
    (tmp_path / 'maps').write_text(''.join(f'1-2 r-xp 0 00:00 1 /lib/{n}\n' for n in [*names, names[0]])
                                   + '2-3 rw-p 0 00:00 0 [heap]\n')
    (tmp_path / 'smaps_rollup').write_text(ROLLUP)
    receipt = idle_memory(tmp_path)
    assert receipt['mapped_names'] == sorted(names)
    assert receipt['memory']['forbidden'] == ['libssl.so.3', *extra]
