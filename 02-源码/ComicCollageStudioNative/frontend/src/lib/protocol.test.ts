/**
 * Protocol client tests.
 *
 * The client is the only thing standing between the host's validated JSON and the UI, so
 * it must reject malformed input, correlate responses correctly, drop stale events and
 * never leave a promise hanging.
 */
import { describe, expect, it, vi } from 'vitest';
import { HostError, ProtocolClient, PROTOCOL_VERSION, type WebViewBridge } from '../lib/protocol';
import { toggleSelection, selectionBadges, jobPercent, isTerminal, type JobSummary } from '../lib/store';

/** A controllable stand-in for window.chrome.webview. */
class FakeBridge implements WebViewBridge {
  readonly sent: unknown[] = [];
  private handlers = new Set<(event: { data: unknown }) => void>();

  postMessage(message: unknown): void {
    this.sent.push(message);
  }

  addEventListener(_type: 'message', handler: (event: { data: unknown }) => void): void {
    this.handlers.add(handler);
  }

  removeEventListener(_type: 'message', handler: (event: { data: unknown }) => void): void {
    this.handlers.delete(handler);
  }

  /** Deliver a message as the host would. */
  deliver(payload: unknown): void {
    for (const handler of this.handlers) {
      handler({ data: payload });
    }
  }
}

describe('ProtocolClient requests', () => {
  it('sends a well-formed request envelope', async () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();

    const promise = client.request('app.initialize', { protocolVersion: 1 });
    expect(bridge.sent).toHaveLength(1);
    const envelope = bridge.sent[0] as Record<string, unknown>;
    expect(envelope['protocolVersion']).toBe(PROTOCOL_VERSION);
    expect(envelope['kind']).toBe('request');
    expect(envelope['method']).toBe('app.initialize');
    expect(typeof envelope['requestId']).toBe('string');

    bridge.deliver({
      protocolVersion: 1,
      kind: 'response',
      requestId: envelope['requestId'],
      ok: true,
      result: { appVersion: '0.1.0' },
    });
    await expect(promise).resolves.toEqual({ appVersion: '0.1.0' });
  });

  it('correlates concurrent requests by id', async () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();

    const first = client.request('jobs.get', { jobId: 'a' });
    const second = client.request('jobs.get', { jobId: 'b' });
    const ids = bridge.sent.map((entry) => (entry as Record<string, unknown>)['requestId']);
    expect(new Set(ids).size).toBe(2);

    // Answer out of order: the second first.
    bridge.deliver({ kind: 'response', requestId: ids[1], ok: true, result: { which: 'b' } });
    bridge.deliver({ kind: 'response', requestId: ids[0], ok: true, result: { which: 'a' } });

    await expect(first).resolves.toEqual({ which: 'a' });
    await expect(second).resolves.toEqual({ which: 'b' });
  });

  it('rejects with a HostError carrying the error code', async () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();

    const promise = client.request('plans.build', {});
    const envelope = bridge.sent[0] as Record<string, unknown>;
    bridge.deliver({
      kind: 'response',
      requestId: envelope['requestId'],
      ok: false,
      error: { code: 'STALE_VERSION', message: '版本过期。', retryable: true },
    });

    await expect(promise).rejects.toBeInstanceOf(HostError);
    await expect(promise).rejects.toMatchObject({ code: 'STALE_VERSION', retryable: true });
  });

  it('rejects an unparseable error rather than resolving', async () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const promise = client.request('x', {});
    const envelope = bridge.sent[0] as Record<string, unknown>;
    bridge.deliver({
      kind: 'response',
      requestId: envelope['requestId'],
      ok: false,
      error: { code: 'NOT_A_CODE', message: 'x' },
    });
    await expect(promise).rejects.toBeInstanceOf(HostError);
  });

  it('ignores a response for an unknown request id', async () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    // Must not throw.
    bridge.deliver({ kind: 'response', requestId: 'req-9999', ok: true, result: {} });
    expect(true).toBe(true);
  });

  it('ignores malformed messages without throwing', () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    for (const payload of [null, 42, 'string', [], { kind: 'unknown' }, { kind: 'event' }]) {
      expect(() => bridge.deliver(payload)).not.toThrow();
    }
  });

  it('times out instead of hanging forever', async () => {
    vi.useFakeTimers();
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const promise = client.request('slow.operation', {}, 1000);
    vi.advanceTimersByTime(1500);
    await expect(promise).rejects.toMatchObject({ code: 'INTERNAL_ERROR' });
    vi.useRealTimers();
  });

  it('rejects pending requests when stopped', async () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const promise = client.request('x', {});
    client.stop();
    await expect(promise).rejects.toBeInstanceOf(HostError);
  });
});

