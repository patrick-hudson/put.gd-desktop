import { afterEach, expect, spyOn, test } from 'bun:test';
import http2 from 'node:http2';
import zlib from 'node:zlib';
import type { AddressInfo } from 'node:net';
import { mkdtemp, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createHash } from 'node:crypto';
import { MemberRole, NodeType, RevisionState, NodeWithSameNameExistsValidationError, RateLimitedError, ServerError, ValidationError, type NodeEntity } from '@protontech/drive-sdk';
import { checkName, createFolder, createRequestDeadline, deadlineError, destinationFolder, endSession, forgetCredentials, readDestination, inspectAccount, keychainFailure, sessionUnread, sharePasswordTarget, stat, upload, share, serviceFailure, transferHost, REREAD_PAUSES_MS, UPLOAD_STALL_FLOOR_MS, UPLOAD_FINALIZE_FLOOR_MS } from './runtime';
import { createProgressReporter } from './progress';
import { ProtocolError, makeReceipt, type JsonObject } from './protocol';
import { RequestCache } from './crypto-cache';
import { LINK_AHEAD_MS, LinkAhead, LinkOpenPGP, SLOW_ANSWER_MS, SessionApiClient, SharedAccountReads, endProtonSession, fastestConnectionFetch, keepUserDataAcrossRefresh, keychain, linkPasswordAhead, linkPreparation, saveToKeychain, sessionSaved } from './account';
import { initSharingModule } from '@protontech/drive-sdk/internal/sharing';
import { Addresses } from 'proton-drive-sdk-account';
import { Credentials } from './upstream/cli/src/credentials/credentials';
import { HTTPClient } from './upstream/cli/src/api/httpClient';
import { AccountApiError, ApiClient } from 'proton-drive-sdk-account';

type Context = Parameters<typeof inspectAccount>[0];
type Call = { method: string; args: unknown[] };
test('account response hooks synchronize crypto server time using official header precedence', async () => {
    // Crypto time is monotonic module state: isolate it from other SDK tests.
    const script = `
        import assert from 'node:assert/strict';
        import { accountResponseHooks } from './account.ts';
        import { serverTime } from '@protontech/crypto/serverTime';
        const hooks = accountResponseHooks(() => { throw new Error('unexpected requirement refusal'); });
        for (const [headers, expected] of [
            [{ date: 'Fri, 09 Oct 2026 05:00:00 GMT' }, '2026-10-09T05:00:00.000Z'],
            [{ 'x-pm-date': 'invalid', date: 'Sat, 10 Oct 2026 05:00:00 GMT' }, '2026-10-10T05:00:00.000Z'],
            [{ 'x-pm-date': 'Sun, 11 Oct 2026 06:00:00 GMT', date: 'Mon, 12 Oct 2026 06:00:00 GMT' }, '2026-10-11T06:00:00.000Z'],
            [{ date: 'invalid' }, '2026-10-11T06:00:00.000Z'],
        ]) {
            for (const hook of hooks) await hook({ request: new Request('https://synthetic.invalid'), options: {}, response: new Response(null, { headers }), state: {} });
            assert.equal(serverTime().toISOString(), expected);
        }
        let refused = false;
        const refusing = accountResponseHooks(() => { refused = true; throw new Error('requirement_refused'); });
        assert.throws(() => {
            for (const hook of refusing) hook({ request: new Request('https://synthetic.invalid'), options: {}, response: new Response(null, { headers: { 'x-pm-drive-platform-requirements': 'required=99.0.0' } }), state: {} });
        }, /requirement_refused/);
        assert.equal(refused, true);
        console.log('server-time-hooks-passed');`;
    const child = Bun.spawn([process.execPath, '--eval', script], {
        cwd: import.meta.dir, stdout: 'pipe', stderr: 'pipe',
    });
    const [stdout, stderr, code] = await Promise.all([
        new Response(child.stdout).text(), new Response(child.stderr).text(), child.exited,
    ]);
    expect(code).toBe(0); expect(stderr).toBe(''); expect(stdout.trim()).toBe('server-time-hooks-passed');
});
const destination = { providerId: 'proton-drive', profileId: 'profile', profileRevision: 'revision',
    settings: { accountRootUid: 'root', folderUid: '' }, credentials: { mode: 'keychain', reference: 'synthetic-reference' } };
const setup = { schemaVersion: 1, method: 'inspectAccount', destination, options: { name: 'Uploads' } };
function folder(uid: string, parentUid?: string): NodeEntity {
    return { uid, parentUid, type: NodeType.Folder, name: { ok: true, value: uid === 'root' ? 'My files' : 'Uploads' },
        keyAuthor: { ok: true, value: 'synthetic@example.invalid' }, nameAuthor: { ok: true, value: 'synthetic@example.invalid' },
        directRole: MemberRole.Admin, ownedBy: { email: 'synthetic@example.invalid' }, isShared: false, isSharedByUrl: false,
        creationTime: new Date(0), modificationTime: new Date(0), treeEventScopeId: 'scope' };
}
// Only SDK methods reached by production setup/stat functions are stubbed.
// This proves their branching and scope, not a live account or desktop gate.
function context(options: { rootUid?: string; listedUids?: string[]; listThrows?: boolean; batchThrows?: boolean } = {}) {
    const calls: Call[] = [];
    let listCompleted = false, linkPrepared = false, settledBeforeChange = 0, transfers: ((host: string) => void) | undefined;
    let linkSent: (() => void) | undefined, commitSeen: (() => void) | undefined;
    const ctx = { auth: { isLoggedIn: () => true }, fresh: (read: () => Promise<unknown>) => read(),
        warm: () => { calls.push({ method: 'warm', args: [] }); },
        modulusAhead: () => { calls.push({ method: 'modulus', args: [] }); return () => { calls.push({ method: 'modulus-unused', args: [] }); }; },
        watchTransfers: (seen?: (host: string) => void) => { transfers = seen; },
        watchCommit: (seen?: () => void) => { commitSeen = seen; },
        prepareLink: () => { calls.push({ method: 'prepare-link', args: [] }); linkPrepared = true; },
        linkBeingMade: (making: boolean) => { calls.push({ method: 'link-being-made', args: [making] }); },
        linkRequested: (sent?: () => void) => { linkSent = sent; },
        linkPrepared: () => linkPrepared,
        linkUnused: () => { calls.push({ method: 'link-unused', args: [] }); linkPrepared = false; },
        connectionSettled: () => { ++settledBeforeChange; }, sdk: {
        // The batched read: the root as the service names it, and each node the single-node
        // stub answers. A node whose lookup the stub refuses is absent from the batch.
        iterateNodes: async function* (uids: string[]) {
            calls.push({ method: 'nodes', args: [uids] });
            for (const uid of uids) {
                if (uid === (options.rootUid ?? 'root')) { yield folder(uid); continue; }
                let node;
                try { node = await (ctx.sdk as any).getNode(uid); } catch (error) { if (options.batchThrows) throw error; continue; }
                yield node;
            }
        },
        getMyFilesRootFolder: async () => {
            calls.push({ method: 'root', args: [] }); return folder(options.rootUid ?? 'root');
        },
        iterateFolderChildren: async function* (...args: unknown[]) {
            calls.push({ method: 'children', args }); yield folder('folder', 'root');
        },
        createFolder: async (...args: unknown[]) => {
            calls.push({ method: 'create', args }); return folder('new-folder', 'root');
        },
        getNode: async (uid: string) => {
            if (uid === 'folder') return folder('folder', 'root');
            throw new Error('Synthetic denied lookup');
        },
        iterateFolderChildrenNodeUids: async function* (...args: unknown[]) {
            calls.push({ method: 'uids', args });
            for (const uid of options.listedUids ?? []) yield uid;
            if (options.listThrows) throw new Error('Synthetic incomplete listing');
            listCompleted = true;
        },
    } } as unknown as Context;
    return { ctx, calls, listCompleted: () => listCompleted, transfer: (host: string) => transfers?.(host), watching: () => !!transfers,
        commit: () => commitSeen?.(), watchingCommit: () => !!commitSeen,
        prepared: (value: boolean) => { linkPrepared = value; }, settledBeforeChange: () => settledBeforeChange,
        // What the HTTP client does once the request that creates a link is on its way.
        linkSent: () => linkSent?.(), hearingLink: () => !!linkSent };
}
function statRequest(): JsonObject {
    const upload = { schemaVersion: 1, method: 'upload', destination: {
        ...destination, settings: { accountRootUid: 'root', folderUid: 'folder' } }, candidate: 'photo.png',
        publicationId: 'publication', artifact: { sha256: 'a'.repeat(64) } };
    return { ...upload, method: 'stat', receipt: makeReceipt(upload, 'file-node', 'file-revision') };
}
test('inspect accepts a matching configured account before any folder is selected', async () => {
    const stub = context();
    expect(await inspectAccount(stub.ctx, setup)).toEqual({ accountRootUid: 'root', accountEmail: 'synthetic@example.invalid', folders: [{ uid: 'folder', name: 'Uploads' }] });
    expect(stub.calls.map(call => call.method)).toEqual(['warm', 'root', 'children']);
    expect(stub.calls[2].args[0]).toBe('root');
    expect(stub.calls[2].args[1]).toEqual({ type: NodeType.Folder });
});
test('first folder creation accepts matching configured account with empty folder UID', async () => {
    const stub = context();
    expect(await createFolder(stub.ctx, setup)).toEqual({ uid: 'new-folder', name: 'Uploads', accountRootUid: 'root' });
    expect(stub.calls).toEqual([{ method: 'warm', args: [] }, { method: 'root', args: [] }, { method: 'create', args: ['root', 'Uploads'] }]);
});
test('wrong configured account rejects inspection and creation before either SDK action', async () => {
    for (const operation of [inspectAccount, createFolder]) {
        const stub = context({ rootUid: 'other-root' });
        await expect(operation(stub.ctx, setup)).rejects.toThrow('account_changed');
        expect(stub.calls).toEqual([{ method: 'warm', args: [] }, { method: 'root', args: [] }]);
    }
});
test('another account under the configured root rejects file operations whatever the batch returned', async () => {
    const request = { ...setup, destination: { ...destination, settings: { accountRootUid: 'root', folderUid: 'folder' } } };
    for (const batchThrows of [false, true]) {
        const stub = context({ rootUid: 'other-root', batchThrows });
        (stub.ctx.sdk as any).getNode = async () => { throw new Error('Synthetic foreign volume'); };
        await expect(destinationFolder(stub.ctx, request)).rejects.toThrow('account_changed');
    }
});
test('the folder and a further node are read from the service in one batch, past the request cache', async () => {
    const stub = context(); let fresh = 0, batchesWhileFresh = 0, reading = false;
    stub.ctx.fresh = async read => { ++fresh; reading = true; try { return await read(); } finally { reading = false; } };
    const batch = (stub.ctx.sdk as any).iterateNodes;
    (stub.ctx.sdk as any).iterateNodes = (...args: unknown[]) => { if (reading) ++batchesWhileFresh; return batch(...args); };
    const request = { ...setup, destination: { ...destination, settings: { accountRootUid: 'root', folderUid: 'folder' } } };
    const { folder: selected, nodes } = await readDestination(stub.ctx, request, ['file-node', 'folder']);
    expect(selected.uid).toBe('folder'); expect([...nodes.keys()]).toEqual(['root', 'folder']);
    expect(fresh).toBe(1); expect(batchesWhileFresh).toBe(1);
    expect(stub.calls.filter(call => call.method === 'nodes').map(call => call.args[0])).toEqual([['root', 'folder', 'file-node']]);
});
test('a folder the service no longer returns, or one outside My files, is an unavailable destination', async () => {
    for (const parent of [undefined, 'elsewhere']) {
        const stub = context();
        (stub.ctx.sdk as any).getNode = async (uid: string) => { if (parent) return folder(uid, parent); throw new Error('Synthetic missing folder'); };
        const request = { ...setup, destination: { ...destination, settings: { accountRootUid: 'root', folderUid: 'folder' } } };
        await expect(destinationFolder(stub.ctx, request)).rejects.toThrow('destination_unavailable');
    }
});
test('file operations still require a selected folder', async () => {
    const stub = context();
    await expect(destinationFolder(stub.ctx, setup)).rejects.toThrow('invalid_request');
    expect(stub.calls).toEqual([]);
});
test('failed node lookup remains unknown when destination UID listing contains the target', async () => {
    const stub = context({ listedUids: ['other-node', 'file-node'] });
    expect((await stat(stub.ctx, statRequest())).status).toBe('unknown');
    expect(stub.calls.map(call => call.method)).toEqual(['warm', 'nodes', 'warm', 'root', 'uids']);
    expect(stub.calls[1].args[0]).toEqual(['root', 'folder', 'file-node']);
    expect(stub.calls.at(-1)?.args[0]).toBe('folder');
});
test('failed node lookup is missing only after a complete destination UID list excludes it', async () => {
    const stub = context({ listedUids: ['other-node'] });
    expect((await stat(stub.ctx, statRequest())).status).toBe('missing');
    expect(stub.listCompleted()).toBe(true);
});
test('failed or incomplete destination UID listing cannot establish absence', async () => {
    const stub = context({ listedUids: ['other-node'], listThrows: true });
    expect((await stat(stub.ctx, statRequest())).status).toBe('unknown');
    expect(stub.listCompleted()).toBe(false);
});

test('name preflight uses SDK hashed availability without listing unrelated folder contents', async () => {
    for (const available of ['photo.png', 'photo (1).png']) {
        const stub = context();
        (stub.ctx.sdk as any).getAvailableName = async (...args: unknown[]) => { stub.calls.push({ method: 'available', args }); return available; };
        const request = { ...setup, destination: { ...destination, settings: { accountRootUid: 'root', folderUid: 'folder' } }, candidate: 'photo.png' };
        const result = await checkName(stub.ctx, request);
        expect(result.status).toBe(available === 'photo.png' ? 'absent' : 'present');
        expect(stub.calls.map(call => call.method)).toEqual(['warm', 'nodes', 'warm', 'root', 'available']);
        expect(stub.calls[4].args).toEqual(['folder', 'photo.png', NodeType.File]);
    }
});
test('failed name availability is inconclusive rather than permission-as-absence', async () => {
    const stub = context();
    (stub.ctx.sdk as any).getAvailableName = async () => { throw new Error('Synthetic denied name lookup'); };
    const request = { ...setup, destination: { ...destination, settings: { accountRootUid: 'root', folderUid: 'folder' } }, candidate: 'photo.png' };
    expect((await checkName(stub.ctx, request)).status).toBe('inconclusive');
});

test('production upload wires the SDK progress callback and confirms publication only through completion', async () => {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-progress-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(65536, 112);
    await writeFile(path, data, { mode: 0o600 });
    let progressType: string | undefined;
    try {
        const stub = context();
        (stub.ctx.sdk as any).getFileUploader = async () => ({
            uploadFromStream: async (stream: ReadableStream, thumbnails: unknown[], onProgress?: (bytes: number) => void) => {
                progressType = typeof onProgress;
                const reader = stream.getReader();
                while (!(await reader.read()).done) {}
                onProgress?.(100000); onProgress?.(65536); // Retry rollback; overhead can exceed artifact size.
                return { completion: async () => ({ nodeUid: 'file-node', nodeRevisionUid: 'file-revision' }) };
            },
        });
        const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent',
            artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } });
        expect(progressType).toBe('function'); expect(result.status).toBe('uploaded');
        expect(result.receipt.objectReference.revisionUid).toBe('file-revision');
    } finally { await rm(directory, { recursive: true, force: true }); }
});

test('unfinished upload collision remains distinguishable without overriding another client draft', async () => {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-draft-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(32, 112);
    await writeFile(path, data, { mode: 0o600 });
    try {
        const stub = context(); let override;
        (stub.ctx.sdk as any).getFileUploader = async (_folder: string, _name: string, metadata: { overrideExistingDraftByOtherClient?: boolean }) => {
            override = metadata.overrideExistingDraftByOtherClient;
            return { uploadFromStream: async () => { throw new NodeWithSameNameExistsValidationError('Synthetic draft', 2500, 'draft-node', true); } };
        };
        const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent',
            artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } });
        expect(result.status).toBe('collision'); expect(result.error.code).toBe('upload_draft_conflict');
        expect(override).not.toBe(true);
    } finally { await rm(directory, { recursive: true, force: true }); }
});


test('name and ownership failures retain safe service recovery codes', async () => {
    const cases = [
        [new RateLimitedError('synthetic-private-provider-detail'), 'rate_limited'],
        [new ValidationError('synthetic-private-provider-detail', 2011), 'permission_denied'],
        [new ValidationError('synthetic-private-provider-detail', 200002), 'quota_exceeded'],
        [new ValidationError('synthetic-private-provider-detail', 200003), 'destination_file_too_large_for_plan'],
        [Object.assign(new ServerError('synthetic-private-provider-detail'), { statusCode: 401 }), 'authentication_required'],
    ] as const;
    for (const [error, code] of cases) {
        const stub = context();
        (stub.ctx.sdk as any).getAvailableName = async () => { throw error; };
        const check: JsonObject = await checkName(stub.ctx, { ...statRequest(), method: 'checkName' });
        expect(check.status).toBe('inconclusive');
        expect(check.error.code).toBe(code);
        expect(JSON.stringify(check)).not.toContain('synthetic-private-provider-detail');
        (stub.ctx.sdk as any).getMyFilesRootFolder = async () => { throw error; };
        const inspected: JsonObject = await stat(stub.ctx, statRequest());
        expect(inspected.status).toBe('unknown');
        expect(inspected.error.code).toBe(code);
    }
});

