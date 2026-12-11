// Protocol client.
//
// All communication with the native host goes through window.chrome.webview.  This
// module owns the envelope shape, request correlation and the event fan-out, so no
// component ever touches postMessage directly.
//
// The types here mirror 03-数据模型与通信协议.md.  They are a description of the wire
// format, NOT a validation layer: the C++ side validates every inbound message, and
// the docs are explicit that "TypeScript types are not runtime validation".  On this
// side the same rule applies to host messages, so responses are shape-checked before
// use rather than trusted.

export const PROTOCOL_VERSION = 1;

export type MessageKind = 'request' | 'response' | 'event';

/** Error codes the host may return (03-数据模型与通信协议.md §4). */
export type ErrorCode =
  | 'INVALID_ARGUMENT'
  | 'UNSUPPORTED_PROTOCOL'
  | 'STALE_VERSION'
  | 'SOURCE_CHANGED'
  | 'ASSET_MISSING'
  | 'UNSUPPORTED_FORMAT'
  | 'OUTPUT_CONFLICT'
  | 'UNSAFE_PATH'
  | 'PERMISSION_DENIED'
  | 'DISK_FULL'
  | 'MEMORY_LIMIT'
  | 'PDF_PASSWORD_REQUIRED'
  | 'PDF_ERROR'
  | 'RUNTIME_UNAVAILABLE'
  | 'INTERNAL_ERROR'
  | 'CANCELLED';

export interface ProtocolError {
  code: ErrorCode;
  message: string;
  details?: string;
  retryable: boolean;
}

interface RequestEnvelope {
  protocolVersion: number;
  kind: 'request';
  requestId: string;
  method: string;
  params: Record<string, unknown>;
}

export interface EventEnvelope {
  protocolVersion: number;
  kind: 'event';
  event: string;
  sequence: number;
  jobId?: string;
  projectVersion?: number;
  payload: Record<string, unknown>;
}

/**
 * The response shape, kept for documentation and for tests that construct one.
 *
 * Not referenced by the client's own code path because incoming responses are validated
 * field by field rather than cast to this type -- a cast would assert what we are trying
 * to check.
 */
export interface ResponseEnvelope {
  protocolVersion: number;
  kind: 'response';
  requestId: string;
  ok: boolean;
  result?: unknown;
  error?: ProtocolError;
}

/** Thrown when the host reports ok:false. */
export class HostError extends Error {
  readonly code: ErrorCode;
  readonly details: string | undefined;
  readonly retryable: boolean;

  constructor(error: ProtocolError) {
    super(error.message);
    this.name = 'HostError';
    this.code = error.code;
    this.details = error.details;
    this.retryable = error.retryable;
  }
}

/**
 * The minimal surface of the WebView2 host object we rely on.
 *
 * Declared structurally rather than augmenting the global namespace with a third-party
 * type, so the same code can run under vitest with a stub.
 */
export interface WebViewBridge {
  postMessage(message: unknown): void;
  postMessageWithAdditionalObjects?(message: unknown, objects: unknown[]): void;
  addEventListener(type: 'message', handler: (event: { data: unknown }) => void): void;
  removeEventListener(type: 'message', handler: (event: { data: unknown }) => void): void;
}

export type EventListener = (event: EventEnvelope) => void;

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value);
}

function isErrorCode(value: unknown): value is ErrorCode {
  return (
    typeof value === 'string' &&
    [
      'INVALID_ARGUMENT',
      'UNSUPPORTED_PROTOCOL',
      'STALE_VERSION',
      'SOURCE_CHANGED',
      'ASSET_MISSING',
      'UNSUPPORTED_FORMAT',
      'OUTPUT_CONFLICT',
      'UNSAFE_PATH',
      'PERMISSION_DENIED',
      'DISK_FULL',
      'MEMORY_LIMIT',
      'PDF_PASSWORD_REQUIRED',
      'PDF_ERROR',
      'RUNTIME_UNAVAILABLE',
      'INTERNAL_ERROR',
      'CANCELLED',
    ].includes(value)
  );
}

function parseError(value: unknown): ProtocolError | null {
  if (!isRecord(value)) return null;
  if (!isErrorCode(value['code'])) return null;
  const message = typeof value['message'] === 'string' ? value['message'] : '未知错误';
  const retryable = value['retryable'] === true;
  const details = typeof value['details'] === 'string' ? value['details'] : undefined;
  const parsed: ProtocolError = { code: value['code'], message, retryable };
  if (details !== undefined) parsed.details = details;
  return parsed;
}

let counter = 0;

/** Deterministic, process-unique request ids. */
function nextRequestId(): string {
  counter += 1;
  return `req-${counter}`;
}

export class ProtocolClient {
  private bridge: WebViewBridge;
  private pending = new Map<
    string,
    { resolve: (value: unknown) => void; reject: (reason: HostError) => void }
  >();
  private listeners = new Set<EventListener>();
  private rawHandler: ((event: { data: unknown }) => void) | null = null;
  /** Highest event sequence seen per job, so out-of-order events can be dropped. */
  private sequences = new Map<string, number>();

  constructor(bridge: WebViewBridge) {
    this.bridge = bridge;
  }