describe('ProtocolClient events', () => {
  it('delivers events to subscribers', () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const seen: string[] = [];
    client.onEvent((event) => seen.push(event.event));
    bridge.deliver({
      kind: 'event',
      event: 'job.progress',
      sequence: 1,
      jobId: 'job-1',
      payload: { state: 'running', completed: 1, total: 4 },
    });
    expect(seen).toEqual(['job.progress']);
  });

  it('drops out-of-order events for the same job', () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const sequences: number[] = [];
    client.onEvent((event) => sequences.push(event.sequence));

    bridge.deliver({ kind: 'event', event: 'job.progress', sequence: 1, jobId: 'j', payload: {} });
    bridge.deliver({ kind: 'event', event: 'job.progress', sequence: 3, jobId: 'j', payload: {} });
    // Sequence 2 arriving late must be ignored, not applied over 3.
    bridge.deliver({ kind: 'event', event: 'job.progress', sequence: 2, jobId: 'j', payload: {} });

    expect(sequences).toEqual([1, 3]);
  });

  it('keeps sequence tracking independent per job', () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const sequences: number[] = [];
    client.onEvent((event) => sequences.push(event.sequence));
    bridge.deliver({ kind: 'event', event: 'job.progress', sequence: 5, jobId: 'a', payload: {} });
    bridge.deliver({ kind: 'event', event: 'job.progress', sequence: 1, jobId: 'b', payload: {} });
    expect(sequences).toEqual([5, 1]);
  });

  it('isolates a throwing subscriber', () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const seen: string[] = [];
    client.onEvent(() => {
      throw new Error('bad listener');
    });
    client.onEvent((event) => seen.push(event.event));
    expect(() =>
      bridge.deliver({ kind: 'event', event: 'app.closing', sequence: 1, payload: {} }),
    ).not.toThrow();
    expect(seen).toEqual(['app.closing']);
  });

  it('unsubscribes', () => {
    const bridge = new FakeBridge();
    const client = new ProtocolClient(bridge);
    client.start();
    const seen: string[] = [];
    const off = client.onEvent((event) => seen.push(event.event));
    off();
    bridge.deliver({ kind: 'event', event: 'x', sequence: 1, payload: {} });
    expect(seen).toEqual([]);
  });
});

describe('selection ordering', () => {
  it('appends new items and removes re-clicked ones', () => {
    let selected: string[] = [];
    selected = toggleSelection(selected, 'b');
    selected = toggleSelection(selected, 'a');
    expect(selected).toEqual(['b', 'a']);
    selected = toggleSelection(selected, 'b');
    expect(selected).toEqual(['a']);
  });

  it('closes the numbering gap after a removal', () => {
    const selected = ['x', 'y', 'z'];
    const after = toggleSelection(selected, 'y');
    const badges = selectionBadges(after);
    expect(badges.get('x')).toBe(1);
    expect(badges.get('z')).toBe(2);
    expect(badges.has('y')).toBe(false);
  });
});

describe('job progress', () => {
  function job(overrides: Partial<JobSummary>): JobSummary {
    return {
      jobId: 'j',
      operation: 'exportCollage',
      state: 'running',
      total: 10,
      completed: 0,
      phase: '',
      ...overrides,
    };
  }

  it('reports a percentage when the total is known', () => {
    expect(jobPercent(job({ completed: 5, total: 10 }))).toBe(50);
  });

  it('returns null for an unknown total instead of a fake 0 or 100', () => {
    expect(jobPercent(job({ total: null }))).toBeNull();
    expect(jobPercent(job({ total: 0 }))).toBeNull();
  });

  it('clamps to 0..100', () => {
    expect(jobPercent(job({ completed: 20, total: 10 }))).toBe(100);
  });

  it('identifies terminal states', () => {
    expect(isTerminal('succeeded')).toBe(true);
    expect(isTerminal('failed')).toBe(true);
    expect(isTerminal('cancelled')).toBe(true);
    expect(isTerminal('partial')).toBe(true);
    // A cancelling job is NOT done: cancel is a request, not a completion.
    expect(isTerminal('cancelling')).toBe(false);
    expect(isTerminal('running')).toBe(false);
  });
});
