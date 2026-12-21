"""The desktop repository's GitHub names before and after its move to the putgd organization (#2554).

Releases published before the move name patrick-hudson/put.gd-desktop in their asset links,
source manifests and the Proton source catalog. GitHub redirects that path to
putgd/put.gd-desktop as long as nobody recreates it, so a recorded link under either name
refers to this repository. Never recreate patrick-hudson/put.gd-desktop: installed clients
older than the move depend on that redirect.
"""
CURRENT = 'putgd/put.gd-desktop'
LEGACY = 'patrick-hudson/put.gd-desktop'


def names(repository):
    """Every name a recorded link may use for repository: both when it is this project."""
    return (CURRENT, LEGACY) if repository in (CURRENT, LEGACY) else (repository,)


def same(recorded, repository):
    """Whether a recorded OWNER/NAME refers to repository."""
    return recorded in names(repository)