test('quota and rate limiting after upload dispatch retain uncertainty and recovery guidance', async () => {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-p1-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(32, 112);
    await writeFile(path, data, { mode: 0o600 });
    try {
        for (const [error, code] of [
            [new ValidationError('synthetic-private-provider-detail', 200002), 'quota_exceeded'],
            [new ValidationError('synthetic-private-provider-detail', 200003), 'destination_file_too_large_for_plan'],
            [new RateLimitedError('synthetic-private-provider-detail'), 'rate_limited'],
        ] as const) {
            const stub = context(); let dispatched = 0;
            (stub.ctx.sdk as any).getFileUploader = async () => { ++dispatched; throw error; };
            const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent',
                artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } });
            expect(dispatched).toBe(1);
            expect(result.status).toBe('unknown');
            expect(result.error.code).toBe(code);
            expect(JSON.stringify(result)).not.toContain('synthetic-private-provider-detail');
        }
    } finally { await rm(directory, { recursive: true, force: true }); }
});


function sharingContext() {
    const stub = context();
    const request: JsonObject = { ...statRequest(), method: 'share', options: { action: 'create', expirationDays: 2, passwordReference: null } };
    const proof = request.receipt;
    let reads = 0, mutations = 0, changedAfter = false, deniedAfter = false;
    let revision = proof.objectReference.revisionUid;
    let sharingError: Error | undefined, expiration: Date | undefined;
    (stub.ctx.sdk as any).getNode = async (uid: string) => {
        if (uid === 'folder') return folder('folder', 'root');
        ++reads;
        if (deniedAfter && mutations) throw new ValidationError('synthetic-private-provider-detail', 2011);
        return { ...folder(uid, 'folder'), type: NodeType.File, name: { ok: true, value: 'photo.png' },
            activeRevision: { uid: changedAfter && mutations ? 'changed-revision' : revision, state: RevisionState.Active,
                contentAuthor: { ok: true, value: 'synthetic@example.invalid' },
                claimedAdditionalMetadata: { putgd: { publicationId: 'publication', sha256: 'a'.repeat(64) } } } };
    };
    (stub.ctx.sdk as any).iterateFolderChildrenNodeUids = async function* () { throw new ValidationError('synthetic-private-provider-detail', 2011); };
    const info = () => {
        if (sharingError) throw sharingError;
        return { urlAccess: { url: 'https://synthetic.invalid/share#capability', expirationTime: expiration } };
    };
    (stub.ctx.sdk as any).shareNode = async (...args: unknown[]) => { ++mutations; stub.calls.push({ method: 'share', args }); return info(); };
    (stub.ctx.sdk as any).unshareNode = async () => { ++mutations; if (sharingError) throw sharingError; return {}; };
    (stub.ctx.sdk as any).getSharingInfo = async () => info();
    return { ...stub, request, reads: () => reads, mutations: () => mutations,
        changeBefore: () => { revision = 'changed-revision'; }, changeAfter: () => { changedAfter = true; },
        denyAfter: () => { deniedAfter = true; }, failSharing: (error: Error) => { sharingError = error; },
        expire: () => { expiration = new Date(Date.now() - 1000); } };
}
test('a plan or quota refusal settles as failed only when the name is still free afterwards', async () => {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-plan-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(32, 112);
    await writeFile(path, data, { mode: 0o600 });
    try {
        // Free name: neither a completed file nor a draft holds it, so nothing was created (#201).
        // Taken name (a draft the SDK could not delete, or a racing file) or a failed query stays unknown.
        for (const [serviceCode, code] of [[200003, 'destination_file_too_large_for_plan'], [200002, 'quota_exceeded']] as const) {
            for (const [available, expected] of [['photo.png', 'failed'], ['photo (1).png', 'unknown'], [undefined, 'unknown']] as const) {
                const stub = context();
                (stub.ctx.sdk as any).getFileUploader = async () => ({
                    uploadFromStream: async () => ({ completion: async () => { throw new ValidationError('synthetic-private-provider-detail', serviceCode); } }),
                });
                (stub.ctx.sdk as any).getAvailableName = async (...args: unknown[]) => {
                    stub.calls.push({ method: 'available', args });
                    if (available === undefined) throw new Error('Synthetic denied name lookup');
                    return available;
                };
                const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent',
                    artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } });
                expect(result.status).toBe(expected);
                expect(result.error.code).toBe(code);
                expect(stub.calls.filter(call => call.method === 'available').map(call => call.args)).toEqual([['folder', 'photo.png', NodeType.File]]);
                expect(JSON.stringify(result)).not.toContain('synthetic-private-provider-detail');
            }
        }
        // Other refusals never consult the name: rate limiting says nothing about what was created.
        const stub = context(); let consulted = 0;
        (stub.ctx.sdk as any).getFileUploader = async () => { throw new RateLimitedError('synthetic-private-provider-detail'); };
        (stub.ctx.sdk as any).getAvailableName = async () => { ++consulted; return 'photo.png'; };
        const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent',
            artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } });
        expect(result.status).toBe('unknown'); expect(result.error.code).toBe('rate_limited'); expect(consulted).toBe(0);
    } finally { await rm(directory, { recursive: true, force: true }); }
});

test('changed revision blocks sharing before mutation and suppresses a raced link after mutation', async () => {
    for (const when of ['before', 'after']) {
        const stub = sharingContext();
        if (when === 'before') stub.changeBefore(); else stub.changeAfter();
        const result = await share(stub.ctx, stub.request);
        expect(result.status).toBe('changed');
        expect(result.linkAvailable).toBe(false); expect(result.receipt.directUrl).toBe('');
        expect(stub.mutations()).toBe(when === 'before' ? 0 : 1);
        expect(result.receipt.objectReference).toEqual(stub.request.receipt.objectReference);
    }
});
test('sharing failures and denied postchecks retain unknown outcomes without exposing an old link', async () => {
    for (const action of ['create', 'revoke', 'inspect']) {
        const stub = sharingContext(); stub.request.options.action = action;
        stub.request.receipt.directUrl = 'https://synthetic.invalid/old#capability';
        stub.failSharing(new RateLimitedError('synthetic-private-provider-detail'));
        const result = await share(stub.ctx, stub.request);
        expect(result.status).toBe('unknown'); expect(result.error.code).toBe('rate_limited');
        expect(result.linkAvailable).toBe(false); expect(result.receipt.directUrl).toBe('');
        expect(stub.mutations()).toBe(action === 'inspect' ? 0 : 1);
        expect(JSON.stringify(result)).not.toContain('synthetic-private-provider-detail');
    }
    const denied = sharingContext(); denied.denyAfter();
    const result = await share(denied.ctx, denied.request);
    expect(denied.mutations()).toBe(1); expect(result.status).toBe('unknown');
    expect(result.error.code).toBe('permission_denied'); expect(result.receipt.directUrl).toBe('');
});
test('a link password the keychain answers with nothing hands the share to a fresh helper, changing nothing (#2314)', async () => {
    // On KDE a new process's keychain session can answer nothing for its whole life (#1418).
    expect(keychainFailure(false)).toBe('session_unread');
    expect(keychainFailure(true)).toBe('keychain_unavailable');
    const read = spyOn(Bun.secrets, 'get').mockResolvedValue(null);
    try {
        const stub = sharingContext(); stub.request.options.passwordReference = 'putgd/proton/link/synthetic';
        let failure: unknown;
        try { await share(stub.ctx, stub.request); } catch (error) { failure = error; }
        expect((failure as ProtocolError).code).toBe('session_unread');
        expect(read).toHaveBeenCalledTimes(1); expect(stub.mutations()).toBe(0);
    } finally { read.mockRestore(); }
});
// A keychain in memory in place of Bun's: nothing reaches the desktop's.
async function withKeychain(entries: Record<string, string>, run: (left: () => string[], erased: ReturnType<typeof spyOn>) => Promise<void>) {
    const kept = new Map(Object.entries(entries));
    const get = spyOn(Bun.secrets, 'get').mockImplementation((async ({ name }: { name: string }) => kept.get(name) ?? null) as any);
    const set = spyOn(Bun.secrets, 'set').mockImplementation((async ({ name, value }: { name: string; value: string }) => { kept.set(name, value); }) as any);
    const erased = spyOn(Bun.secrets, 'delete').mockImplementation((async ({ name }: { name: string }) => kept.delete(name)) as any);
    try { await run(() => [...kept.keys()].sort(), erased); }
    finally { get.mockRestore(); set.mockRestore(); erased.mockRestore(); }
}
const forgetting = (passwordReference?: string) => ({ method: 'forgetCredentials', options: { passwordReference },
    destination: { settings: {}, credentials: { mode: 'keychain', reference: 'login' } } });
const failureCode = (run: Promise<unknown>) => run.then(() => 'none', error => (error as ProtocolError).code);
test('forgetting a login deletes it and the link password, whether or not Proton answers (#3151)', async () => {
    const entries = { login: 'synthetic', link: 'synthetic', other: 'synthetic' };
    for (const [end, revoked] of [[async () => true, true], [async () => false, false], [async () => { throw new Error('offline'); }, false]] as const)
        await withKeychain(entries, async left => {
            expect(await forgetCredentials(forgetting('link'), false, end)).toEqual({ deleted: true, revoked });
            expect(left()).toEqual(['other']);
        });
    await withKeychain(entries, async left => {
        await forgetCredentials(forgetting(), false, async () => true);
        expect(left()).toEqual(['link', 'other']);
    });
});
test('a login that is not there, or cannot be deleted, is never called deleted (#3151)', async () => {
    let ended = 0; const end = async () => { ended++; return true; };
    await withKeychain({ other: 'synthetic' }, async left => {
        expect(await failureCode(forgetCredentials(forgetting('link'), false, end))).toBe('session_unread');
        // The helper told so believes it, and the application then looks for a locked keychain.
        expect(await failureCode(forgetCredentials(forgetting('link'), true, end))).toBe('authentication_required');
        expect(ended).toBe(0); expect(left()).toEqual(['other']);
    });
    await withKeychain({ login: 'synthetic' }, async (left, erased) => {
        erased.mockImplementation((async () => { throw new Error('refused'); }) as any);
        expect(await failureCode(forgetCredentials(forgetting(), false, end))).toBe('session_unread');
        expect(await failureCode(forgetCredentials(forgetting(), true, end))).toBe('keychain_unavailable');
        expect(left()).toEqual(['login']);
    });
});
test('signing out ends only the session put.gd made, and an ended one counts as over (#3151)', async () => {
    const originalFetch = globalThis.fetch, logger = { debug() {}, info() {}, warn() {}, error() {} } as any;
    const signOut = async (answer: (path: string) => number) => {
        const asked: string[] = [];
        globalThis.fetch = (async (input: RequestInfo | URL) => {
            const request = input as Request, url = new URL(request.url);
            asked.push(`${request.method} ${url.pathname}${url.search} ${request.headers.get('x-pm-uid')}`);
            return Response.json({ Code: 0 }, { status: answer(url.pathname) });
        }) as typeof fetch;
        const credentials = new Credentials({ save: async () => {}, remove: async () => {}, load: async () => ({ userKeyPassword: 'synthetic',
            session: { uid: 'synthetic-uid', accessToken: 'synthetic-access', refreshToken: 'synthetic-refresh' } }) } as any, logger);
        await credentials.load();
        const apiClient = new SessionApiClient({ baseUrl: 'https://synthetic.invalid', appVersion: 'synthetic', credentials, logger });
        return { over: await endProtonSession({ auth: credentials, apiClient }), asked };
    };
    try {
        expect(await signOut(() => 200)).toEqual({ over: true, asked: ['DELETE /auth/v4?Child=1 synthetic-uid'] });
        expect((await signOut(() => 403)).over).toBe(false);
        // Expired: over when Proton refuses to refresh it, not known when Proton is only busy.
        expect((await signOut(path => path.endsWith('/refresh') ? 422 : 401)).over).toBe(true);
        expect((await signOut(path => path.endsWith('/refresh') ? 503 : 401)).over).toBe(false);
    } finally { globalThis.fetch = originalFetch; }
});
test('a link password never replaces an entry: a helper told sessionRetry saves anything else elsewhere (#2314)', () => {
    const serialized = JSON.stringify({ schemaVersion: 1, kind: 'share-password', value: 'synthetic' });
    const other = JSON.stringify({ schemaVersion: 1, kind: 'share-password', value: 'other' });
    for (const told of [false, true]) {
        expect(sharePasswordTarget(null, serialized, told)).toBe('save');
        expect(sharePasswordTarget(undefined, serialized, told)).toBe('save');
        expect(sharePasswordTarget(serialized, serialized, told)).toBe('same');
    }
    // What a first helper finds is somebody's; what a retried one finds may be the first one's leftover.
    for (const stored of [other, '\u0007\ufffd\u0012garbled']) {
        expect(sharePasswordTarget(stored, serialized, false)).toBe('taken');
        expect(sharePasswordTarget(stored, serialized, true)).toBe('elsewhere');
    }
});
test('sharing preserves protection options and expired inspection never creates a replacement link', async () => {
    const stub = sharingContext();
    const result = await share(stub.ctx, stub.request);
    expect(result.status).toBe('shared'); expect(stub.mutations()).toBe(1); expect(stub.reads()).toBe(2);
    const options = stub.calls.find(call => call.method === 'share')!.args[1] as { urlAccess: { expiration: Date; role: MemberRole } };
    expect(options.urlAccess.role).toBe(MemberRole.Viewer);
    expect(options.urlAccess.expiration.getTime() - Date.now()).toBeGreaterThan(2 * 86400000 - 10000);
    stub.request.options.action = 'inspect'; stub.expire();
    const expired = await share(stub.ctx, stub.request);
    expect(expired.status).toBe('private'); expect(expired.receipt.directUrl).toBe(''); expect(stub.mutations()).toBe(1);
});
test('a file over the plan limit is not reported as a full drive', () => {
    const result = serviceFailure(new ValidationError('synthetic-private-provider-detail', 200003));
    expect(result.code).toBe('destination_file_too_large_for_plan');
    expect(result.message).toContain('Proton plan');
    expect(result.message).not.toContain('capacity');
    expect(JSON.stringify(result)).not.toContain('synthetic-private-provider-detail');
    expect(serviceFailure(new ValidationError('synthetic-private-provider-detail', 200001)).code).toBe('quota_exceeded');
});
test('service classification accepts typed account errors and never trusts raw exception properties', () => {
    for (const [httpCode, code] of [[401, 'authentication_required'], [403, 'permission_denied'], [429, 'rate_limited']] as const) {
        const result = serviceFailure(new AccountApiError('synthetic-private-provider-detail', { httpCode, debug: { secret: 'synthetic-secret' } }));
        expect(result.code).toBe(code); expect(result.details).toEqual({});
        expect(JSON.stringify(result)).not.toContain('synthetic-');
    }
    expect(serviceFailure({ statusCode: 401, code: 2011, message: 'synthetic-secret' }).code).toBe('operation_failed');
});
test('official account refresh handles expired access, revoked refresh and refresh rate limiting', async () => {
    const originalFetch = globalThis.fetch;
    try {
        for (const refreshStatus of [200, 401, 429]) {
            let token = 'synthetic-expired', signedOut = 0, saved = 0;
            const calls: string[] = [];
            const credentials = { uid: 'synthetic-uid', get accessToken() { return token; }, refreshToken: 'synthetic-refresh',
                on: () => {}, signOut: async () => { ++signedOut; token = ''; },
                setSessionInfo: async (value: { accessToken: string }) => { ++saved; token = value.accessToken; } };
            globalThis.fetch = (async (input: RequestInfo | URL) => {
                const request = input as Request;
                const refresh = new URL(request.url).pathname.includes('/auth/v4/refresh');
                calls.push(refresh ? 'refresh' : 'resource');
                if (refresh) return Response.json(refreshStatus === 200 ? { UID: 'synthetic-uid', AccessToken: 'synthetic-new', RefreshToken: 'synthetic-new-refresh' } : { Code: 0 }, { status: refreshStatus });
                return Response.json({}, { status: request.headers.get('Authorization') === 'Bearer synthetic-new' ? 200 : 401 });
            }) as typeof fetch;
            const logger = { debug() {}, info() {}, warn() {}, error() {} };
            const client = new ApiClient({ baseUrl: 'https://synthetic.invalid', appVersion: 'external-drive-put_gd@0.1.1-alpha', credentials: credentials as any, logger });
            const response = await client.authenticatedRequest('https://synthetic.invalid/drive/v2/test', { retry: 0, throwHttpErrors: false });
            expect(response.status).toBe(refreshStatus === 200 ? 200 : 401);
            expect(calls).toEqual(refreshStatus === 200 ? ['resource', 'refresh', 'resource'] : ['resource', 'refresh']);
            expect(saved).toBe(refreshStatus === 200 ? 1 : 0);
            expect(signedOut).toBe(refreshStatus === 401 ? 1 : 0);
            if (refreshStatus === 429) expect(token).toBe('synthetic-expired');
        }
        // ky 2.x strips throwHttpErrors and timeout from hook options; refresh replay must preserve
        // both so a post-refresh non-200 response returns to the Drive SDK without throwing or
        // triggering extra ky retries, while callers expecting HTTPError still receive it.
        for (const afterStatus of [422, 500]) {
            let token = 'synthetic-expired';
            const calls: string[] = [];
            const credentials = { uid: 'synthetic-uid', get accessToken() { return token; }, refreshToken: 'synthetic-refresh',
                on: () => {}, signOut: async () => { token = ''; },
                setSessionInfo: async (value: { accessToken: string }) => { token = value.accessToken; } };
            globalThis.fetch = (async (input: RequestInfo | URL) => {
                const request = input as Request;
                const refresh = new URL(request.url).pathname.includes('/auth/v4/refresh');
                calls.push(refresh ? 'refresh' : 'resource');
                if (refresh) return Response.json({ UID: 'synthetic-uid', AccessToken: 'synthetic-new', RefreshToken: 'synthetic-new-refresh' }, { status: 200 });
                return Response.json({ Code: 200003 }, { status: request.headers.get('Authorization') === 'Bearer synthetic-new' ? afterStatus : 401 });
            }) as typeof fetch;
            const logger = { debug() {}, info() {}, warn() {}, error() {} };
            const client = new ApiClient({ baseUrl: 'https://synthetic.invalid', appVersion: 'external-drive-put_gd@0.1.1-alpha', credentials: credentials as any, logger });
            const http = new HTTPClient(client);
            const response = await http.fetchJson({ url: 'https://synthetic.invalid/drive/v2/test', method: 'GET', headers: new Headers(), timeoutMs: 5000 });
            expect(response.status).toBe(afterStatus);
            expect(calls).toEqual(['resource', 'refresh', 'resource']);
        }
        // AccountApi-style callers (default throwHttpErrors: true) still throw HTTPError after refresh.
        {
            let token = 'synthetic-expired';
            const credentials = { uid: 'synthetic-uid', get accessToken() { return token; }, refreshToken: 'synthetic-refresh',
                on: () => {}, signOut: async () => { token = ''; },
                setSessionInfo: async (value: { accessToken: string }) => { token = value.accessToken; } };
            globalThis.fetch = (async (input: RequestInfo | URL) => {
                const request = input as Request;
                if (new URL(request.url).pathname.includes('/auth/v4/refresh'))
                    return Response.json({ UID: 'synthetic-uid', AccessToken: 'synthetic-new', RefreshToken: 'synthetic-new-refresh' }, { status: 200 });
                return Response.json({ Code: 2011 }, { status: request.headers.get('Authorization') === 'Bearer synthetic-new' ? 403 : 401 });
            }) as typeof fetch;
            const logger = { debug() {}, info() {}, warn() {}, error() {} };
            const client = new ApiClient({ baseUrl: 'https://synthetic.invalid', appVersion: 'external-drive-put_gd@0.1.1-alpha', credentials: credentials as any, logger });
            let caught: any;
            try { await client.authenticatedRequest.get('https://synthetic.invalid/core/v4/users', { retry: 0 }); }
            catch (error) { caught = error; }
            expect(caught?.response?.status).toBe(403);
            expect(caught?.data?.Code).toBe(2011);
        }
        // Post-refresh replay also preserves the caller's custom HTTPClient timeout.
        {
            let token = 'synthetic-expired';
            const credentials = { uid: 'synthetic-uid', get accessToken() { return token; }, refreshToken: 'synthetic-refresh',
                on: () => {}, signOut: async () => { token = ''; },
                setSessionInfo: async (value: { accessToken: string }) => { token = value.accessToken; } };
            globalThis.fetch = (async (input: RequestInfo | URL, init?: RequestInit) => {
                const request = input as Request;
                if (new URL(request.url).pathname.includes('/auth/v4/refresh'))
                    return Response.json({ UID: 'synthetic-uid', AccessToken: 'synthetic-new', RefreshToken: 'synthetic-new-refresh' }, { status: 200 });
                if (request.headers.get('Authorization') !== 'Bearer synthetic-new') return Response.json({}, { status: 401 });
                return await new Promise<Response>((resolve, reject) => {
                    const signal = request.signal ?? init?.signal;
                    const timer = setTimeout(() => resolve(Response.json({}, { status: 200 })), 250);
                    const abort = () => { clearTimeout(timer); reject(signal?.reason ?? new DOMException('Aborted', 'AbortError')); };
                    if (signal?.aborted) abort(); else signal?.addEventListener('abort', abort, { once: true });
                });
            }) as typeof fetch;
            const logger = { debug() {}, info() {}, warn() {}, error() {} };
            const client = new ApiClient({ baseUrl: 'https://synthetic.invalid', appVersion: 'external-drive-put_gd@0.1.1-alpha', credentials: credentials as any, logger });
            const http = new HTTPClient(client);
            let caught: any;
            try { await http.fetchJson({ url: 'https://synthetic.invalid/drive/v2/slow', method: 'GET', headers: new Headers(), timeoutMs: 40 }); }
            catch (error) { caught = error; }
            expect(caught?.name).toBe('TimeoutError');
        }
    } finally { globalThis.fetch = originalFetch; }
});


