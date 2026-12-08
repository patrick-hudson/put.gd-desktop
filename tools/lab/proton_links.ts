// Lab only, never bundled: the public share links of a builder's Proton lab account, and the revoke
// of the ones proton_lab.py chooses (proton_lab.py sweep-links runs it, under the Proton lock).
//
// proton_lab.py copies this file into a new folder inside a provisioned helper source tree
// (build/dependencies/proton-runtime/build-source), so `../account` is that tree's account.ts and
// its node_modules, and runs it with that tree's Bun. The account opens exactly as the helper opens
// it, so a refreshed session is saved back to the keychain the same way.
//
// Two lines on stdin, a JSON line out for each:
//   {"reference": "putgd/proton/lab-HOST", "account": EMAIL}
//       -> whether the signed-in account is that one, and the links, each with an `index` for this
//          process only and whether its folder sits directly in My files (`topFolder`)
//   {"revoke": [index, ...]}                 -> what became of each (stdin closed instead: nothing)
// Which links to revoke is proton_lab.py's decision (lab folders only, old enough). Output holds
// names, folder names, times and counts only: never a link, node or share identifier, password or
// account detail.
import { openAccount, openClient } from '../account';

type Link = { index: number; name: string; folder: string; topFolder: boolean; created: string };

const lines = console[Symbol.asyncIterator]();
async function next(): Promise<any> {
    // Closed input ends the exchange; Bun may hand over an empty last line first.
    for (;;) {
        const { value, done } = await lines.next();
        if (done) return undefined;
        if (value.trim()) return JSON.parse(value);
    }
}
function answer(value: object) { console.log(JSON.stringify(value)); }

const request = await next();
const reference = String(request?.reference ?? '');
if (!/^putgd\/proton\/lab-[a-z0-9-]+$/.test(reference)) { answer({ ok: false, error: 'invalid_request' }); process.exit(2); }
const destination = { credentials: { mode: 'keychain', reference }, settings: {} };
let ctx: Awaited<ReturnType<typeof openClient>>;
try { ctx = await openClient(await openAccount({ destination }), { destination }); }
catch (error) {
    // The helper's own codes only (keychain_unavailable, ...): never an exception's text.
    answer({ ok: false, error: (error as { code?: string })?.code ?? 'account_unavailable' });
    process.exit(1);
}
if (!ctx.auth.isLoggedIn()) { answer({ ok: false, error: 'authentication_required' }); process.exit(1); }

// The lab account is the one the registry names: nothing is revoked in any other.
let root;
try { root = await ctx.sdk.getMyFilesRootFolder(); }
catch { answer({ ok: false, error: 'account_unavailable' }); process.exit(1); }
const accountMatches = !!request.account && root.ownedBy?.email === request.account;
const folders = new Map<string, { name: string; top: boolean; read: boolean }>();
async function folder(uid: string | undefined) {
    if (!uid) return { name: '', top: false, read: true };
    if (!folders.has(uid)) {
        const [read] = await Promise.allSettled([ctx.sdk.getNode(uid)]);
        const node = read.status === 'fulfilled' ? read.value : undefined;
        folders.set(uid, { name: node?.name.ok ? node.name.value : '(unreadable)', top: node?.parentUid === root.uid,
            read: !!node?.name.ok });
    }
    return folders.get(uid)!;
}
// Every node the account shares, wherever it is, read whole before anything changes so a revoke
// can't move the list's pages.
const uids: string[] = [];
let listed = true, unreadable = 0;
try { for await (const uid of ctx.sdk.iterateSharedNodeUids()) uids.push(uid); }
catch { listed = false; }  // a list cut short: reported incomplete, never as "no links"
const links: Link[] = [], linked: string[] = [];
for (const uid of uids) {
    // Both reads finish before anything else, so no request (or the token refresh it may make) is
    // still running when the process exits.
    const [sharing, read] = await Promise.allSettled([ctx.sdk.getSharingInfo(uid), ctx.sdk.getNode(uid)]);
    if (sharing.status === 'rejected' || read.status === 'rejected') { unreadable++; continue; }
    const access = sharing.value?.urlAccess, node = read.value;
    if (!access) continue;
    const parent = await folder(node.parentUid);
    if (!parent.read) unreadable++;  // a link whose folder can't be told is never a complete sweep's
    links.push({ index: linked.length, name: node.name.ok ? node.name.value : '(unreadable)', folder: parent.name,
        topFolder: parent.top, created: new Date(access.creationTime).toISOString() });
    linked.push(uid);
}
answer({ ok: true, accountMatches, complete: listed && unreadable === 0, sharedNodes: uids.length, unreadable, links });

const chosen = await next();
const results: { index: number; revoke: string }[] = [];
for (const index of accountMatches ? chosen?.revoke ?? [] : []) {
    const uid = linked[index];
    if (uid === undefined) { results.push({ index, revoke: 'failed' }); continue; }
    try {
        await ctx.sdk.unshareNode(uid, { urlAccess: 'remove' });
        // Confirmed only by a fresh read: the sharing info is never cached.
        results.push({ index, revoke: (await ctx.sdk.getSharingInfo(uid))?.urlAccess ? 'still_public' : 'revoked' });
    } catch { results.push({ index, revoke: 'failed' }); }
}
answer({ ok: true, results });
process.exit(0);
