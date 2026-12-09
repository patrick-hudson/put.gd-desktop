import { expect, test } from 'bun:test';
import { createCryptoCache } from './account';
import { RequestCache } from './crypto-cache';
test('request crypto cache retains keys until explicit invalidation', async () => {
    const cache = createCryptoCache(), value = {};
    await cache.setEntity('synthetic-node-key', value);
    expect(await cache.getEntity('synthetic-node-key')).toBe(value);
    await cache.removeEntities(['synthetic-node-key']);
    await expect(cache.getEntity('synthetic-node-key')).rejects.toThrow();
});
test('request crypto cache never crosses request instances', async () => {
    const first = createCryptoCache(), second = createCryptoCache();
    await first.setEntity('synthetic-node-key', {});
    await expect(second.getEntity('synthetic-node-key')).rejects.toThrow();
});
test('request crypto cache evicts least recently used entries at its fixed bound', async () => {
    const cache = createCryptoCache();
    for (let i = 0; i < 64; i++) await cache.setEntity(String(i), {});
    await cache.getEntity('0'); await cache.setEntity('64', {});
    await expect(cache.getEntity('1')).rejects.toThrow();
    expect(await cache.getEntity('0')).toEqual({});
    const found = [];
    for await (const value of cache.iterateEntities(Array.from({length: 65}, (_, i) => String(i)))) found.push(value);
    expect(found.filter(value => value.ok).length).toBe(64);
});
test('request crypto cache replacement, tagged enumeration and clearing preserve SDK semantics', async () => {
    const cache = createCryptoCache();
    await cache.setEntity('key', {}, ['old']); await cache.setEntity('key', {}, ['new']);
    const collect = async (tag: string) => { const entries = []; for await (const entry of cache.iterateEntitiesByTag(tag)) entries.push(entry); return entries; };
    expect(await collect('old')).toEqual([]); expect((await collect('new')).length).toBe(1);
    await cache.clear(); await expect(cache.getEntity('key')).rejects.toThrow();
    expect(await collect('new')).toEqual([]);
});
test('a fresh read is never answered from the cache, and what it stored answers afterwards', async () => {
    const cache = new RequestCache<string>();
    await cache.setEntity('node', 'before', ['tag']);
    const tagged = async () => { const entries = []; for await (const entry of cache.iterateEntitiesByTag('tag')) entries.push(entry); return entries; };
    await cache.fresh(async () => {
        await expect(cache.getEntity('node')).rejects.toThrow();
        for await (const entry of cache.iterateEntities(['node'])) expect(entry.ok).toBe(false);
        expect(await tagged()).toEqual([]);
        await cache.setEntity('node', 'after', ['tag']);
    });
    expect(await cache.getEntity('node')).toBe('after');
    expect((await tagged()).length).toBe(1);
    // A failed read answers again afterwards too.
    await expect(cache.fresh(async () => { throw new Error('synthetic'); })).rejects.toThrow('synthetic');
    expect(await cache.getEntity('node')).toBe('after');
});
test('overlapping fresh reads keep the cache from answering until the last of them ends', async () => {
    const cache = new RequestCache<string>();
    await cache.setEntity('node', 'before');
    let endFirst!: () => void, endSecond!: () => void;
    const first = cache.fresh(() => new Promise<void>(resolve => { endFirst = resolve; }));
    const second = cache.fresh(() => new Promise<void>(resolve => { endSecond = resolve; }));
    endFirst(); await first;
    // The second read is still under way: it must not be answered from the cache.
    await expect(cache.getEntity('node')).rejects.toThrow();
    for await (const entry of cache.iterateEntities(['node'])) expect(entry.ok).toBe(false);
    endSecond(); await second;
    expect(await cache.getEntity('node')).toBe('before');
    // A failed read ends its count too.
    const failing = cache.fresh(async () => { throw new Error('synthetic'); });
    const third = cache.fresh(() => new Promise<void>(resolve => { endSecond = resolve; }));
    await expect(failing).rejects.toThrow('synthetic');
    await expect(cache.getEntity('node')).rejects.toThrow();
    endSecond(); await third;
    expect(await cache.getEntity('node')).toBe('before');
});
test('a stopped fresh read ends its hold on the cache when stopped, once, and never ends another read\'s', async () => {
    const cache = new RequestCache<string>();
    await cache.setEntity('node', 'before');
    const stop = new AbortController();
    let endStopped!: () => void, endNext!: () => void;
    // A read the SDK keeps waiting on after it was stopped.
    const stopped = cache.fresh(() => new Promise<void>(resolve => { endStopped = resolve; }), stop.signal);
    await expect(cache.getEntity('node')).rejects.toThrow();
    stop.abort();
    expect(await cache.getEntity('node')).toBe('before');
    // The read made after it holds the cache; the stopped read ending late does not release it.
    const next = cache.fresh(() => new Promise<void>(resolve => { endNext = resolve; }));
    endStopped(); await stopped;
    await expect(cache.getEntity('node')).rejects.toThrow();
    endNext(); await next;
    expect(await cache.getEntity('node')).toBe('before');
    // A read stopped before it began never holds the cache.
    let held: boolean | undefined;
    await cache.fresh(async () => { held = await cache.getEntity('node').then(() => false, () => true); }, AbortSignal.abort());
    expect(held).toBe(false);
});