test('revoked refresh cleared by account foundation still reports reconnect guidance', async () => {
    for (const operation of [checkName, stat]) {
        const stub = context(); let loggedIn = true;
        stub.ctx.auth.isLoggedIn = () => loggedIn;
        (stub.ctx.sdk as any).getMyFilesRootFolder = async () => {
            loggedIn = false; // The real account refresh path clears rejected credentials.
            throw new ServerError('synthetic-private-provider-detail');
        };
        const result: JsonObject = await operation(stub.ctx, statRequest());
        expect(result.status).toBe(operation === stat ? 'unknown' : 'inconclusive');
        expect(result.error.code).toBe('authentication_required');
    }
    const stub = sharingContext(); let loggedIn = true;
    stub.ctx.auth.isLoggedIn = () => loggedIn;
    (stub.ctx.sdk as any).shareNode = async () => {
        loggedIn = false;
        throw new ServerError('synthetic-private-provider-detail');
    };
    const result = await share(stub.ctx, stub.request);
    expect(result.status).toBe('unknown'); expect(result.error.code).toBe('authentication_required');
    expect(result.receipt.directUrl).toBe('');
});

test('pinned SDK honors Retry-After before recovery and cancellation stops repeated 429 requests', async () => {
    const { DriveAPIService } = await import('@protontech/drive-sdk/internal/apiService/apiService');
    const logger = { debug() {}, info() {}, warn() {}, error() {} };
    const telemetry = { getLogger: () => logger, recordMetric() {} };
    const calls: number[] = [];
    const client = new DriveAPIService(telemetry as any, {} as any, {
        fetchJson: async () => {
            calls.push(Date.now());
            return calls.length < 3
                ? Response.json({ Code: 0 }, { status: 429, headers: { 'retry-after': '1' } })
                : Response.json({ Code: 1000 });
        },
    } as any, 'https://synthetic.invalid', 'en');
    const recovered = await client.get('drive/v2/synthetic') as { Code: number };
    expect(recovered.Code).toBe(1000);
    expect(calls.length).toBe(3);
    expect(calls[1] - calls[0]).toBeGreaterThanOrEqual(950);
    expect(calls[2] - calls[1]).toBeGreaterThanOrEqual(950);

    const cancellation = new AbortController(); let attempts = 0;
    const limited = new DriveAPIService(telemetry as any, {} as any, {
        fetchJson: async () => {
            ++attempts; cancellation.abort();
            return Response.json({ Code: 0 }, { status: 429, headers: { 'retry-after': '1' } });
        },
    } as any, 'https://synthetic.invalid', 'en');
    await expect(limited.get('drive/v2/synthetic', cancellation.signal)).rejects.toThrow('Request aborted');
    expect(attempts).toBe(1);
});

test('a refused keychain session write reports keychain_unavailable without provider detail (#252)', async () => {
    const refused = () => Promise.reject(new Error('Object does not exist at path "/org/freedesktop/secrets/collection/login"'));
    // The official credentials object saves once both the key password and the session exist, as Connect does.
    const credentials = new Credentials({ load: async () => null, remove: async () => {},
        save: () => saveToKeychain(refused) }, { debug() {}, info() {}, warn() {}, error() {} } as any);
    await credentials.setUserKeyPassword('synthetic-key-password');
    const error = await credentials.setSessionInfo({ uid: 'synthetic-uid', accessToken: 'synthetic', refreshToken: 'synthetic' }).catch(e => e);
    expect(error).toBeInstanceOf(ProtocolError);
    for (const fallback of ['operation_failed', 'operation_unknown']) {
        const result = serviceFailure(error, fallback);
        expect(result.code).toBe('keychain_unavailable');
        expect(JSON.stringify(result)).not.toContain('/org/freedesktop');
    }
    let saved = 0;
    await saveToKeychain(async () => { ++saved; });
    expect(saved).toBe(1);
});

test('a session shares only good My files and root share answers between its clients', async () => {
    const calls: string[] = [];
    let status = 200, myFiles: unknown = { Share: { ShareID: 'root-share' } }, hold: Promise<void> | undefined;
    const inner = {
        fetchBlob: async () => new Response('blob'),
        fetchJson: async (options: { url: string; method: string; signal?: AbortSignal }) => {
            const path = new URL(options.url).pathname; calls.push(options.method + ' ' + path + (options.signal ? ' signalled' : ''));
            const serial = calls.length;
            if (path.endsWith('/root-share')) await hold;
            const body = path.endsWith('/my-files') ? myFiles : { path, serial };
            return new Response(JSON.stringify(body), { status, headers: { 'x-synthetic': String(serial) } });
        },
    };
    const reads = new SharedAccountReads(inner as any);
    const signal = new AbortController().signal;
    const get = (path: string, method = 'GET') => reads.fetchJson({ url: 'https://synthetic.invalid/' + path, method, signal } as any);
    // Before My files names the root share, no share answer is kept: any of them may change.
    await get('drive/shares/root-share'); await get('drive/shares/root-share');
    expect(calls.length).toBe(2);
    // A refused or malformed My files answer is passed on and asked again.
    status = 500; expect((await get('drive/v2/shares/my-files')).status).toBe(500);
    status = 200; myFiles = { Share: {} }; expect(await (await get('drive/v2/shares/my-files')).json()).toEqual({ Share: {} });
    expect(calls.length).toBe(4);
    // A good one is kept, and the root share it names is read at once, free of the request's signal.
    myFiles = { Share: { ShareID: 'root-share' } };
    let release = () => {}; hold = new Promise(resolve => { release = resolve; });
    const first = await get('drive/v2/shares/my-files'), second = await get('drive/v2/shares/my-files');
    expect(calls.slice(4)).toEqual(['GET /drive/v2/shares/my-files signalled', 'GET /drive/shares/root-share']);
    expect(await second.json()).toEqual(await first.json()); expect(second.headers.get('x-synthetic')).toBe('5');
    // A client that asks while that read is under way waits for it instead of asking again.
    const waiting = get('drive/shares/root-share'); release();
    const root = await (await waiting).json();
    expect(root).toEqual({ path: '/drive/shares/root-share', serial: 6 });
    expect(await (await get('drive/shares/root-share')).json()).toEqual(root);
    expect(calls.length).toBe(6);
    // Another share, another method and every other read still reach the service each time.
    for (let i = 0; i < 2; i++) { await get('drive/shares/file-share'); await get('drive/shares/root-share', 'DELETE'); await get('drive/v2/volumes/v/links', 'POST'); }
    expect(calls.length).toBe(12);
});

