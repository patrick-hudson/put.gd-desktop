import { NullCache, type EntityResult } from '@protontech/drive-sdk/cache';

// One helper request's bounded memory: an instance for decrypted keys and one
// for node metadata. Nothing is written to disk or outlives the process.
export class RequestCache<T> extends NullCache<T> {
    private readonly entries = new Map<string, { value: T; tags: readonly string[] }>();
    // Fresh reads under way. Reads can overlap (one stopped while the SDK still waits, and the
    // read made after it), so the cache answers again only when the last of them has ended.
    private freshReads = 0;
    private get answering(): boolean { return this.freshReads === 0; }
    // Runs a read the cache must not answer: every lookup misses meanwhile, so the SDK
    // fetches from the service. What it fetched is stored and answers later lookups. A read
    // stopped by `signal` ends its hold on the cache then, once, whenever the read itself ends:
    // what it still does is no one's answer.
    async fresh<R>(read: () => Promise<R>, signal?: AbortSignal): Promise<R> {
        let held = true;
        const end = () => { if (held) { held = false; --this.freshReads; } };
        ++this.freshReads;
        if (signal?.aborted) end(); else signal?.addEventListener('abort', end, { once: true });
        try { return await read(); } finally { signal?.removeEventListener('abort', end); end(); }
    }
    override async clear(): Promise<void> { this.entries.clear(); }
    override async setEntity(key: string, value: T, tags: string[] = []): Promise<void> {
        this.entries.delete(key);
        this.entries.set(key, { value, tags: [...tags] });
        if (this.entries.size > 64) this.entries.delete(this.entries.keys().next().value!);
    }
    override async getEntity(key: string): Promise<T> {
        const entry = this.answering ? this.entries.get(key) : undefined;
        if (!entry) throw new Error('Entity not found');
        this.entries.delete(key); this.entries.set(key, entry);
        return entry.value;
    }
    override async removeEntities(keys: string[]): Promise<void> {
        for (const key of keys) this.entries.delete(key);
    }
    override async *iterateEntities(keys: string[]): AsyncGenerator<EntityResult<T>> {
        for (const key of keys) {
            try { yield { key, ok: true, value: await this.getEntity(key) }; }
            catch { yield { key, ok: false, error: 'Entity not found' }; }
        }
    }
    override async *iterateEntitiesByTag(tag: string): AsyncGenerator<EntityResult<T>> {
        for (const [key, entry] of this.answering ? [...this.entries] : [])
            if (entry.tags.includes(tag)) yield { key, ok: true, value: entry.value };
    }
}
