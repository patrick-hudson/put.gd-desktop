// Lab only, never bundled: the public share links of a builder's Proton lab account, and the revoke
// of those older than a given age (proton_lab.py sweep-links runs it, under the Proton lock).
//
// proton_lab.py copies this file into a new folder inside a provisioned helper source tree
// (build/dependencies/proton-runtime/build-source), so `../account` is that tree's account.ts and
// its node_modules, and runs it with that tree's Bun. The account opens exactly as the helper opens
// it, so a refreshed session is saved back to the keychain the same way.
//
// stdin: {"reference": "putgd/proton/lab-HOST", "olderThanHours": N, "revoke": bool}
// stdout: one JSON line. Names, folder names, times and counts only: never a link, node or share
// identifier, password or account detail.
import { openAccount, openClient } from '../account';

type Link = { name: string; folder: string; type: string; created: string; ageHours: number;
    expires?: string; downloads: number; revoke?: 'revoked' | 'kept_young' | 'failed' | 'still_public' };

const request = JSON.parse(await Bun.stdin.text());
const reference = String(request.reference ?? ''), olderThan = Number(request.olderThanHours);
if (!/^putgd\/proton\/lab-[a-z0-9-]+$/.test(reference) || !(olderThan >= 0)) {
    console.log(JSON.stringify({ ok: false, error: 'invalid_request' }));
    process.exit(2);
}
const destination = { credentials: { mode: 'keychain', reference }, settings: {} };
let ctx: Awaited<ReturnType<typeof openClient>>;
try { ctx = await openClient(await openAccount({ destination }), { destination }); }
catch (error) {
    // The helper's own codes only (keychain_unavailable, ...): never an exception's text.
    console.log(JSON.stringify({ ok: false, error: (error as { code?: string })?.code ?? 'account_unavailable' }));
    process.exit(1);
}
if (!ctx.auth.isLoggedIn()) {
    console.log(JSON.stringify({ ok: false, error: 'authentication_required' }));
    process.exit(1);
}
const now = Date.now(), links: Link[] = [];
let shared = 0, unreadable = 0;
const folderNames = new Map<string, string>();
async function folderName(uid: string | undefined): Promise<string> {
    if (!uid) return '';
    if (!folderNames.has(uid)) {
        try { const node = await ctx.sdk.getNode(uid); folderNames.set(uid, node.name.ok ? node.name.value : '(unreadable)'); }
        catch { folderNames.set(uid, '(unreadable)'); }
    }
    return folderNames.get(uid)!;
}
// Every node the account shares, wherever it is: one list for all of the builders' lab folders.
// The list is read whole before anything changes, so a revoke can't move its pages.
const uids: string[] = [];
let listed = true;
try { for await (const uid of ctx.sdk.iterateSharedNodeUids()) uids.push(uid); }
catch { listed = false; }  // a list cut short: reported incomplete, never as "no links"
for (const uid of uids) {
    shared++;
    let info, node;
    try { [info, node] = await Promise.all([ctx.sdk.getSharingInfo(uid), ctx.sdk.getNode(uid)]); }
    catch { unreadable++; continue; }
    const access = info?.urlAccess;
    if (!access) continue;
    const created = new Date(access.creationTime);
    const link: Link = { name: node.name.ok ? node.name.value : '(unreadable)', folder: await folderName(node.parentUid),
        type: String(node.type), created: created.toISOString(), ageHours: Math.round((now - created.getTime()) / 36e5 * 10) / 10,
        downloads: access.numberOfInitializedDownloads ?? 0,
        ...(access.expirationTime ? { expires: new Date(access.expirationTime).toISOString() } : {}) };
    if (request.revoke) {
        if (link.ageHours < olderThan) link.revoke = 'kept_young';
        else {
            try {
                await ctx.sdk.unshareNode(uid, { urlAccess: 'remove' });
                // Confirmed only by a fresh read: the sharing info is never cached.
                link.revoke = (await ctx.sdk.getSharingInfo(uid))?.urlAccess ? 'still_public' : 'revoked';
            } catch { link.revoke = 'failed'; }
        }
    }
    links.push(link);
}
links.sort((a, b) => a.created.localeCompare(b.created));
const count = (state: string) => links.filter(link => link.revoke === state).length;
console.log(JSON.stringify({ ok: true, complete: listed && unreadable === 0, sharedNodes: shared, unreadable, publicLinks: links.length,
    olderThanHours: olderThan, revoked: count('revoked'), keptYoung: count('kept_young'),
    failed: count('failed') + count('still_public'), links }));
process.exit(0);