function srpStub() {
    const calls: string[] = [];
    let salts = 0, failing = false;
    const inner = {
        generateKeySalt: () => { calls.push('salt'); return 'salt-' + ++salts; },
        computeKeyPassword: async (password: string, salt: string) => { calls.push('key ' + password + ' ' + salt); if (failing) throw new Error('synthetic'); return 'key(' + password + ',' + salt + ')'; },
        getSrpVerifier: async (password: string) => { calls.push('verifier ' + password); if (failing) throw new Error('synthetic'); return { modulusId: 'm', version: 4, salt: 's', verifier: 'v(' + password + ')' }; },
        getSrp: async () => { calls.push('srp'); return { expectedServerProof: '', clientProof: '', clientEphemeral: '' }; },
    };
    return { inner, calls, fail: (value: boolean) => { failing = value; } };
}
test('a prepared link answers the SDK for exactly the password and salt it hashed, once', async () => {
    const stub = srpStub();
    let now = 0;
    const link = new LinkAhead(stub.inner as any, () => now);
    link.prepare('drawn');
    expect(stub.calls).toEqual(['salt', 'key drawn salt-1', 'verifier drawn']);
    // Before the SDK takes the password, every call is the account code's own.
    expect(link.generateKeySalt()).toBe('salt-2');
    expect(await link.computeKeyPassword('drawn', 'salt-1')).toBe('key(drawn,salt-1)');
    expect(stub.calls.length).toBe(5);
    expect(link.take()).toBe('drawn');
    // The salt it was hashed with is given once, and the two answers are not computed again.
    expect(link.generateKeySalt()).toBe('salt-1'); expect(link.generateKeySalt()).toBe('salt-3');
    expect(await link.computeKeyPassword('drawn', 'salt-1')).toBe('key(drawn,salt-1)');
    expect((await link.getSrpVerifier('drawn')).verifier).toBe('v(drawn)');
    expect(stub.calls.length).toBe(6);
    // A password with the user's own added, or another salt, is hashed in line.
    expect(await link.computeKeyPassword('drawn-own', 'salt-1')).toBe('key(drawn-own,salt-1)');
    expect(await link.computeKeyPassword('drawn', 'salt-9')).toBe('key(drawn,salt-9)');
    expect((await link.getSrpVerifier('drawn-own')).verifier).toBe('v(drawn-own)');
    expect(stub.calls.length).toBe(9);
    // It is handed over once, and nothing of it is left after `drop`.
    expect(link.take()).toBeUndefined(); expect(link.prepared).toBe(false);
    link.prepare('second'); link.drop();
    expect(link.take()).toBeUndefined();
    expect((await link.getSrpVerifier('second')).verifier).toBe('v(second)');
});
test('a prepared link is not used once its modulus is old, and a failed preparation is made again in line', async () => {
    const stub = srpStub();
    let now = 0;
    const link = new LinkAhead(stub.inner as any, () => now);
    link.prepare('old'); now = LINK_AHEAD_MS + 1;
    expect(link.take()).toBeUndefined(); expect(link.prepared).toBe(false);
    stub.fail(true); link.prepare('failed'); await Promise.resolve();
    stub.fail(false); now += 1;
    expect(link.take()).toBe('failed');
    const salt = link.generateKeySalt();
    expect(await link.computeKeyPassword('failed', salt)).toBe('key(failed,' + salt + ')');
    expect((await link.getSrpVerifier('failed')).verifier).toBe('v(failed)');
});
test('the share session key is wrapped ahead for the prepared password only, and only that wrap is reused', async () => {
    const stub = srpStub();
    const link = new LinkAhead(stub.inner as any, () => 0);
    const wraps: string[] = [];
    const wrap = (key: any, password: string) => { wraps.push(key.id + ' ' + password); return Promise.resolve({ keyPacket: new Uint8Array([wraps.length]) }); };
    const inline = (key: any, password: string) => () => wrap(key, password);
    const share = { id: 'share-key' } as any, other = { id: 'other-key' } as any;
    // Nothing prepared: no key is remembered and nothing is wrapped ahead.
    link.sessionKeyMade(share); link.wrapAhead(wrap);
    expect(wraps).toEqual([]);
    link.prepare('drawn'); link.sessionKeyMade(other); link.sessionKeyMade(share); link.wrapAhead(wrap);
    await new Promise(resolve => setTimeout(resolve, 0));
    expect(wraps).toEqual(['share-key key(drawn,salt-1)']);
    // A key made after the wrap began does not replace the one being wrapped.
    link.sessionKeyMade(other); link.wrapAhead(wrap);
    // Before the SDK has taken the password the wrap is not handed out.
    expect((await link.wrapped(share, 'key(drawn,salt-1)', inline(share, 'key(drawn,salt-1)'))).keyPacket[0]).toBe(2);
    link.take();
    expect((await link.wrapped(share, 'key(drawn,salt-1)', inline(share, 'unused'))).keyPacket[0]).toBe(1);
    expect((await link.wrapped(other, 'key(drawn,salt-1)', inline(other, 'key(drawn,salt-1)'))).keyPacket[0]).toBe(3);
    expect((await link.wrapped(share, 'another', inline(share, 'another'))).keyPacket[0]).toBe(4);
    expect(wraps.length).toBe(4);
});
test('the OpenPGP module reports session keys and asks for the wrap made ahead', async () => {
    const stub = srpStub();
    const link = new LinkAhead(stub.inner as any, () => 0);
    const asked: string[] = [];
    const proxy = { generateSessionKey: async () => ({ data: new Uint8Array(32), algorithm: 'aes256' }),
        encryptSessionKey: async (options: { passwords?: string[] }) => { asked.push(options.passwords?.[0] ?? ''); return new Uint8Array([asked.length]); } };
    const pgp = new LinkOpenPGP(proxy as any, link);
    link.prepare('drawn');
    const key = await pgp.generateSessionKey([], { enableAeadWithEncryptionKeys: false });
    pgp.wrapAhead(); await new Promise(resolve => setTimeout(resolve, 0));
    expect(asked).toEqual(['key(drawn,salt-1)']);
    link.take();
    expect((await pgp.encryptSessionKeyWithPassword(key as any, 'key(drawn,salt-1)')).keyPacket[0]).toBe(1);
    expect((await pgp.encryptSessionKeyWithPassword(key as any, 'another')).keyPacket[0]).toBe(2);
    expect(asked).toEqual(['key(drawn,salt-1)', 'another']);
});
test('the pinned SDK draws a link password where the helper takes it over', async () => {
    const sharing = initSharingModule({ getLogger: () => ({}) } as any, {} as any, {} as any, {} as any, {} as any, {} as any, {} as any);
    const stub = srpStub();
    const link = new LinkAhead(stub.inner as any, () => 0);
    const draw = linkPasswordAhead({ sharing }, link);
    expect(draw).toBeDefined();
    const prepare = async () => { link.prepare(await draw!()); };
    const generator = (sharing.management as any).cryptoService;
    // Unprepared, the SDK's own generator answers: twelve characters of its alphabet.
    const plain = await generator.generatePublicLinkPassword();
    expect(plain).toMatch(/^[A-Za-z0-9]{12}$/); expect(link.prepared).toBe(false);
    await prepare();
    const drawn = stub.calls.find(call => call.startsWith('verifier '))!.slice('verifier '.length);
    expect(drawn).toMatch(/^[A-Za-z0-9]{12}$/); expect(drawn).not.toBe(plain);
    expect(await generator.generatePublicLinkPassword()).toBe(drawn);
    expect(await generator.generatePublicLinkPassword()).not.toBe(drawn);
    // An SDK without the generator there leaves links unprepared instead of failing.
    expect(linkPasswordAhead({ sharing: { management: {} } }, link)).toBeUndefined();
    expect(linkPasswordAhead({}, link)).toBeUndefined();
});
test('a link preparation ended before it began, or before its password was drawn, leaves nothing', async () => {
    const stub = srpStub();
    const link = new LinkAhead(stub.inner as any, () => 0);
    const pause = (ms: number) => new Promise(resolve => setTimeout(resolve, ms));
    let draws = 0, release: (password: string) => void = () => {};
    const draw = () => { ++draws; return new Promise<string>(resolve => { release = resolve; }); };
    const account = linkPreparation(link, 10);
    const preparation = { start: () => account.start(draw), unused: account.unused };
    // Ended before its start came due: no password is drawn.
    preparation.start(); preparation.unused();
    await pause(30);
    expect(draws).toBe(0); expect(link.prepared).toBe(false);
    // Ended while the password was being drawn: it is not hashed or kept.
    preparation.start(); await pause(30);
    expect(draws).toBe(1);
    preparation.unused(); release('late'); await pause(5);
    expect(link.prepared).toBe(false); expect(stub.calls).toEqual([]);
    // A start made after an earlier one supersedes it, and only its password is prepared.
    preparation.start(); await pause(30);
    const first = release;
    preparation.start(); await pause(30);
    first('superseded'); release('current'); await pause(5);
    expect(link.prepared).toBe(true); expect(link.take()).toBe('current');
    expect(stub.calls.filter(call => call.startsWith('verifier '))).toEqual(['verifier current']);
    // A draw that fails prepares nothing, and an SDK without the generator starts nothing.
    preparation.unused();
    account.start(() => Promise.reject(new Error('synthetic'))); await pause(30);
    expect(link.prepared).toBe(false);
    account.start(undefined); await pause(30);
    expect(link.prepared).toBe(false);
    // Another client's cleanup ends a preparation the first client started: there is one per account.
    const other = { unused: account.unused };
    preparation.start(); other.unused(); await pause(30);
    expect(draws).toBe(3); expect(link.prepared).toBe(false);
});
test('transfers and share creation are reported to their listeners, and nothing else is', async () => {
    const inner = { fetchBlob: async () => new Response('blob'), fetchJson: async () => new Response('{}') };
    const reads = new SharedAccountReads(inner as any);
    const seen: string[] = [];
    reads.onTransfer = host => { seen.push('transfer ' + host); };
    reads.onShareCreate = () => { seen.push('share'); };
    await reads.fetchBlob({ url: 'https://fra-storage.proton.me/storage/blocks', method: 'POST', body: new Blob() } as any);
    await reads.fetchBlob({ url: 'https://fra-storage.proton.me/storage/blocks/x', method: 'GET' } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files/small', method: 'POST', body: new FormData() } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files', method: 'POST', json: {} } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/volumes/v/shares', method: 'POST', json: {} } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/volumes/v/shares', method: 'GET' } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls', method: 'POST', json: {} } as any);
    expect(seen).toEqual(['transfer fra-storage.proton.me', 'transfer drive-api.proton.me', 'share']);
    // A listener that throws never fails the transfer it heard of.
    reads.onTransfer = () => { throw new Error('synthetic'); };
    expect(await (await reads.fetchBlob({ url: 'https://fra-storage.proton.me/storage/blocks', method: 'POST' } as any)).text()).toBe('blob');
});
test('only a Proton storage host is named as a transfer host or accepted as a hint', () => {
    expect(transferHost('fra-storage.proton.me')).toBe('fra-storage.proton.me');
    for (const value of ['drive-api.proton.me', 'proton.me', 'storage.proton.me.example.org', 'a.b.proton.me', 'FRA-storage.proton.me',
        'fra-storage.proton.me:8443', 'user@fra-storage.proton.me', 'fra-storage.proton.me/path', '', undefined, 7, null])
        expect(transferHost(value)).toBeUndefined();
});
async function uploadWith(fields: JsonObject, transfers: string[], bytes = 65536) {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-link-ahead-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(bytes, 112);
    await writeFile(path, data, { mode: 0o600 });
    const fetched: string[] = [], direct = globalThis.fetch;
    (globalThis as any).fetch = async (url: string) => { fetched.push(url); return new Response(''); };
    try {
        const stub = context();
        (stub.ctx.sdk as any).getFileUploader = async () => ({
            uploadFromStream: async (stream: ReadableStream) => {
                const reader = stream.getReader();
                while (!(await reader.read()).done) {}
                for (const host of transfers) stub.transfer(host);
                return { completion: async () => ({ nodeUid: 'file-node', nodeRevisionUid: 'file-revision' }) };
            },
        });
        const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent', ...fields,
            artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } });
        return { result, calls: stub.calls.map(call => call.method), fetched, watching: stub.watching() };
    } finally { (globalThis as any).fetch = direct; await rm(directory, { recursive: true, force: true }); }
}
test('an upload a link follows prepares that link once, when its bytes go out', async () => {
    const followed = await uploadWith({ linkFollows: true }, ['drive-api.proton.me', 'drive-api.proton.me']);
    expect(followed.result.status).toBe('uploaded');
    expect(followed.calls.filter(call => call === 'prepare-link').length).toBe(1);
    expect(followed.watching).toBe(false);
    // The single-request upload goes to the API host: no storage host is named.
    expect(followed.result.transferHost).toBeUndefined();
    const alone = await uploadWith({}, ['drive-api.proton.me']);
    expect(alone.calls).not.toContain('prepare-link');
    const stub = statRequest();
    const withPassword = await uploadWith({ linkFollows: true, destination: { ...stub.destination,
        settings: { ...stub.destination.settings, sharePasswordReference: 'putgd/share-password' } } }, ['drive-api.proton.me']);
    expect(withPassword.calls).not.toContain('prepare-link');
});
test('a block upload names its storage host, and opens a hinted one before its bytes are ready', async () => {
    const big = 200 * 1024;
    const first = await uploadWith({ linkFollows: true }, ['fra-storage.proton.me'], big);
    expect(first.result.transferHost).toBe('fra-storage.proton.me'); expect(first.fetched).toEqual([]);
    expect(first.calls.filter(call => call === 'prepare-link').length).toBe(1);
    const hinted = await uploadWith({ transferHostHint: 'fra-storage.proton.me' }, ['fra-storage.proton.me'], big);
    expect(hinted.fetched).toEqual(['https://fra-storage.proton.me/']);
    // A hint that is not a Proton storage host is ignored, and a small file opens nothing.
    expect((await uploadWith({ transferHostHint: 'storage.example.org' }, ['fra-storage.proton.me'], big)).fetched).toEqual([]);
    expect((await uploadWith({ transferHostHint: 'drive-api.proton.me' }, ['fra-storage.proton.me'], big)).fetched).toEqual([]);
    expect((await uploadWith({ transferHostHint: 'fra-storage.proton.me' }, ['drive-api.proton.me'])).fetched).toEqual([]);
    // A file of more than one block opens nothing: its blocks start together.
    expect((await uploadWith({ transferHostHint: 'fra-storage.proton.me' }, ['fra-storage.proton.me'], 4 * 1024 * 1024 + 1)).fetched).toEqual([]);
    expect((await uploadWith({ transferHostHint: 'fra-storage.proton.me' }, ['fra-storage.proton.me'], 4 * 1024 * 1024)).fetched).toEqual(['https://fra-storage.proton.me/']);
    // A host the service names that is not Proton's is not passed on.
    expect((await uploadWith({}, ['storage.example.org'], big)).result.transferHost).toBeUndefined();
});
test('a failed upload ends its link preparation', async () => {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-link-failed-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(32, 112);
    await writeFile(path, data, { mode: 0o600 });
    try {
        const stub = context();
        (stub.ctx.sdk as any).getFileUploader = async () => ({
            uploadFromStream: async () => { stub.transfer('drive-api.proton.me'); throw new ServerError('synthetic'); },
        });
        const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent', linkFollows: true,
            artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } });
        expect(result.status).toBe('unknown');
        const calls = stub.calls.map(call => call.method);
        expect(calls.indexOf('link-unused')).toBeGreaterThan(calls.indexOf('prepare-link'));
        expect(stub.watching()).toBe(false);
    } finally { await rm(directory, { recursive: true, force: true }); }
});
test('a link prepared ahead reads no modulus of its own, and its preparation ends with the request', async () => {
    const prepared = sharingContext(); prepared.prepared(true);
    expect((await share(prepared.ctx, prepared.request)).status).toBe('shared');
    const calls = prepared.calls.map(call => call.method === 'link-being-made' ? 'making ' + call.args[0] : call.method);
    expect(calls).not.toContain('modulus');
    expect(calls.indexOf('making true')).toBeLessThan(calls.indexOf('share'));
    expect(calls.slice(calls.indexOf('share')).filter(call => call === 'making false' || call === 'link-unused')).toEqual(['making false', 'link-unused']);
    // Unprepared, the modulus is still read beside the share's creation, and both reads of the file are made.
    const plain = sharingContext();
    expect((await share(plain.ctx, plain.request)).status).toBe('shared');
    expect(plain.calls.map(call => call.method)).toContain('modulus'); expect(plain.reads()).toBe(2);
    expect(prepared.reads()).toBe(2);
});
test('a token refresh keeps the user data load of the same session, and of no other', async () => {
    const listeners: (() => void)[] = [];
    let uid: string | undefined = 'session', loggedIn = true;
    const credentials = { on: (_: 'sessionInfoChanged', callback: () => void) => { listeners.push(callback); },
        isLoggedIn: () => loggedIn, get uid() { return uid; }, getUserKeyPassword: () => 'synthetic' };
    const attach = keepUserDataAcrossRefresh(credentials);
    let users = 0;
    const api = { users: () => { ++users; return new Promise(() => {}); }, addresses: async () => ({ Addresses: [] }) };
    // The pinned account code keeps its load in `userDataPromise` and forgets it on every session change.
    const addresses = new Addresses(api as any, credentials as any, {} as any, { debug: () => {}, error: () => {} } as any);
    attach(addresses);
    const changed = () => { for (const listener of listeners) listener(); };
    void addresses.getOwnPrimaryAddress().catch(() => {});
    await Promise.resolve();
    const loading = (addresses as any).userDataPromise;
    expect(loading).toBeInstanceOf(Promise); expect(users).toBe(1);
    changed();
    expect((addresses as any).userDataPromise).toBe(loading);
    void addresses.getOwnPrimaryAddress().catch(() => {}); await Promise.resolve();
    expect(users).toBe(1);
    // Another account's session, or a signed-out one, keeps nothing.
    uid = 'another'; changed();
    expect((addresses as any).userDataPromise).toBeUndefined();
    void addresses.getOwnPrimaryAddress().catch(() => {}); await Promise.resolve();
    expect(users).toBe(2);
    loggedIn = false; changed();
    expect((addresses as any).userDataPromise).toBeUndefined();
});

// A synthetic service: every connection has a number, and answers after its own delay.
type Seen = { connection: number; method: string; path: string; body: string; headers: http2.IncomingHttpHeaders };
const servers: http2.Http2Server[] = [];
afterEach(() => { for (const server of servers.splice(0)) server.close(); });
async function service(delay: (connection: number) => number, status: (seen: Seen) => number = () => 200) {
    const seen: Seen[] = [], sessions: http2.ServerHttp2Session[] = [];
    const server = http2.createServer();
    servers.push(server);
    server.on('session', session => { sessions.push(session); session.on('error', () => {}); });
    server.on('stream', (stream, headers) => {
        const connection = sessions.indexOf(stream.session as http2.ServerHttp2Session) + 1, path = String(headers[':path']);
        stream.on('error', () => {});
        // A stream that ends without an answer.
        if (path === '/lost') { stream.close(http2.constants.NGHTTP2_INTERNAL_ERROR); return; }
        let body = '';
        stream.on('data', chunk => { body += chunk; });
        stream.on('end', () => {
            const request = { connection, method: String(headers[':method']), path, body, headers };
            seen.push(request);
            setTimeout(() => {
                const out = stream as http2.ServerHttp2Stream;
                if (out.destroyed || out.closed) return;
                const code = status(request), answer = JSON.stringify({ connection, path });
                if (path === '/gzip') { out.respond({ ':status': code, 'content-encoding': 'gzip', 'x-connection': String(connection) }); out.end(zlib.gzipSync(answer)); return; }
                if (path === '/coded') { out.respond({ ':status': code, 'content-encoding': 'synthetic' }); out.end(answer); return; }
                out.respond({ ':status': code, 'content-type': 'application/json', 'x-connection': String(connection) });
                out.end(code === 204 ? undefined : answer);
            }, delay(connection));
        });
    });
    await new Promise<void>(resolve => server.listen(0, '127.0.0.1', resolve));
    const origin = `http://127.0.0.1:${(server.address() as AddressInfo).port}`;
    return { origin, seen, sessions, open: () => sessions.filter(session => !session.closed && !session.destroyed).length };
}
function directStub() {
    const calls: string[] = [];
    const direct = (async (input: Parameters<typeof fetch>[0], init?: Parameters<typeof fetch>[1]) => {
        const request = new Request(input as RequestInfo, init);
        calls.push(request.method + ' ' + new URL(request.url).pathname + (request.body ? ' ' + await request.text() : ''));
        return new Response('direct');
    }) as typeof fetch;
    return { direct, calls };
}
const settle = (ms = 60) => new Promise(resolve => setTimeout(resolve, ms));
const connectionOf = (response: Response) => Number(response.headers.get('x-connection'));