  /** Attach the host message listener. Call once, before any request. */
  start(): void {
    if (this.rawHandler !== null) return;
    this.rawHandler = (event: { data: unknown }) => this.onMessage(event.data);
    this.bridge.addEventListener('message', this.rawHandler);
  }

  stop(): void {
    if (this.rawHandler === null) return;
    this.bridge.removeEventListener('message', this.rawHandler);
    this.rawHandler = null;
    // Reject everything still waiting rather than leaving promises dangling forever:
    // the docs forbid silently hanging the UI.
    for (const [, entry] of this.pending) {
      entry.reject(
        new HostError({
          code: 'INTERNAL_ERROR',
          message: '与宿主连接已关闭。',
          retryable: false,
        }),
      );
    }
    this.pending.clear();
  }

  /** Subscribe to host events. Returns an unsubscribe function. */
  onEvent(listener: EventListener): () => void {
    this.listeners.add(listener);
    // Return a real function: `Set.delete` returns a boolean, and returning it directly
    // would hand callers a truthy non-function that throws when invoked.
    return () => {
      this.listeners.delete(listener);
    };
  }

  /**
   * Send a request and await its response.
   *
   * A timeout rejects with a clear error instead of hanging.  The docs require that a
   * timed-out export is NOT resubmitted automatically, so callers must treat a timeout
   * as "outcome unknown" and query job state.
   */
  async request<T = unknown>(
    method: string,
    params: Record<string, unknown> = {},
    timeoutMs = 30_000,
  ): Promise<T> {
    const requestId = nextRequestId();
    const envelope: RequestEnvelope = {
      protocolVersion: PROTOCOL_VERSION,
      kind: 'request',
      requestId,
      method,
      params,
    };

    return new Promise<T>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(requestId);
        reject(
          new HostError({
            code: 'INTERNAL_ERROR',
            message: `请求超时：${method}。请查询任务状态而不是重新提交。`,
            retryable: false,
          }),
        );
      }, timeoutMs);

      this.pending.set(requestId, {
        resolve: (value) => {
          clearTimeout(timer);
          resolve(value as T);
        },
        reject: (reason) => {
          clearTimeout(timer);
          reject(reason);
        },
      });

      this.bridge.postMessage(envelope);
    });
  }

  private onMessage(data: unknown): void {
    // WebView2 delivers the JSON already parsed when postMessage sent an object, and as
    // a string when the host used PostWebMessageAsJson. Handle both.
    let payload: unknown = data;
    if (typeof data === 'string') {
      try {
        payload = JSON.parse(data) as unknown;
      } catch {
        return;
      }
    }
    if (!isRecord(payload)) return;

    if (payload['kind'] === 'response') {
      this.onResponse(payload);
      return;
    }
    if (payload['kind'] === 'event') {
      this.handleEvent(payload);
    }
  }

  private onResponse(payload: Record<string, unknown>): void {
    const requestId = payload['requestId'];
    if (typeof requestId !== 'string') return;
    const entry = this.pending.get(requestId);
    if (entry === undefined) {
      // A late response for a request we already timed out. Ignoring is deliberate: the
      // docs forbid acting on a result the caller has given up on.
      return;
    }
    this.pending.delete(requestId);

    if (payload['ok'] === true) {
      entry.resolve(payload['result']);
      return;
    }
    const error = parseError(payload['error']);
    entry.reject(
      new HostError(
        error ?? {
          code: 'INTERNAL_ERROR',
          message: '宿主返回了无法解析的错误。',
          retryable: false,
        },
      ),
    );
  }

  private handleEvent(payload: Record<string, unknown>): void {
    const name = payload['event'];
    const sequence = payload['sequence'];
    if (typeof name !== 'string' || typeof sequence !== 'number') return;

    // Drop stale events. The docs warn that events can arrive late, and a stale preview
    // or progress update must never overwrite current state.
    const jobId = typeof payload['jobId'] === 'string' ? payload['jobId'] : '';
    if (jobId !== '') {
      const last = this.sequences.get(jobId) ?? -1;
      if (sequence <= last) return;
      this.sequences.set(jobId, sequence);
    }

    const body = isRecord(payload['payload']) ? payload['payload'] : {};
    const event: EventEnvelope = {
      protocolVersion:
        typeof payload['protocolVersion'] === 'number' ? payload['protocolVersion'] : PROTOCOL_VERSION,
      kind: 'event',
      event: name,
      sequence,
      payload: body,
    };
    if (jobId !== '') event.jobId = jobId;
    if (typeof payload['projectVersion'] === 'number') {
      event.projectVersion = payload['projectVersion'];
    }

    for (const listener of this.listeners) {
      try {
        listener(event);
      } catch {
        // One broken listener must not stop the others, or a UI bug would silently
        // freeze progress reporting.
      }
    }
  }
}

/** Locate the WebView2 host bridge, or null when running in a plain browser. */
export function findBridge(): WebViewBridge | null {
  const candidate = (globalThis as { chrome?: { webview?: unknown } }).chrome?.webview;
  if (!isRecord(candidate)) return null;
  if (typeof candidate['postMessage'] !== 'function') return null;
  if (typeof candidate['addEventListener'] !== 'function') return null;
  if (typeof candidate['removeEventListener'] !== 'function') return null;
  return candidate as unknown as WebViewBridge;
}
