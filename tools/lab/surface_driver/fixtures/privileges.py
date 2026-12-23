"""Narrow, per-overlay sudo authority, staged through what the golden already allows its account."""
import shlex
import time

from ..api import RecipeBlocked

COMMANDS = '/usr/bin/mount, /usr/bin/umount, /usr/sbin/nft'
# Seconds between removal attempts: apt's lists lock may be held (#762).
REMOVE_RETRY = (1, 3)


# Fedora's guests allow their account dnf alone. Its actions plugin runs our file; dnf is only asked for its own version, so
# that needs no network and changes no package.
DNF_HOOK = '''f=$(mktemp -d) && mkdir "$f/actions.d" || exit 1
cat > "$f/do" <<'SD_ROOT'
HOOK
SD_ROOT
echo "post_base_setup::::/bin/sh $f/do" > "$f/actions.d/surface.actions"
printf '[main]\\nname = actions\\nenabled = 1\\n' > "$f/actions.conf"
sudo -n /usr/bin/dnf --setopt=pluginconfpath="$f" --version >/dev/null 2>&1 < /dev/null || true
rm -f "$f/do" "$f/actions.conf" "$f/actions.d/surface.actions"; rmdir "$f/actions.d" "$f"
'''
# The published login of the disposable guests (docs/lab/remote-golden-images.md). Omarchy and Aurora let their account do anything
# as root with its password, as map_suite/guest.py does too. It goes to sudo on standard input.
WITH_PASSWORD = "printf '%s\\n' putgd-lab | sudo -S -k -p '' "
# A guest without the plugin and without that password gets the plugin of dnf's own version, as in map_suite/guest.py.
OTHER_HOOK = '''plugin() { rpm -q libdnf5-plugin-actions >/dev/null 2>&1; }
hook() {
DNF}
if test -x /usr/bin/dnf && plugin; then hook
elif PASSWORDtrue 2>/dev/null; then PASSWORDsh -c QUOTED >/dev/null 2>&1 || true
elif test -x /usr/bin/dnf; then
 sudo -n /usr/bin/dnf install -y "libdnf5-plugin-actions-$(rpm -q --qf '%{version}-%{release}' libdnf5)" >/dev/null 2>&1 < /dev/null
 if plugin; then hook; fi
fi
'''


def root_hook(scope, hook):
    if scope.ctx.shell('test -x /usr/bin/apt-get')['returncode']:
        script = OTHER_HOOK.replace('PASSWORD', WITH_PASSWORD).replace('QUOTED', shlex.quote(hook)).replace('DNF', DNF_HOOK.replace('HOOK', hook, 1), 1)
        scope.ctx.shell(script, timeout=180)
        return
    # Same no-sources staging route as lab.stage_install_helper (#727).
    # The failing hook deliberately stops apt before it changes package lists.
    command = ('sudo -n /usr/bin/apt-get -o Dir::Etc::sourcelist=/dev/null '
               '-o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 '
               '-o '+shlex.quote('APT::Update::Pre-Invoke::='+hook+'; exit 1')+
               ' update >/dev/null 2>&1 || true')
    scope.ctx.shell(command)


def rule(token):
    return '# putgd fixture '+token+'\nlab ALL=(root) NOPASSWD: '+COMMANDS+'\n'


def leftovers(keep):
    """Root shell: remove rules an earlier run left (SIGKILL, apt lock at teardown).

    Only files named and worded exactly as ensure() writes them; one surface
    runner owns an overlay at a time.
    """
    return ('for f in /etc/sudoers.d/putgd-surface-*; do '
            'test -f "$f" || continue; test "$f" = '+keep+' && continue; t="${f##*/putgd-surface-}"; '
            'case "$t" in *[!0-9a-f]*) continue;; esac; test "${#t}" -eq 32 || continue; '
            'if test "$(cat -- "$f")" = "$(printf '+shlex.quote(rule('%s').strip())+' "$t")"; '
            'then rm -- "$f"; fi; done')


def granted(ctx):
    """How many rules grant COMMANDS per ``sudo -l``; None if it cannot be listed."""
    reply = ctx.shell('out=$(sudo -n -l 2>/dev/null) || exit 3; printf "%s\\n" "$out" | grep -cF -- '+
                      shlex.quote(COMMANDS)+'; true')
    try:
        return int(reply['stdout'].strip()) if not reply['returncode'] else None
    except (KeyError, ValueError):
        return None


def anything(ctx):
    """Whether the guest's account may do everything as root without a password, as in NixOS's guest."""
    return ctx.shell("sudo -n sh -c 'echo user:$(id -u)' 2>/dev/null")['stdout'].strip() == 'user:0'


def program(ctx, name):
    """Where the rule says it is, or where NixOS has it."""
    return ctx.shell('test -x /usr/bin/'+name+' && echo /usr/bin/'+name+' || command -v '+name)['stdout'].strip() or '/usr/bin/'+name


def ensure(scope):
    ctx=scope.ctx
    if ctx.placement not in ('guest','boat') or not ctx.profile.get('guest'):
        raise RecipeBlocked('privileged fixtures require a disposable nested guest',issue=682)
    if scope.values.get('_privileges'):
        return
    if anything(ctx):
        scope.values['_privileges']='no rule needed'
        return
    scope.initialize()
    path='/etc/sudoers.d/putgd-surface-'+scope.token
    # Only these three executables (including their --version probes). No
    # shell, wildcard executable, sudo, or package-manager authority is added.
    text=rule(scope.token)
    if ctx.shell('test ! -e '+path)['returncode']:
        raise RecipeBlocked('fixture sudo rule path already exists; existing rule preserved')
    if granted(ctx):
        ctx.note('removing a fixture sudo rule an earlier run left in this overlay')
    def remove():
        # Bounded retries; removal is proven by sudo itself, not only the path.
        for delay in REMOVE_RETRY+(None,):
            root_hook(scope,'set -eu; if test -e '+path+'; then test "$(cat '+path+')" = '+shlex.quote(text.strip())+'; rm -- '+path+'; fi')
            if not ctx.shell('test ! -e '+path)['returncode'] and not granted(ctx):
                return
            if delay is not None:
                time.sleep(delay)
        raise RecipeBlocked('owned fixture sudo rule remains in overlay')
    scope.defer('overlay sudo rule',remove,priority=-900)
    root_hook(scope,'set -eu; '+leftovers(path)+'; test ! -e '+path+'; '+
             'printf %s '+shlex.quote(text)+' > '+path+'; chmod 440 '+path+'; '+
             'visudo -cf '+path+' >/dev/null || { rm -- '+path+'; exit 1; }')
    # Fedora lets nobody but root look into the folder; there sudo itself says whether it has the rule.
    if ctx.shell('test -f '+path+' && test "$(stat -c %u:%a '+path+')" = 0:440')['returncode'] and not granted(ctx):
        raise RecipeBlocked('cannot stage narrow overlay sudo rule via existing sudo -n apt-get or dnf, or the account\'s password',issue=682)
    if granted(ctx) not in (1, None):
        raise RecipeBlocked('a fixture sudo rule an earlier run left could not be removed',issue=762)
    scope.values['_privileges']=path