test('the first read is sent on every candidate, and the connection that answers first carries the rest', async () => {
    const backend = await service(connection => connection === 3 ? 5 : 80);
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(backend.origin, direct, { candidates: 4 });
    // Requests made while the choice is under way wait for it instead of opening connections of their own.
    const [first, beside] = await Promise.all([api(backend.origin + '/core/v4/addresses?Page=0', { headers: { 'x-pm-uid': 'synthetic' } }),
        api(backend.origin + '/core/v4/users')]);
    expect(first.status).toBe(200); expect(connectionOf(first)).toBe(3);
    expect(await first.json()).toEqual({ connection: 3, path: '/core/v4/addresses?Page=0' });
    expect(connectionOf(beside)).toBe(3);
    await settle();
    // The other candidates are closed. Only the read was ever sent more than once.
    expect(backend.open()).toBe(1); expect(backend.sessions.length).toBe(4);
    expect(backend.seen.filter(request => request.path.startsWith('/core/v4/addresses')).every(request => request.method === 'GET')).toBe(true);
    // Every later request, with its body and fields, is a stream on the kept connection.
    const posted = await api(backend.origin + '/drive/v2/volumes/v/links', { method: 'POST', body: JSON.stringify({ LinkIDs: ['a'] }),
        headers: { 'content-type': 'application/json', authorization: 'Bearer synthetic' } });
    expect(connectionOf(posted)).toBe(3);
    const sent = backend.seen.find(request => request.method === 'POST')!;
    expect(sent.body).toBe('{"LinkIDs":["a"]}'); expect(sent.headers.authorization).toBe('Bearer synthetic');
    expect(sent.headers['content-type']).toBe('application/json'); expect(sent.headers['accept-encoding']).toBe('gzip');
    const form = new FormData(); form.set('Metadata', new Blob(['{}'], { type: 'application/json' }), 'Metadata'); form.set('ContentBlock', new Blob([new Uint8Array(200000)]), 'ContentBlock');
    expect(connectionOf(await api(backend.origin + '/drive/v2/volumes/v/files/small', { method: 'POST', body: form }))).toBe(3);
    const multipart = backend.seen.at(-1)!;
    expect(String(multipart.headers['content-type'])).toStartWith('multipart/form-data; boundary='); expect(multipart.body.length).toBeGreaterThan(200000);
    // A compressed answer is read as the ordinary client reads it, and an empty one stays empty.
    const packed = await api(backend.origin + '/gzip');
    expect(await packed.json()).toEqual({ connection: 3, path: '/gzip' }); expect(packed.headers.get('content-encoding')).toBeNull();
    expect(backend.sessions.length).toBe(4); expect(calls).toEqual([]);
});
test('requests to other origins and a first request that is not a read go to the ordinary client', async () => {
    const backend = await service(() => 5);
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(backend.origin, direct, { candidates: 3 });
    expect(await (await api('https://fra-storage.proton.me/storage/blocks', { method: 'POST', body: 'block' })).text()).toBe('direct');
    // It is handed on as it came: the very request object, never read or copied here.
    const handed: unknown[] = [];
    const passing = fastestConnectionFetch(backend.origin, (async (input: unknown, init?: unknown) => { handed.push(input, init); return new Response('direct'); }) as typeof fetch);
    const block = new Request('https://zrh-storage.proton.me/storage/blocks', { method: 'POST', body: new Uint8Array(1024) }), options = { keepalive: true };
    await passing(block, options);
    expect(handed[0]).toBe(block); expect(handed[1]).toBe(options); expect(block.bodyUsed).toBe(false);
    // A request that changes something is never sent more than once: it chooses nothing.
    expect(await (await api(backend.origin + '/auth/v4/refresh', { method: 'POST', body: '{}' })).text()).toBe('direct');
    expect(backend.sessions.length).toBe(0);
    expect(calls).toEqual(['POST /storage/blocks block', 'POST /auth/v4/refresh {}']);
    expect(connectionOf(await api(backend.origin + '/core/v4/users'))).toBeGreaterThan(0);
    expect(connectionOf(await api(backend.origin + '/auth/v4/refresh', { method: 'POST', body: '{}' }))).toBeGreaterThan(0);
    expect(calls.length).toBe(2);
});
test('an expired token still chooses a connection, and later answers are returned as the service gave them', async () => {
    const backend = await service(connection => connection === 1 ? 5 : 80, seen => seen.path === '/expired' ? 401 : seen.path === '/empty' ? 204 : seen.path === '/missing' ? 404 : 200);
    const api = fastestConnectionFetch(backend.origin, directStub().direct, { candidates: 2 });
    const refused = await api(backend.origin + '/expired');
    expect(refused.status).toBe(401); expect(refused.ok).toBe(false);
    const empty = await api(backend.origin + '/empty');
    expect(empty.status).toBe(204); expect(await empty.text()).toBe('');
    expect(connectionOf(empty)).toBe(connectionOf(refused));
    expect((await api(backend.origin + '/missing')).status).toBe(404);
});
test('the ordinary client takes over for good when no candidate connects, answers in time or answers as the API does', async () => {
    const { direct, calls } = directStub();
    // Nothing listens there.
    const refused = fastestConnectionFetch('http://127.0.0.1:9', direct, { candidates: 3 });
    expect(await (await refused('http://127.0.0.1:9/core/v4/users')).text()).toBe('direct');
    expect(await (await refused('http://127.0.0.1:9/core/v4/users')).text()).toBe('direct');
    const slow = await service(() => 400);
    const late = fastestConnectionFetch(slow.origin, direct, { candidates: 2, chooseWithinMs: 50 });
    expect(await (await late(slow.origin + '/core/v4/users')).text()).toBe('direct');
    await settle();
    expect(slow.open()).toBe(0);
    expect(await (await late(slow.origin + '/core/v4/users')).text()).toBe('direct');
    // An answer that is neither a success nor an expired token chooses nothing: the service
    // may not want these connections, and the ordinary client is asked the same read.
    const changed = await service(() => 5, () => 503);
    const unwelcome = fastestConnectionFetch(changed.origin, direct, { candidates: 2 });
    expect(await (await unwelcome(changed.origin + '/core/v4/users')).text()).toBe('direct');
    expect(await (await unwelcome(changed.origin + '/drive/v2/volumes/v/links', { method: 'POST', body: '{}' })).text()).toBe('direct');
    await settle();
    expect(changed.open()).toBe(0); expect(calls.length).toBe(6);
    // So does an answer in a coding the helper cannot read.
    const coded = await service(() => 5);
    const unreadable = fastestConnectionFetch(coded.origin, direct, { candidates: 2 });
    expect(await (await unreadable(coded.origin + '/coded')).text()).toBe('direct');
});
test('a failed request retires the kept connection, and is sent again only when that is safe', async () => {
    const { direct, calls } = directStub();
    const start = async () => {
        const backend = await service(() => 5);
        const api = fastestConnectionFetch(backend.origin, direct, { candidates: 2 });
        expect(connectionOf(await api(backend.origin + '/core/v4/users'))).toBeGreaterThan(0);
        return { backend, api };
    };
    // A read that fails is asked of the ordinary client, as is everything after it.
    let { backend, api } = await start();
    expect(await (await api(backend.origin + '/lost')).text()).toBe('direct');
    expect(await (await api(backend.origin + '/core/v4/users')).text()).toBe('direct');
    expect(calls).toEqual(['GET /lost', 'GET /core/v4/users']);
    // A change lost after it was sent may have happened: it fails as a lost connection does, and is not repeated.
    ({ backend, api } = await start());
    const before = calls.length;
    let failure: unknown;
    try { await api(backend.origin + '/lost', { method: 'POST', body: '{}' }); } catch (error) { failure = error; }
    expect(failure).toBeInstanceOf(TypeError); expect((failure as Error).message).toBe('fetch failed');
    expect(calls.length).toBe(before);
    expect(await (await api(backend.origin + '/core/v4/users')).text()).toBe('direct');
    // A connection the service closed carries nothing more.
    ({ backend, api } = await start());
    await settle();
    for (const session of backend.sessions) session.destroy();
    await settle();
    expect(await (await api(backend.origin + '/drive/v2/volumes/v/links', { method: 'POST', body: '{}' })).text()).toBe('direct');
});
test('a first connection that is not on a fast backend is replaced by one that is', async () => {
    // The first round's two connections answer slowly; the second round's fourth connection is fast.
    const backend = await service(connection => connection === 4 ? 5 : SLOW_ANSWER_MS + 80);
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(backend.origin, direct, { candidates: 2 });
    const first = await api(backend.origin + '/core/v4/users');
    expect([1, 2]).toContain(connectionOf(first));
    // Requests go on with the first connection while a better one is looked for.
    expect(connectionOf(await api(backend.origin + '/drive/v2/shares/my-files'))).toBe(connectionOf(first));
    await settle(SLOW_ANSWER_MS + 250);
    expect(connectionOf(await api(backend.origin + '/drive/v2/shares/my-files'))).toBe(4);
    await settle();
    expect(backend.open()).toBe(1); expect(backend.sessions.length).toBe(4); expect(calls).toEqual([]);
    // When the second round finds nothing faster, the first connection stays.
    const even = await service(() => SLOW_ANSWER_MS + 80);
    const same = fastestConnectionFetch(even.origin, direct, { candidates: 2 });
    const kept = connectionOf(await same(even.origin + '/core/v4/users'));
    await settle(2 * SLOW_ANSWER_MS + 350);
    expect(connectionOf(await same(even.origin + '/core/v4/users'))).toBe(kept);
    expect(even.open()).toBe(1); expect(even.sessions.length).toBe(4);
    // A fast first connection looks no further.
    const quick = await service(() => 5);
    const fine = fastestConnectionFetch(quick.origin, direct, { candidates: 2 });
    await fine(quick.origin + '/core/v4/users'); await settle(150);
    expect(quick.sessions.length).toBe(2);
});
test('a cancelled request ends its stream and rejects as the ordinary client would', async () => {
    const slow = await service(() => 300);
    const waiting = fastestConnectionFetch(slow.origin, directStub().direct, { candidates: 1 });
    await waiting(slow.origin + '/core/v4/users');
    const controller = new AbortController();
    const pending = waiting(slow.origin + '/drive/v2/volumes/v/links', { method: 'POST', body: '{}', signal: controller.signal });
    setTimeout(() => controller.abort(), 30);
    let failure: unknown;
    try { await pending; } catch (error) { failure = error; }
    expect((failure as Error)?.name).toBe('AbortError');
    // The connection outlives the cancelled request.
    expect((await waiting(slow.origin + '/core/v4/users')).status).toBe(200);
    const already = new AbortController(); already.abort();
    let refused: unknown;
    try { await waiting(slow.origin + '/core/v4/users', { signal: already.signal }); } catch (error) { refused = error; }
    expect((refused as Error)?.name).toBe('AbortError');
});
test('a read cancelled while the choice is under way keeps no connection', async () => {
    const backend = await service(() => 200);
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(backend.origin, direct, { candidates: 3 });
    const controller = new AbortController();
    const pending = api(backend.origin + '/core/v4/users', { signal: controller.signal });
    setTimeout(() => controller.abort(), 40);
    let failure: unknown;
    try { await pending; } catch (error) { failure = error; }
    expect((failure as Error)?.name).toBe('AbortError');
    await settle();
    expect(backend.open()).toBe(0);
    expect(await (await api(backend.origin + '/core/v4/users')).text()).toBe('direct');
    expect(calls.length).toBe(1);
});

// A connection whose streams end as the test says, to exercise what a real service rarely does.
// `connects` false: a connection that never completes its handshake, its streams never answered.
function scriptedConnection(end: (stream: any, session: any) => void, connects = true) {
    const listeners = (target: any) => { const map = new Map<string, ((...args: any[]) => void)[]>();
        target.on = target.once = (name: string, run: (...args: any[]) => void) => { map.set(name, [...(map.get(name) ?? []), run]); return target; };
        target.emit = (name: string, ...args: any[]) => { for (const run of map.get(name) ?? []) run(...args); }; return target; };
    let streams = 0;
    const session: any = listeners({ closed: false, destroyed: false, destroy() { session.destroyed = true; }, close() { session.closed = true; },
        ping(done: (error: Error | null, ms: number) => void) { done(null, 0); },
        request(headers: Record<string, string>) {
            const stream: any = listeners({ id: 2 * streams++ + 1, rstCode: 0, path: headers[':path'], method: headers[':method'], headers,
                cancelled: false, close() { stream.cancelled = true; }, end() { queueMicrotask(() => end(stream, session)); } });
            if (!headers[':method'] || headers[':method'] === 'GET') queueMicrotask(() => end(stream, session));
            return stream;
        } });
    if (connects) queueMicrotask(() => session.emit('connect'));
    return session;
}
const answered = (stream: any) => { stream.emit('response', { ':status': 200 }); stream.emit('data', Buffer.from('{}')); stream.emit('end'); stream.emit('close'); };
test('a change the service says it never acted on is sent again on the ordinary client', async () => {
    for (const refusal of ['refused', 'http/1.1 required', 'shut down before it']) {
        const { direct, calls } = directStub();
        const api = fastestConnectionFetch('http://synthetic.invalid', direct, { candidates: 1, connect: () => scriptedConnection((stream, session) => {
            if (stream.path !== '/change') { answered(stream); return; }
            if (refusal === 'refused') stream.rstCode = http2.constants.NGHTTP2_REFUSED_STREAM;
            else if (refusal === 'http/1.1 required') stream.rstCode = http2.constants.NGHTTP2_HTTP_1_1_REQUIRED;
            else session.emit('goaway', 0, stream.id - 2);
            stream.emit('end'); stream.emit('close');
        }) });
        expect((await api('http://synthetic.invalid/core/v4/users')).status).toBe(200);
        expect(await (await api('http://synthetic.invalid/change', { method: 'POST', body: '{"Name":"x"}' })).text()).toBe('direct');
        expect(calls).toEqual(['POST /change {"Name":"x"}']);
        // The connection is retired with it.
        expect(await (await api('http://synthetic.invalid/core/v4/users')).text()).toBe('direct');
    }
    // A stream the service had already counted when it shut down may have been acted on: not repeated.
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch('http://synthetic.invalid', direct, { candidates: 1, connect: () => scriptedConnection((stream, session) => {
        if (stream.path !== '/change') { answered(stream); return; }
        session.emit('goaway', 0, stream.id); stream.emit('end'); stream.emit('close');
    }) });
    await api('http://synthetic.invalid/core/v4/users');
    let failure: unknown;
    try { await api('http://synthetic.invalid/change', { method: 'POST', body: '{}' }); } catch (error) { failure = error; }
    expect(failure).toBeInstanceOf(TypeError); expect(calls).toEqual([]);
});

test('a connection is not replaced once the caller is about to change something', async () => {
    // As above, only the second round's fourth connection is fast; the caller settles before it is found.
    const backend = await service(connection => connection === 4 ? 5 : SLOW_ANSWER_MS + 80);
    const api = fastestConnectionFetch(backend.origin, directStub().direct, { candidates: 2 });
    const first = connectionOf(await api(backend.origin + '/core/v4/users'));
    api.settle();
    await settle(SLOW_ANSWER_MS + 300);
    expect(connectionOf(await api(backend.origin + '/drive/v2/volumes/v/files', { method: 'POST', body: '{}' }))).toBe(first);
    await settle();
    expect(backend.open()).toBe(1);
    // Settled before the first connection's ping came back: no second round is begun at all.
    const untouched = await service(() => SLOW_ANSWER_MS + 80);
    const early = fastestConnectionFetch(untouched.origin, directStub().direct, { candidates: 2 });
    const answered = early(untouched.origin + '/core/v4/users'); early.settle();
    await answered; await settle(SLOW_ANSWER_MS + 250);
    expect(untouched.sessions.length).toBe(2);
});
// Scripted connections, numbered as they are opened, that answer each stream after the delay
// `answer` gives it, with its status, or lose it.
function timedConnections(answer: (connection: number, stream: any) => { ms: number; status?: number; lost?: boolean; body?: unknown }) {
    const seen: { connection: number; method: string; path: string; at: number; stream: any }[] = [];
    let opened = 0;
    const started = performance.now();
    const connect = () => {
        const connection = ++opened;
        return scriptedConnection((stream, session) => {
            seen.push({ connection, method: stream.method, path: stream.path, at: performance.now() - started, stream });
            const { ms, status = 200, lost, body } = answer(connection, stream);
            setTimeout(() => {
                // A connection destroyed meanwhile ends its streams unanswered; one closed gracefully still answers them.
                if (lost || session.destroyed) { stream.emit('close'); return; }
                stream.emit('response', { ':status': status, 'x-connection': String(connection), 'content-type': 'application/json' });
                stream.emit('data', Buffer.from(JSON.stringify(body ?? { connection, path: stream.path })));
                stream.emit('end'); stream.emit('close');
            }, ms);
        });
    };
    return { connect, seen, sent: (path: string) => seen.filter(request => request.path === path), opened: () => opened };
}
const SYNTHETIC = 'http://synthetic.invalid';
test('reads that arrive while the first choice is open join it and get the winner\'s answers; a change waits for it', async () => {
    const service = timedConnections(connection => ({ ms: connection === 2 ? 40 : 150 }));
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 3, connect: service.connect });
    const first = api(SYNTHETIC + '/core/v4/addresses');
    const users = api(SYNTHETIC + '/core/v4/users'), myFiles = api(SYNTHETIC + '/drive/v2/shares/my-files');
    const posted = api(SYNTHETIC + '/drive/v2/volumes/v/links', { method: 'POST', body: '{"LinkIDs":["a"]}' });
    const answers = await Promise.all([first, users, myFiles, posted]);
    expect(answers.map(connectionOf)).toEqual([2, 2, 2, 2]);
    expect(await answers[1].json()).toEqual({ connection: 2, path: '/core/v4/users' });
    expect(await answers[2].json()).toEqual({ connection: 2, path: '/drive/v2/shares/my-files' });
    // Each read was sent on every candidate beside the first, not after the choice.
    for (const path of ['/core/v4/users', '/drive/v2/shares/my-files']) {
        const sent = service.sent(path);
        expect(sent.map(request => request.connection).sort()).toEqual([1, 2, 3]);
        expect(sent.every(request => request.method === 'GET' && request.at < 30)).toBe(true);
    }
    // The change was sent once, on the winner, after the choice.
    const change = service.sent('/drive/v2/volumes/v/links');
    expect(change.map(request => [request.connection, request.method])).toEqual([[2, 'POST']]);
    expect(change[0].at).toBeGreaterThanOrEqual(35);
    // Every stream on the losing connections, the joined ones included, ended with them.
    expect(service.seen.filter(request => request.connection !== 2).every(request => request.stream.cancelled)).toBe(true);
    // A read made after the choice is sent once, on the kept connection.
    expect(connectionOf(await api(SYNTHETIC + '/core/v4/users'))).toBe(2);
    expect(service.sent('/core/v4/users').length).toBe(4);
    expect(service.opened()).toBe(3); expect(calls).toEqual([]);
});
test('reads that joined a choice nobody won go to the ordinary client, once each', async () => {
    const service = timedConnections(() => ({ ms: 10, status: 503 }));
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, connect: service.connect });
    const paths = ['/core/v4/addresses', '/core/v4/users', '/drive/v2/shares/my-files'];
    const answers = await Promise.all(paths.map(path => api(SYNTHETIC + path)));
    for (const answer of answers) expect(await answer.text()).toBe('direct');
    expect(calls.sort()).toEqual(paths.map(path => 'GET ' + path).sort());
    expect(service.sent('/core/v4/users').length).toBe(2);
});
test('a joined read whose stream on the winner fails is sent again on the ordinary client', async () => {
    const service = timedConnections((connection, stream) => ({ ms: connection === 1 ? 10 : 80, lost: connection === 1 && stream.path === '/core/v4/users' }));
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, connect: service.connect });
    const [first, users, myFiles] = await Promise.all(['/core/v4/addresses', '/core/v4/users', '/drive/v2/shares/my-files'].map(path => api(SYNTHETIC + path)));
    expect(connectionOf(first)).toBe(1); expect(connectionOf(myFiles)).toBe(1);
    expect(await users.text()).toBe('direct');
    expect(service.sent('/core/v4/users').length).toBe(2);
    expect(calls).toEqual(['GET /core/v4/users']);
    // The failure retired the connection, as any failure on it does.
    expect(await (await api(SYNTHETIC + '/drive/v2/volumes/v/links', { method: 'POST', body: '{}' })).text()).toBe('direct');
});
test('a joined read cancelled before the choice ends at once, its streams with it', async () => {
    const service = timedConnections(connection => ({ ms: connection === 1 ? 100 : 160 }));
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, connect: service.connect });
    const first = api(SYNTHETIC + '/core/v4/addresses');
    const controller = new AbortController();
    const users = api(SYNTHETIC + '/core/v4/users', { signal: controller.signal });
    const myFiles = api(SYNTHETIC + '/drive/v2/shares/my-files');
    const started = performance.now();
    setTimeout(() => controller.abort(), 10);
    let failure: unknown;
    try { await users; } catch (error) { failure = error; }
    expect((failure as Error)?.name).toBe('AbortError');
    expect(performance.now() - started).toBeLessThan(60);
    const sent = service.sent('/core/v4/users');
    expect(sent.length).toBe(2); expect(sent.every(request => request.stream.cancelled)).toBe(true);
    // The others are not touched by it.
    expect(connectionOf(await first)).toBe(1); expect(connectionOf(await myFiles)).toBe(1);
    expect(calls).toEqual([]);
});
test('a joined read the winner answers 421, 426 or 505 retires that connection and is sent once on the ordinary client', async () => {
    for (const refusal of [421, 426, 505]) {
        const service = timedConnections((connection, stream) => ({ ms: connection === 1 ? (stream.path === '/core/v4/users' ? 20 : 10) : 80,
            status: connection === 1 && stream.path === '/core/v4/users' ? refusal : 200 }));
        const { direct, calls } = directStub();
        const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, connect: service.connect });
        const [first, users, myFiles] = await Promise.all(['/core/v4/addresses', '/core/v4/users', '/drive/v2/shares/my-files'].map(path => api(SYNTHETIC + path)));
        expect(connectionOf(first)).toBe(1); expect(connectionOf(myFiles)).toBe(1);
        expect(users.status).toBe(200); expect(await users.text()).toBe('direct');
        // Sent beside the first read on both candidates, then once more, on the ordinary client, and nowhere else.
        expect(service.sent('/core/v4/users').map(request => request.connection).sort()).toEqual([1, 2]);
        expect(calls).toEqual(['GET /core/v4/users']);
        // The refusal retired the connection: what follows goes to the ordinary client.
        expect(await (await api(SYNTHETIC + '/drive/v2/volumes/v/links', { method: 'POST', body: '{}' })).text()).toBe('direct');
        expect(service.sent('/drive/v2/volumes/v/links')).toEqual([]);
        expect(service.opened()).toBe(2);
    }
});
test('a joined read cancelled after the choice, before its own answer, rejects with the abort and is not sent again', async () => {
    const service = timedConnections((connection, stream) => ({ ms: connection === 1 ? (stream.path === '/core/v4/users' ? 300 : 10) : 400 }));
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, connect: service.connect });
    const controller = new AbortController();
    const first = api(SYNTHETIC + '/core/v4/addresses');
    const users = api(SYNTHETIC + '/core/v4/users', { signal: controller.signal });
    // The choice is made at once; the joined read's own answer is still far off.
    expect(connectionOf(await first)).toBe(1);
    const reason = new DOMException('synthetic cancel', 'AbortError');
    const cancelledAt = performance.now();
    controller.abort(reason);
    let failure: unknown;
    try { await users; } catch (error) { failure = error; }
    expect(failure).toBe(reason);
    expect(performance.now() - cancelledAt).toBeLessThan(50);
    // Its stream on the winner was ended, nothing was sent again, and the kept connection carries on.
    const sent = service.sent('/core/v4/users');
    expect(sent.map(request => request.connection).sort()).toEqual([1, 2]);
    expect(sent.every(request => request.stream.cancelled)).toBe(true);
    await settle(350);
    expect(service.sent('/core/v4/users').length).toBe(2); expect(calls).toEqual([]);
    expect(connectionOf(await api(SYNTHETIC + '/drive/v2/shares/my-files'))).toBe(1);
});
test('when no candidate connects before the choice times out, the first and joined reads each go to the ordinary client once', async () => {
    const streams: any[] = [];
    let opened = 0;
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, chooseWithinMs: 80,
        connect: () => { ++opened; return scriptedConnection(stream => { streams.push(stream); }, false); } });
    const started = performance.now();
    const paths = ['/core/v4/addresses', '/core/v4/users', '/drive/v2/shares/my-files'];
    const answers = await Promise.all(paths.map(path => api(SYNTHETIC + path)));
    const took = performance.now() - started;
    for (const answer of answers) expect(await answer.text()).toBe('direct');
    // The timer decided, and nobody waited past it.
    expect(took).toBeGreaterThanOrEqual(75); expect(took).toBeLessThan(400);
    expect(calls.sort()).toEqual(paths.map(path => 'GET ' + path).sort());
    // Every read was sent on both silent candidates, and every one of those streams was ended.
    expect(streams.map(stream => stream.path).sort()).toEqual([...paths, ...paths].sort());
    expect(streams.every(stream => stream.cancelled)).toBe(true);
    // The ordinary client carries the origin from now on; no new choice is begun.
    expect(await (await api(SYNTHETIC + '/core/v4/users')).text()).toBe('direct');
    expect(opened).toBe(2); expect(calls.length).toBe(4);
});
test('a joined read still unanswered on the first winner when a faster connection replaces it is answered on the stream it was sent on', async () => {
    // Connection 1 wins the first round slowly; the second round's connection 3 is fast. The
    // joined read's answer on connection 1 arrives long after connection 3 has taken over.
    const service = timedConnections((connection, stream) => ({
        ms: connection === 1 ? (stream.path === '/core/v4/users' ? 450 : SLOW_ANSWER_MS + 60) : connection === 2 ? 2000 : connection === 3 ? 5 : 40 }));
    const { direct, calls } = directStub();
    const api = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, connect: service.connect });
    const first = api(SYNTHETIC + '/core/v4/addresses'), users = api(SYNTHETIC + '/core/v4/users');
    expect(connectionOf(await first)).toBe(1);
    await settle(80);
    // Replaced: a new read goes to connection 3 while the joined read is still out on connection 1.
    expect(connectionOf(await api(SYNTHETIC + '/drive/v2/shares/my-files'))).toBe(3);
    expect(service.opened()).toBe(4);
    const answer = await users;
    expect(connectionOf(answer)).toBe(1);
    expect(await answer.json()).toEqual({ connection: 1, path: '/core/v4/users' });
    // Sent only as it joined the first round, on its two candidates, never again.
    expect(service.sent('/core/v4/users').map(request => request.connection).sort()).toEqual([1, 2]);
    expect(service.sent('/core/v4/users').find(request => request.connection === 1)!.stream.cancelled).toBe(false);
    expect(calls).toEqual([]);
    expect(connectionOf(await api(SYNTHETIC + '/core/v4/users'))).toBe(3);
});
test('a first answer of 401 with two joined reads refreshes the session once, and each read is answered after it', async () => {
    let refreshes = 0;
    const service = timedConnections((connection, stream) => {
        if (stream.path === '/auth/v4/refresh') {
            ++refreshes;
            return { ms: 5, body: { Code: 1000, UID: 'synthetic-uid', AccessToken: 'synthetic-new', RefreshToken: 'synthetic-new-refresh' } };
        }
        return { ms: connection === 1 ? 10 : 60, status: stream.headers.authorization === 'Bearer synthetic-new' ? 200 : 401 };
    });
    const { direct, calls } = directStub();
    const originalFetch = globalThis.fetch;
    globalThis.fetch = fastestConnectionFetch(SYNTHETIC, direct, { candidates: 2, connect: service.connect });
    try {
        let saved = 0, removed = 0;
        const logger = { debug() {}, info() {}, warn() {}, error() {} };
        // The pinned account code: its credentials and its API client with the refresh hook.
        const credentials = new Credentials({ remove: async () => { ++removed; }, save: async () => { ++saved; },
            load: async () => ({ userKeyPassword: 'synthetic-key', session: { uid: 'synthetic-uid', accessToken: 'synthetic-expired', refreshToken: 'synthetic-refresh' } }) } as any, logger as any);
        await credentials.load();
        const client = new ApiClient({ baseUrl: SYNTHETIC, appVersion: 'external-drive-put_gd@0.1.1-alpha', credentials, logger });
        const answers = await Promise.all(['/core/v4/addresses', '/core/v4/users', '/drive/v2/shares/my-files']
            .map(path => client.authenticatedRequest.get(SYNTHETIC + path, { retry: 0, throwHttpErrors: false })));
        expect(answers.map(answer => answer.status)).toEqual([200, 200, 200]);
        expect(refreshes).toBe(1); expect(saved).toBe(1); expect(removed).toBe(0);
        expect(credentials.accessToken).toBe('synthetic-new'); expect(credentials.isLoggedIn()).toBe(true);
        // Both joined reads were refused on every candidate with the old token, then read once with the new one.
        for (const path of ['/core/v4/users', '/drive/v2/shares/my-files']) {
            const sent = service.sent(path);
            expect(sent.filter(request => request.stream.headers.authorization === 'Bearer synthetic-expired').length).toBe(2);
            expect(sent.filter(request => request.stream.headers.authorization === 'Bearer synthetic-new').map(request => request.connection)).toEqual([1]);
        }
        expect(calls).toEqual([]);
    } finally { globalThis.fetch = originalFetch; }
});
test('a file this process just uploaded is read again until the service shows it, and another revision is believed at once', async () => {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-reread-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(32, 112);
    await writeFile(path, data, { mode: 0o600 });
    const sha256 = createHash('sha256').update(data).digest('hex');
    // The service's early answers for a file it has just created (#1399): not returned at all, returned
    // without its active revision, or with its revision and none of that revision's metadata. And
    // a read that shows another revision of the file, which is a real change.
    type Shape = 'missing' | 'no-revision' | 'no-metadata' | 'other-revision';
    const prepared = (earlyReads: number, shape: Shape) => {
        const stub = sharingContext();
        const whole = (stub.ctx.sdk as any).getNode;
        let fileReads = 0;
        (stub.ctx.sdk as any).getNode = async (uid: string) => {
            const node = await whole(uid);
            if (uid === 'folder') return node;
            if (++fileReads <= earlyReads) {
                if (shape === 'missing') throw new Error('Synthetic node the batch does not return');
                if (shape === 'no-revision') return { ...node, activeRevision: undefined };
                const bare = { uid: node.activeRevision.uid, state: node.activeRevision.state, contentAuthor: node.activeRevision.contentAuthor };
                return { ...node, activeRevision: shape === 'no-metadata' ? bare : { ...bare, uid: 'someone-elses-revision' } };
            }
            return { ...node, activeRevision: { ...node.activeRevision, claimedSize: data.length,
                claimedAdditionalMetadata: { putgd: { publicationId: 'publication', sha256 } } } };
        };
        // A complete listing of the folder, without the file.
        (stub.ctx.sdk as any).iterateFolderChildrenNodeUids = async function* () {};
        (stub.ctx.sdk as any).getFileUploader = async () => ({ uploadFromStream: async (stream: ReadableStream) => {
            const reader = stream.getReader(); while (!(await reader.read()).done) {}
            return { completion: async () => ({ nodeUid: 'file-node', nodeRevisionUid: 'file-revision' }) };
        } });
        const request = { ...stub.request, receipt: { ...stub.request.receipt, objectReference: { ...stub.request.receipt.objectReference, sha256 } } };
        const uploaded = (publicationId = 'publication') => upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent', publicationId,
            artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256 } });
        return { stub, request, uploaded, fileReads: () => fileReads };
    };
    const pauses = [...REREAD_PAUSES_MS];
    REREAD_PAUSES_MS.fill(1);
    try {
        // Just uploaded here: each early answer is read again, the link is made, and the read after it is whole too.
        for (const shape of ['missing', 'no-revision', 'no-metadata'] as const) {
            const run = prepared(2, shape);
            expect((await run.uploaded()).status).toBe('uploaded');
            const shared = await share(run.stub.ctx, run.request);
            expect(shared.status).toBe('shared'); expect(shared.receipt.directUrl).toContain('#capability');
            expect(run.fileReads()).toBe(4); expect(run.stub.mutations()).toBe(1);
            // The upload and the link each settled the connection before changing anything.
            expect(run.stub.settledBeforeChange()).toBe(2);
        }
        // Another revision of the file is a change, believed at once: no link, nothing changed.
        let run = prepared(1, 'other-revision');
        expect((await run.uploaded()).status).toBe('uploaded');
        let result = await share(run.stub.ctx, run.request);
        expect(result.status).toBe('changed'); expect(result.linkAvailable).toBe(false); expect(result.receipt.directUrl).toBe('');
        expect(run.fileReads()).toBe(1); expect(run.stub.mutations()).toBe(0);
        // A file that stays unread gets no link, and is unknown rather than changed: six reads, no change.
        run = prepared(99, 'no-metadata');
        expect((await run.uploaded()).status).toBe('uploaded');
        result = await share(run.stub.ctx, run.request);
        expect(result.status).toBe('unknown'); expect(result.linkAvailable).toBe(false); expect(result.receipt.directUrl).toBe('');
        expect(run.fileReads()).toBe(1 + REREAD_PAUSES_MS.length); expect(run.stub.mutations()).toBe(0);
        // The last file this process uploaded was another: the first read stands, as for any older file.
        run = prepared(1, 'no-metadata');
        expect((await run.uploaded('an-earlier-publication')).status).toBe('uploaded');
        expect((await share(run.stub.ctx, run.request)).status).toBe('changed');
        expect(run.fileReads()).toBe(1); expect(run.stub.mutations()).toBe(0);
        // Another file's link is read once.
        run = prepared(1, 'missing');
        expect((await run.uploaded()).status).toBe('uploaded');
        const other = { ...run.request, receipt: { ...run.request.receipt, publicationId: 'another-publication' } };
        expect((await share(run.stub.ctx, other)).status).not.toBe('shared');
        expect(run.fileReads()).toBe(1);
    } finally { REREAD_PAUSES_MS.splice(0, REREAD_PAUSES_MS.length, ...pauses); await rm(directory, { recursive: true, force: true }); }
});
// A file this process has just uploaded and the share that makes its link. `answers` says what
// each read of the file finds from the moment the link's request is made (the read before the
// link always finds the file whole): 'own', an answer that may predate the upload ('early':
// the revision without its metadata; 'missing': not returned, the folder listing complete),
// a failed read, or a change ('other-revision', 'renamed', 'moved', 'trashed'). The last answer
// repeats. `sent` says whether the SDK sends a link request (it does not when it updates a
// link the file already has). The reads numbered in `stalls` are never answered, even when
// stopped; `readMsOf` delays a numbered read. The entity cache is the helper's own, holding an
// entry that answers whenever no read holds it.
type FileAnswer = 'own' | 'early' | 'missing' | 'failed' | 'other-revision' | 'renamed' | 'moved' | 'trashed';
async function shareJustUploaded(answers: FileAnswer[], options: { sent?: boolean; publicationId?: string; action?: string;
    client?: SharedAccountReads; linkAnswer?: () => Promise<unknown>; readMs?: number; stalls?: number[];
    readMsOf?: Record<number, number>; waitMs?: number; onRead?: (read: number, signal: AbortSignal) => Promise<unknown> } = {}) {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-beside-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(32, 112);
    await writeFile(path, data, { mode: 0o600 });
    const sha256 = createHash('sha256').update(data).digest('hex');
    const stub = sharingContext();
    const sdk = stub.ctx.sdk as any, whole = sdk.getNode, batch = sdk.iterateNodes;
    const events: string[] = [], at: Record<string, number> = {};
    let linking = false, reads = 0;
    const signals: AbortSignal[] = [];
    // Reads the entity cache must not answer, as `fresh` marks them; none may hold it past the share.
    const cache = new RequestCache<string>();
    await cache.setEntity('probe', 'cached');
    const cacheAnswers = () => cache.getEntity('probe').then(() => true, () => false);
    (stub.ctx as any).fresh = (read: () => Promise<unknown>, signal?: AbortSignal) => cache.fresh(read, signal);
    // The real client hook: the SDK's link request goes through it (see SharedAccountReads).
    if (options.client) (stub.ctx as any).linkRequested = (sent?: () => void) => options.client!.afterLinkRequest(sent);
    const answer = () => answers[Math.min(reads - 1, answers.length - 1)];
    sdk.iterateNodes = async function* (uids: string[], signal: AbortSignal) {
        if (linking && uids.includes('file-node')) {
            at['read ' + ++reads] ??= performance.now();
            signals[reads - 1] = signal;
            if (options.stalls?.includes(reads)) { events.push('read ' + reads + ' stalls'); await new Promise(() => {}); }
            const readMs = options.readMsOf?.[reads] ?? options.readMs;
            if (readMs) await settle(readMs);
            await options.onRead?.(reads, signal);
            if (answer() === 'failed') { events.push('read ' + reads); throw new ServerError('synthetic-private-provider-detail'); }
        }
        yield* batch.call(sdk, uids, signal);
    };
    sdk.getNode = async (uid: string) => {
        const node = await whole(uid);
        if (uid === 'folder') return node;
        const own = { ...node, activeRevision: { ...node.activeRevision, claimedSize: data.length, claimedAdditionalMetadata: { putgd: { publicationId: 'publication', sha256 } } } };
        if (!linking) return own;
        events.push('read ' + reads);
        switch (answer()) {
        case 'early': return { ...node, activeRevision: { uid: node.activeRevision.uid, state: node.activeRevision.state, contentAuthor: node.activeRevision.contentAuthor } };
        case 'missing': throw new Error('Synthetic node the batch does not return');
        case 'other-revision': return { ...own, activeRevision: { ...own.activeRevision, uid: 'someone-elses-revision' } };
        case 'renamed': return { ...own, name: { ok: true, value: 'renamed.png' } };
        case 'moved': return { ...own, parentUid: 'another-folder' };
        case 'trashed': return { ...own, trashTime: new Date(0) };
        default: return own;
        }
    };
    // A complete listing of the folder, without the file.
    sdk.iterateFolderChildrenNodeUids = async function* () {};
    sdk.getFileUploader = async () => ({ uploadFromStream: async (stream: ReadableStream) => {
        const reader = stream.getReader(); while (!(await reader.read()).done) {}
        return { completion: async () => ({ nodeUid: 'file-node', nodeRevisionUid: 'file-revision' }) };
    } });
    const change = async () => {
        linking = true;
        events.push('link sent');
        if (options.client) {
            at.link = performance.now();
            await options.client.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls', method: 'POST', json: {} } as any);
        } else {
            if (options.sent ?? true) stub.linkSent();
            await (options.linkAnswer ?? (() => settle(20)))();
        }
        events.push('link answered');
        return { urlAccess: { url: options.action === 'revoke' ? '' : 'https://synthetic.invalid/share#capability' } };
    };
    sdk.shareNode = async () => { stub.calls.push({ method: 'share', args: [] }); return change(); };
    sdk.unshareNode = async () => { stub.calls.push({ method: 'unshare', args: [] }); return change(); };
    sdk.getSharingInfo = async () => { stub.calls.push({ method: 'sharing-info', args: [] }); return change(); };
    try {
        const uploaded = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent', linkFollows: true,
            publicationId: options.publicationId ?? 'publication', artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256 } });
        expect(uploaded.status).toBe('uploaded');
    } finally { await rm(directory, { recursive: true, force: true }); }
    const request = { ...stub.request, options: { ...stub.request.options, action: options.action ?? 'create' },
        receipt: { ...stub.request.receipt, objectReference: { ...stub.request.receipt.objectReference, sha256 } } };
    stub.calls.length = 0;
    const started = performance.now();
    const result = await share(stub.ctx, request, options.waitMs);
    const elapsed = performance.now() - started;
    const freshAtAnswer = await cacheAnswers() ? 0 : 1;
    return { result, events, at, stub, request, calls: stub.calls.map(call => call.method), reads: () => reads, freshAtAnswer,
        elapsed, signals, cacheAnswers };
}
test('the request that creates a link is heard once, after it is on its way, and nothing else is', async () => {
    const reads = new SharedAccountReads({ fetchBlob: async () => new Response('blob'), fetchJson: async () => new Response('{}') } as any);
    const seen: string[] = [];
    reads.afterLinkRequest(() => { seen.push('link'); }, 30);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/volumes/v/shares', method: 'POST', json: {} } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls', method: 'GET' } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls/u', method: 'PUT', json: {} } as any);
    await settle(45);
    expect(seen).toEqual([]);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls', method: 'POST', json: {} } as any);
    // Not as the request reaches the client: once it is on its way.
    await settle(10); expect(seen).toEqual([]);
    await settle(35); expect(seen).toEqual(['link']);
    // Once only: a second link request (another link, or the same one sent again) is not heard.
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls', method: 'POST', json: {} } as any);
    await settle(45); expect(seen).toEqual(['link']);
    // Stopping drops a call not yet made, and nothing is heard after it.
    reads.afterLinkRequest(() => { seen.push('dropped'); }, 30);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls', method: 'POST', json: {} } as any);
    reads.afterLinkRequest();
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/s/urls', method: 'POST', json: {} } as any);
    await settle(45); expect(seen).toEqual(['link']);
});
test('the read beside a new link is sent after the link\'s request, never before it', async () => {
    // The link's request takes 80 ms to answer on a client that hears it as the helper's does.
    const client = new SharedAccountReads({ fetchBlob: async () => new Response('blob'), fetchJson: async () => { await settle(80); return new Response('{}'); } } as any);
    const run = await shareJustUploaded(['own'], { client });
    expect(run.result.status).toBe('shared');
    expect(run.events).toEqual(['link sent', 'read 1', 'link answered']);
    // Sent once the link's request is on its way (25 ms after it reached the client), before its answer.
    expect(run.at['read 1'] - run.at.link).toBeGreaterThanOrEqual(20);
    expect(run.reads()).toBe(1);
});
test('a new link on a file just uploaded reads the file beside the link\'s request, making the same requests as the read after it', async () => {
    const beside = await shareJustUploaded(['own']);
    expect(beside.result.status).toBe('shared'); expect(beside.result.receipt.directUrl).toContain('#capability');
    expect(beside.events).toEqual(['link sent', 'read 1', 'link answered']);
    // Today's path: the SDK makes no link request, so the read is made after the link's answer.
    const after = await shareJustUploaded(['own'], { sent: false });
    expect(after.events).toEqual(['link sent', 'link answered', 'read 1']);
    // The same answer, and exactly the same requests: two batched reads of the file, nothing more.
    expect(beside.result).toEqual(after.result);
    expect([...beside.calls].sort()).toEqual([...after.calls].sort());
    expect(beside.calls.filter(call => call === 'nodes').length).toBe(2);
    expect(beside.reads()).toBe(1); expect(beside.freshAtAnswer).toBe(0);
});
test('a read beside the link that finds another revision, name, folder or trash is not believed: the read after the link decides, as before this change', async () => {
    for (const change of ['other-revision', 'renamed', 'moved', 'trashed'] as const) {
        // Changed beside the link and whole after it: the read after it stands, as it always did.
        let run = await shareJustUploaded([change, 'own']);
        expect(run.events).toEqual(['link sent', 'read 1', 'link answered', 'read 2']);
        expect(run.result.status).toBe('shared');
        expect(run.result).toEqual((await shareJustUploaded(['own'], { sent: false })).result);
        // Changed beside the link and after it: changed, no link, as before this change.
        run = await shareJustUploaded([change]);
        expect(run.events).toEqual(['link sent', 'read 1', 'link answered', 'read 2']);
        expect(run.result.status).toBe('changed'); expect(run.result.receipt.directUrl).toBe('');
        expect(run.result).toEqual((await shareJustUploaded([change], { sent: false })).result);
    }
});
test('a read beside the link that may predate the upload, or that failed, is made again after the link with its pauses', async () => {
    const pauses = [...REREAD_PAUSES_MS];
    REREAD_PAUSES_MS.fill(1);
    try {
        for (const unclear of ['early', 'missing', 'failed'] as const) {
            const run = await shareJustUploaded([unclear, 'own']);
            expect(run.events.slice(0, 4)).toEqual(['link sent', 'read 1', 'link answered', 'read 2']);
            expect(run.result.status).toBe('shared'); expect(run.result.error).toEqual({});
            expect(run.result).toEqual((await shareJustUploaded(['own'], { sent: false })).result);
        }
        // Still early after every pause: unknown and no link, as before this change.
        const run = await shareJustUploaded(['early']);
        expect(run.result.status).toBe('unknown'); expect(run.result.receipt.directUrl).toBe('');
        expect(run.reads()).toBe(2 + REREAD_PAUSES_MS.length);
        expect(run.result).toEqual((await shareJustUploaded(['early'], { sent: false })).result);
    } finally { REREAD_PAUSES_MS.splice(0, REREAD_PAUSES_MS.length, ...pauses); }
});
test('inspect, revoke and a link for a file not uploaded just now read after their change, never beside it', async () => {
    const cases: [string, { action?: string; publicationId?: string }][] = [
        ['inspect', { action: 'inspect' }], ['revoke', { action: 'revoke' }], ['older file', { publicationId: 'an-earlier-publication' }]];
    for (const [, options] of cases) {
        const run = await shareJustUploaded(['own'], options);
        expect(run.events).toEqual(['link sent', 'link answered', 'read 1']);
        expect(run.stub.hearingLink()).toBe(false);
    }
    // Only the new link on the file just uploaded reads beside its request.
    expect((await shareJustUploaded(['own'])).events).toEqual(['link sent', 'read 1', 'link answered']);
});
test('the read beside the link never outlives its share, and no later link request starts one', async () => {
    const client = new SharedAccountReads({ fetchBlob: async () => new Response('blob'), fetchJson: async () => { await settle(60); return new Response('{}'); } } as any);
    const run = await shareJustUploaded(['own'], { client });
    expect(run.reads()).toBe(1); expect(run.stub.hearingLink()).toBe(false);
    // A later link request (for any file) is not heard.
    await client.fetchJson({ url: 'https://drive-api.proton.me/drive/shares/other/urls', method: 'POST', json: {} } as any);
    run.stub.linkSent();
    await settle(60); expect(run.reads()).toBe(1);
    // The link fails while the read beside it is in flight: the share answers without waiting for that read, which is stopped.
    const failed = await shareJustUploaded(['own'], { readMs: 40, linkAnswer: async () => { await settle(30); throw new ServerError('synthetic-private-provider-detail'); } });
    expect(failed.result.status).toBe('unknown'); expect(failed.result.receipt.directUrl).toBe('');
    expect(failed.events).toEqual(['link sent']); expect(failed.signals[0].aborted).toBe(true);
    expect(failed.freshAtAnswer).toBe(0); expect(failed.stub.hearingLink()).toBe(false);
});
// What the next request of the same process meets after a share: its read is fresh (the cache
// answers nothing while it runs) and the cache answers again once it has ended.
async function nextRequestReadsFresh(run: Awaited<ReturnType<typeof shareJustUploaded>>) {
    const sdk = run.stub.ctx.sdk as any, batch = sdk.iterateNodes;
    let answeredDuring: boolean | undefined;
    sdk.iterateNodes = async function* (uids: string[], signal: AbortSignal) {
        answeredDuring = await run.cacheAnswers();
        yield* batch.call(sdk, uids, signal);
    };
    const checked = await stat(run.stub.ctx, { ...run.request, method: 'stat' });
    expect(answeredDuring).toBe(false);
    expect(await run.cacheAnswers()).toBe(true);
    return checked;
}
test('a link refused while the read beside it never answers returns the refusal at once, as before, and stops the read', async () => {
    for (const refusal of [() => new ValidationError('synthetic-private-provider-detail', 2011), () => Object.assign(new ServerError('synthetic-private-provider-detail'), { statusCode: 403 }),
        () => new RateLimitedError('synthetic-private-provider-detail')]) {
        const linkAnswer = async () => { await settle(40); throw refusal(); };
        const run = await shareJustUploaded(['own'], { stalls: [1], linkAnswer });
        // The same answer as without the read beside the link (d136896a3's path), and no ownership read after the refusal.
        const before = await shareJustUploaded(['own'], { sent: false, linkAnswer });
        expect(run.result).toEqual(before.result);
        expect(run.result.status).toBe('unknown'); expect(run.result.receipt.directUrl).toBe('');
        expect(run.result.error.code).not.toBe('request_timeout'); expect(run.result.error.code).toBe(before.result.error.code);
        expect(before.reads()).toBe(0); expect(run.reads()).toBe(1);
        // Promptly: the refusal comes after 40 ms; the request's deadline is minutes away.
        expect(run.elapsed).toBeLessThan(400);
        expect(run.signals[0].aborted).toBe(true);
        expect(run.freshAtAnswer).toBe(0); expect(run.stub.hearingLink()).toBe(false);
        expect((await nextRequestReadsFresh(run)).status).toBe('own');
    }
    // The link's request is refused before the read beside it is sent: that read is never sent, and nothing waits.
    const client = new SharedAccountReads({ fetchBlob: async () => new Response('blob'),
        fetchJson: async () => { throw Object.assign(new ServerError('synthetic-private-provider-detail'), { statusCode: 403 }); } } as any);
    const early = await shareJustUploaded(['own'], { client });
    expect(early.result.error.code).toBe('permission_denied'); expect(early.reads()).toBe(0);
    await settle(40); expect(early.reads()).toBe(0); expect(early.freshAtAnswer).toBe(0);
});
// The pinned account code with the helper's client: a read with the expired token is answered
// 401, a refresh is answered by `refreshAnswer`, and the new session's save takes `saveMs`.
function refreshingAccount(refreshAnswer: () => Promise<Response>, saveMs: number) {
    const saved: { token: string; at: number }[] = [];
    let refreshes = 0;
    const fetch = (async (input: Parameters<typeof globalThis.fetch>[0], init?: Parameters<typeof globalThis.fetch>[1]) => {
        const request = new Request(input as RequestInfo, init);
        if (new URL(request.url).pathname === '/auth/v4/refresh') { ++refreshes; return refreshAnswer(); }
        return Response.json({}, { status: request.headers.get('authorization') === 'Bearer synthetic-new' ? 200 : 401 });
    }) as typeof globalThis.fetch;
    const logger = { debug() {}, info() {}, warn() {}, error() {} };
    const credentials = new Credentials({ remove: async () => {},
        save: async (snapshot: any) => { await settle(saveMs); saved.push({ token: snapshot.session.accessToken, at: performance.now() }); },
        load: async () => ({ userKeyPassword: 'synthetic-key', session: { uid: 'synthetic-uid', accessToken: 'synthetic-expired', refreshToken: 'synthetic-refresh' } }) } as any, logger as any);
    const client = () => new SessionApiClient({ baseUrl: SYNTHETIC, appVersion: 'external-drive-put_gd@0.1.1-alpha', credentials, logger });
    return { fetch, credentials, client, saved, refreshes: () => refreshes };
}
const refreshed = () => Response.json({ Code: 1000, UID: 'synthetic-uid', AccessToken: 'synthetic-new', RefreshToken: 'synthetic-new-refresh' });
test('a refresh the read beside a refused link started is saved before the session ends at the end of its input', async () => {
    const account = refreshingAccount(async () => { await settle(30); return refreshed(); }, 300);
    const originalFetch = globalThis.fetch;
    globalThis.fetch = account.fetch;
    try {
        await account.credentials.load();
        const client = account.client();
        // The read beside the link is answered 401 at once, and the client starts a refresh; the link is refused 40 ms later.
        const onRead = (read: number, signal: AbortSignal) => client.authenticatedRequest.get(SYNTHETIC + '/drive/v2/volumes/v/links', { signal, retry: 0, throwHttpErrors: false });
        const linkAnswer = async () => { await settle(40); throw new ValidationError('synthetic-private-provider-detail', 2011); };
        const run = await shareJustUploaded(['own'], { onRead, linkAnswer });
        // The share still answers at once, without waiting for the refresh or its save, and the read is stopped.
        expect(run.result.status).toBe('unknown'); expect(run.result.receipt.directUrl).toBe('');
        expect(run.elapsed).toBeLessThan(250); expect(run.signals[0].aborted).toBe(true);
        expect(account.refreshes()).toBe(1); expect(account.saved).toEqual([]);
        // The input ends now: the process ends only once the refreshed session is saved.
        let exitedAt: number | undefined;
        const ending = endSession(() => { exitedAt = performance.now(); });
        expect(exitedAt).toBeUndefined();
        await ending;
        expect(account.saved.map(save => save.token)).toEqual(['synthetic-new']);
        expect(exitedAt).toBeGreaterThanOrEqual(account.saved[0].at);
        expect(account.credentials.accessToken).toBe('synthetic-new'); expect(account.credentials.refreshToken).toBe('synthetic-new-refresh');
        expect(sessionSaved()).toBeUndefined();
    } finally { globalThis.fetch = originalFetch; }
});
test('a session whose refresh is not answered ends at the bound', async () => {
    let answer: (response: Response) => void = () => {};
    const account = refreshingAccount(() => new Promise(resolve => { answer = resolve; }), 0);
    const originalFetch = globalThis.fetch;
    globalThis.fetch = account.fetch;
    try {
        await account.credentials.load();
        const read = account.client().authenticatedRequest.get(SYNTHETIC + '/drive/v2/volumes/v/links', { retry: 0, throwHttpErrors: false });
        while (!account.refreshes()) await settle(1);
        const started = performance.now();
        let exitedAt: number | undefined;
        const ending = endSession(() => { exitedAt = performance.now(); }, 60);
        await settle(30); expect(exitedAt).toBeUndefined();
        await ending;
        expect(exitedAt! - started).toBeGreaterThanOrEqual(55); expect(exitedAt! - started).toBeLessThan(200);
        expect(account.saved).toEqual([]);
        // Answered after all (a failure here): the refresh is over and nothing is waited for any more.
        answer(Response.json({ Code: 0 }, { status: 503 }));
        expect((await read).status).toBe(401);
        expect(sessionSaved()).toBeUndefined();
    } finally { globalThis.fetch = originalFetch; }
});
test('a session with no refresh under way ends at once, within the call', () => {
    let exited = false;
    void endSession(() => { exited = true; });
    expect(exited).toBe(true);
});
test('a link answered while the read beside it never answers waits the bound, stops that read, and the read after the link decides', async () => {
    for (const [after, status] of [['own', 'shared'], ['other-revision', 'changed']] as const) {
        const run = await shareJustUploaded(['own', after], { stalls: [1], waitMs: 80, linkAnswer: () => settle(40) });
        expect(run.events).toEqual(['link sent', 'read 1 stalls', 'link answered', 'read 2']);
        expect(run.result.status).toBe(status);
        expect(run.result).toEqual((await shareJustUploaded([after], { sent: false })).result);
        // After the bound, not at once and not at the request's deadline.
        expect(run.at['read 2'] - run.at['read 1']).toBeGreaterThanOrEqual(40 + 70);
        expect(run.elapsed).toBeLessThan(600);
        expect(run.signals[0].aborted).toBe(true); expect(run.signals[1].aborted).toBe(false);
        expect(run.freshAtAnswer).toBe(0); expect(run.stub.hearingLink()).toBe(false);
        expect((await nextRequestReadsFresh(run)).status).toBe(after === 'own' ? 'own' : 'foreign');
    }
});
test('a read beside the link that ends as the file\'s own within the bound after the link\'s answer is used; one ending later is stopped and read again', async () => {
    // Ends 60 ms after the link's answer, inside an 200 ms bound: used, and no further read.
    let run = await shareJustUploaded(['own'], { readMsOf: { 1: 100 }, waitMs: 200, linkAnswer: () => settle(40) });
    expect(run.events).toEqual(['link sent', 'link answered', 'read 1']);
    expect(run.result.status).toBe('shared'); expect(run.reads()).toBe(1);
    expect(run.result).toEqual((await shareJustUploaded(['own'], { sent: false })).result);
    expect(run.signals[0].aborted).toBe(false);
    expect(run.freshAtAnswer).toBe(0);
    expect((await nextRequestReadsFresh(run)).status).toBe('own');
    // Ends past a 30 ms bound: stopped, not believed, and the read after the link decides.
    run = await shareJustUploaded(['own', 'other-revision'], { readMsOf: { 1: 150 }, waitMs: 30, linkAnswer: () => settle(40) });
    expect(run.result.status).toBe('changed'); expect(run.reads()).toBe(2);
    expect(run.signals[0].aborted).toBe(true);
    expect(run.freshAtAnswer).toBe(0);
    expect((await nextRequestReadsFresh(run)).status).toBe('foreign');
});
test('accepted trade: a change made after the read beside the link and before the link\'s answer is not seen before the link is returned', async () => {
    // The read beside the link finds the file whole; someone replaces it before the link answers.
    const run = await shareJustUploaded(['own', 'other-revision'], { linkAnswer: () => settle(20) });
    expect(run.events).toEqual(['link sent', 'read 1', 'link answered']);
    expect(run.result.status).toBe('shared'); expect(run.result.receipt.directUrl).toContain('#capability');
    // Before this change the read after the link saw it, and no link was returned.
    const before = await shareJustUploaded(['other-revision'], { sent: false });
    expect(before.result.status).toBe('changed');
});
test('a keychain exchange the service refused is made again before the refusal is believed (#1418)', async () => {
    const pauses = [1, 1, 1];
    const script = (outcomes: (string | null | Error)[]) => { let calls = 0;
        return { calls: () => calls, exchange: async () => { const outcome = outcomes[Math.min(calls++, outcomes.length - 1)]; if (outcome instanceof Error) throw outcome; return outcome; } }; };
    const refused = new Error('Client public key size is invalid (code: 16)');
    let read = script([refused, 'entry']);
    expect(await keychain(read.exchange, pauses)).toBe('entry'); expect(read.calls()).toBe(2);
    read = script([refused, refused, refused, 'entry']);
    expect(await keychain(read.exchange, pauses)).toBe('entry'); expect(read.calls()).toBe(4);
    // A service that keeps refusing is reported, with its own error.
    read = script([refused]);
    let failure: unknown;
    try { await keychain(read.exchange, pauses); } catch (error) { failure = error; }
    expect(failure).toBe(refused); expect(read.calls()).toBe(4);
    // An answer is taken as it comes, an empty one included: asking this process again does not change it.
    read = script([null, 'entry']);
    expect(await keychain(read.exchange, pauses)).toBeNull(); expect(read.calls()).toBe(1);
    // A refreshed session's write is made again too; only a write that never succeeds is a keychain failure.
    let writes = 0;
    await saveToKeychain(async () => { if (++writes < 3) throw refused; });
    expect(writes).toBe(3);
    let lost: unknown;
    try { await saveToKeychain(async () => { ++writes; throw refused; }); } catch (error) { lost = error; }
    expect((lost as ProtocolError).code).toBe('keychain_unavailable'); expect(writes).toBe(7);
});
test('the first process to find no session says so once, and the one started after it believes what it finds (#1418)', () => {
    expect(sessionUnread(false, false)).toBe(true);
    expect(sessionUnread(false, true)).toBe(false);
    expect(sessionUnread(true, false)).toBe(false);
    expect(sessionUnread(true, true)).toBe(false);
    // The application sees a failure that changed nothing and that names itself.
    const answer = serviceFailure(new ProtocolError('session_unread'));
    expect(answer.code).toBe('session_unread'); expect(answer.details).toEqual({});
});
test('revision commit requests are heard for finalizing, and nothing else is (#3982)', async () => {
    const reads = new SharedAccountReads({ fetchBlob: async () => new Response('blob'), fetchJson: async () => new Response('{}') } as any);
    let commits = 0;
    reads.onCommit = () => { ++commits; };
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files/f/revisions/r', method: 'GET' } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files/f/revisions/r', method: 'DELETE' } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files/small', method: 'POST', body: new FormData() } as any);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files/f/revisions/r/restore', method: 'PUT', json: {} } as any);
    expect(commits).toBe(0);
    await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files/f/revisions/r', method: 'PUT', json: {} } as any);
    expect(commits).toBe(1);
    reads.onCommit = () => { throw new Error('synthetic'); };
    expect((await reads.fetchJson({ url: 'https://drive-api.proton.me/drive/v2/volumes/v/files/f/revisions/r', method: 'PUT', json: {} } as any)).status).toBe(200);
});
test('upload deadline enforces the 5-minute floors and leaves other methods on their configured deadline (#3982)', () => {
    expect(UPLOAD_STALL_FLOOR_MS).toBe(300000);
    expect(UPLOAD_FINALIZE_FLOOR_MS).toBe(300000);
    const uploadDefault = createRequestDeadline('upload', 120000, () => {});
    expect(uploadDefault.timeoutMs).toBe(300000);
    expect(uploadDefault.finalizing()).toBe(true);
    expect(uploadDefault.timeoutMs).toBe(300000);
    uploadDefault.clear();
    const uploadLong = createRequestDeadline('upload', 600000, () => {});
    expect(uploadLong.timeoutMs).toBe(600000);
    expect(uploadLong.finalizing()).toBe(true);
    expect(uploadLong.timeoutMs).toBe(600000);
    uploadLong.clear();
    for (const method of ['checkName', 'share', 'stat', 'reconcile', 'inspectAccount', 'connect']) {
        const other = createRequestDeadline(method, 9000, () => {});
        expect(other.timeoutMs).toBe(9000);
        expect(other.progress(1000)).toBe(false);
        expect(other.finalizing()).toBe(false);
        other.clear();
    }
});
async function runUploadScenario(
    script: (args: { stub: ReturnType<typeof context>; signal: AbortSignal; onProgress?: (bytes: number) => void }) => Promise<{ nodeUid: string; nodeRevisionUid: string }>,
    options: { configuredTimeoutMs?: number; stallMs?: number; finalizeMs?: number; cancelAfterMs?: number } = {},
) {
    const directory = await mkdtemp(join(tmpdir(), 'putgd-upload-deadline-'));
    const path = join(directory, 'synthetic.bin'), data = Buffer.alloc(65536, 112);
    await writeFile(path, data, { mode: 0o600 });
    const events: JsonObject[] = [];
    const progress = createProgressReporter(async value => { events.push(value); });
    const abortController = new AbortController();
    const deadline = createRequestDeadline('upload', options.configuredTimeoutMs ?? 80, () => { abortController.abort(new DOMException('deadline', 'AbortError')); },
        { stallMs: options.stallMs ?? 80, finalizeMs: options.finalizeMs ?? 80 });
    const cancelTimer = options.cancelAfterMs === undefined ? undefined : setTimeout(() => abortController.abort(new DOMException('cancelled', 'AbortError')), options.cancelAfterMs);
    try {
        const stub = context();
        (stub.ctx.sdk as any).getFileUploader = async (_folder: string, _name: string, _meta: unknown, signal?: AbortSignal) => ({
            uploadFromStream: async (stream: ReadableStream, _thumbs: unknown[], onProgress?: (bytes: number) => void) => {
                const reader = stream.getReader();
                while (!(await reader.read()).done) {}
                return { completion: () => script({ stub, signal: signal ?? abortController.signal, onProgress }) };
            },
        });
        const result = await upload(stub.ctx, { ...statRequest(), method: 'upload', condition: 'absent',
            requestTimeoutMs: options.configuredTimeoutMs ?? 80,
            artifact: { path, bytes: data.length, mime: 'application/octet-stream', sha256: createHash('sha256').update(data).digest('hex') } },
            { signal: abortController.signal, deadline, progress });
        return { result, events, deadline, watchingCommit: stub.watchingCommit() };
    } finally {
        clearTimeout(cancelTimer);
        deadline.clear();
        await rm(directory, { recursive: true, force: true });
    }
}
const waitOrAbort = (ms: number, signal: AbortSignal) => new Promise<void>((resolve, reject) => {
    if (signal.aborted) { reject(signal.reason ?? new DOMException('Aborted', 'AbortError')); return; }
    const onAbort = () => { clearTimeout(timer); reject(signal.reason ?? new DOMException('Aborted', 'AbortError')); };
    const timer = setTimeout(() => { signal.removeEventListener('abort', onAbort); resolve(); }, ms);
    signal.addEventListener('abort', onAbort, { once: true });
});
test('a slow upload that keeps sending new bytes outlasts the stall limit (#3982)', async () => {
    // 4 blocks × 45 ms = 180 ms total, well past the 80 ms stall limit.
    const run = await runUploadScenario(async ({ stub, signal, onProgress }) => {
        for (const sent of [16384, 32768, 49152, 65536]) {
            await waitOrAbort(45, signal);
            onProgress?.(sent);
        }
        stub.commit();
        await waitOrAbort(20, signal);
        return { nodeUid: 'file-node', nodeRevisionUid: 'file-revision' };
    }, { configuredTimeoutMs: 80, stallMs: 80, finalizeMs: 80 });
    expect(run.result.status).toBe('uploaded');
    expect(run.events.some(event => event.phase === 'finalizing')).toBe(true);
    expect(run.watchingCommit).toBe(false);
});
test('an upload that stands still or only rolls back ends with request_timeout and a truthful message (#3982)', async () => {
    // Stall after initial progress.
    const stalled = await runUploadScenario(async ({ signal, onProgress }) => {
        await waitOrAbort(30, signal);
        onProgress?.(16384);
        await waitOrAbort(300, signal);
        return { nodeUid: 'file-node', nodeRevisionUid: 'file-revision' };
    }, { configuredTimeoutMs: 80, stallMs: 80, finalizeMs: 80 });
    expect(stalled.result.status).toBe('unknown');
    expect(stalled.result.error.code).toBe('request_timeout');
    expect(stalled.result.error.details).toEqual({ reason: 'deadline', timeoutMs: 80, method: 'upload' });
    expect(stalled.result.error.message).toContain('made no progress for');
    // Rollbacks and repeated counts cannot reset the clock forever.
    const rolledBack = await runUploadScenario(async ({ signal, onProgress }) => {
        await waitOrAbort(20, signal);
        onProgress?.(16384);
        for (let i = 0; i < 10; ++i) {
            await waitOrAbort(25, signal);
            onProgress?.(i % 2 === 0 ? 8192 : 16384);
        }
        return { nodeUid: 'file-node', nodeRevisionUid: 'file-revision' };
    }, { configuredTimeoutMs: 80, stallMs: 80, finalizeMs: 80 });
    expect(rolledBack.result.status).toBe('unknown');
    expect(rolledBack.result.error.code).toBe('request_timeout');
    expect(rolledBack.result.error.details).toEqual({ reason: 'deadline', timeoutMs: 80, method: 'upload' });
});
test('a long wait after the last byte uses the finalize limit once and times out cleanly if exceeded (#3982)', async () => {
    // Commit takes 130 ms: longer than the 60 ms stall limit, inside the 260 ms finalize limit.
    // A retried commit PUT does not emit a second finalizing phase or extend the clock.
    const finished = await runUploadScenario(async ({ stub, signal, onProgress }) => {
        await waitOrAbort(25, signal);
        onProgress?.(65536);
        stub.commit();
        await waitOrAbort(40, signal);
        stub.commit();
        await waitOrAbort(90, signal);
        return { nodeUid: 'file-node', nodeRevisionUid: 'file-revision' };
    }, { configuredTimeoutMs: 60, stallMs: 60, finalizeMs: 260 });
    expect(finished.result.status).toBe('uploaded');
    expect(finished.events.filter(event => event.phase === 'finalizing')).toHaveLength(1);
    // Commit exceeds the 100 ms finalize limit; a retried commit or late progress cannot extend it.
    const started = performance.now();
    const hung = await runUploadScenario(async ({ stub, signal, onProgress }) => {
        await waitOrAbort(20, signal);
        onProgress?.(65536);
        stub.commit();
        await waitOrAbort(50, signal);
        stub.commit();
        onProgress?.(999999);
        await waitOrAbort(300, signal);
        return { nodeUid: 'file-node', nodeRevisionUid: 'file-revision' };
    }, { configuredTimeoutMs: 60, stallMs: 60, finalizeMs: 100 });
    expect(hung.result.status).toBe('unknown');
    expect(hung.result.error.code).toBe('request_timeout');
    expect(hung.result.error.details).toEqual({ reason: 'deadline', timeoutMs: 100, method: 'upload', phase: 'finalizing' });
    expect(hung.result.error.message).toContain("didn't finish saving the file within");
    expect(performance.now() - started).toBeLessThan(260);
    // Non-upload deadline errors stay unchanged.
    expect(deadlineError({ method: 'share', destination: statRequest().destination }).details)
        .toEqual({ reason: 'deadline', timeoutMs: 120000, method: 'share' });
});
test('cancelling a slow upload and retrying with a higher deadline both work as expected (#3982)', async () => {
    const cancelled = await runUploadScenario(async ({ signal, onProgress }) => {
        for (let i = 1; i <= 10; ++i) {
            await waitOrAbort(30, signal);
            onProgress?.(i * 4096);
        }
        return { nodeUid: 'file-node', nodeRevisionUid: 'file-revision' };
    }, { configuredTimeoutMs: 100, stallMs: 100, finalizeMs: 100, cancelAfterMs: 50 });
    expect(cancelled.result.status).toBe('unknown');
    expect(cancelled.result.error.code).not.toBe('request_timeout');
    expect(cancelled.deadline.expired).toBe(false);
    // First attempt stalls with 60 ms limit; retry with raised 200 ms budget succeeds.
    const gap = async ({ signal, onProgress }: { signal: AbortSignal; onProgress?: (bytes: number) => void }) => {
        await waitOrAbort(110, signal);
        onProgress?.(65536);
        return { nodeUid: 'file-node', nodeRevisionUid: 'file-revision' };
    };
    const first = await runUploadScenario(gap, { configuredTimeoutMs: 60, stallMs: 60, finalizeMs: 60 });
    expect(first.result.status).toBe('unknown');
    expect(first.result.error.code).toBe('request_timeout');
    const retried = await runUploadScenario(gap, { configuredTimeoutMs: 200, stallMs: 60, finalizeMs: 60 });
    expect(retried.result.status).toBe('uploaded');
});
