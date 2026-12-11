/**
 * Shared host client.
 *
 * One place that knows how to reach the native host, so workspaces do not each construct a
 * ProtocolClient. It also owns the "grant" flow: the page can never name a raw path, only a
 * grant id the host issued after a native folder dialog.
 */
import { ProtocolClient, HostError, findBridge } from './protocol';

/** Re-exported so a workspace can branch on a host error code without importing protocol. */
export { HostError };

export interface DirectoryGrant {
  grantId: string;
  path: string;
  purpose: string;
}

/** A file the user picked through a native dialog. The page never composes a path itself. */
export interface FileGrant {
  fileId: string;
  path: string;
  purpose: string;
}

export interface ScannedAsset {
  fileId?: string;
  projectAssetId?: string;
  path: string;
  name: string;
  width: number;
  height: number;
  landscape: boolean;
  sizeBytes: number;
  splitPart?: 'left' | 'right';
  modifiedTicks?: number;
  createdTicks?: number;
}

export interface ScanResult {
  assets: ScannedAsset[];
  skipped: string[];
  policy: string;
}

export interface CanvasPage {
  assetPath: string;
  blank: boolean;
  pageNumber: number | null;
  sourceIndex?: number | null;
  blankReason?: 'chapter' | 'signature' | 'canvas' | 'legacy_batch' | null;
  visualSlot?: number;
  fit?: 'fill' | 'contain' | 'gutter';
  fitRegion?: 'tile' | 'half_sheet';
  chapterStart?: boolean;
  splitPart?: 'left' | 'right' | null;
}

export interface CanvasSummary {
  index: number;
  fileName: string;
  groupDir: string;
  pages: CanvasPage[];
  signatureNumber?: number | null;
  sheetNumber?: number | null;
  sheetInSignature?: number | null;
  side?: 'front' | 'back' | null;
}

export interface ReadingPage extends CanvasPage {
  locations: { canvasIndex: number; visualSlot: number }[];
}

export interface ImpositionAudit {
  ok: boolean;
  sourceCount: number;
  duplicateSources: number[];
  missingSources: number[];
  blankCount: number;
}

export interface ImpositionResult {
  planId: string;
  planVersion: number;
  canvasCount: number;
  logicalPageCount: number;
  canvases: CanvasSummary[];
  warnings: { code: string; message: string; context: string }[];
  serialMapping: string;
  readingPages?: ReadingPage[];
  audit?: ImpositionAudit;
  canvasWidthPx?: number;
  canvasHeightPx?: number;
  paperWidthMm?: number;
  paperHeightMm?: number;
  printInstructions?: {
    duplexFlip: 'short_edge' | 'long_edge' | null;
    cut: 'horizontal_center' | 'quadrants' | null;
    fold: 'vertical_center' | null;
    steps: string[];
  };
  versionComparison?: {
    fromVersion: string;
    toVersion: string;
    changedCanvasCount: number;
    changedCanvasIndices: number[];
    alternateCanvasCount: number | null;
    alternateError?: { code: string; message: string };
    alternateAudit?: ImpositionAudit;
    notes: string[];
    changes?: {
      canvasIndex: number;
      visualSlot: number;
      from: CanvasPage | null;
      to: CanvasPage | null;
      fromSide: 'front' | 'back' | null;
      toSide: 'front' | 'back' | null;
    }[];
  };
}

export interface OutputPreflight {
  ok: boolean;
  problems: string[];
  warnings: string[];
  availableBytes: number;
}

export interface PreviewResult {
  /**
   * URL the host serves the PNG from. 02 §5 requires previews to travel as URLs rather
   * than Base64 inside JSON, so the browser owns the decoded pixels and can evict them.
   */
  previewUrl: string;
  /** Opaque cache id, useful for invalidating a preview after a source change. */
  previewId: string;
  mimeType: string;
  width: number;
  height: number;
  warnings: { code: string; message: string }[];
  /** Which plan and canvas this image belongs to, so a stale answer can be dropped. */
  planId?: string;
  planVersion?: number;
  canvasIndex?: number;
  /** Echoed from the request, so the page can ignore an answer to a superseded click. */
  requestGeneration?: number;
}

export interface ThumbnailResult {
  thumbnailUrl: string;
  thumbnailId: string;
  mimeType: string;
  width: number;
  height: number;
  assetId: string;
}

export interface JobItemResult {
  source: string;
  destination?: string;
  /** "done" | "skipped" | "failed" | "notAttempted" | "blocked" */
  state: string;
  message?: string;
}

export interface JobAccepted {
  jobId: string;
}

export interface JobInfo {
  jobId: string;
  operation: string;
  state: string;
  phase: string;
  completed: number;
  total: number | null;
  producedPaths?: string[];
  warnings?: string[];
  error?: { code: string; message: string; details?: string; retryable: boolean };
  items?: JobItemResult[];
  artifactSetId?: string;
}

/** One candidate directory found by the host's final-tidy scan. */
export interface OrganizeCandidate {
  candidateId: string;
  name: string;
  path: string;
  fileCount: number;
  directoryCount: number;
  totalBytes: number;
}

/** A planned tidy operation, shown before anything moves. */
export interface OrganizePlannedOperation {
  source: string;
  destination: string;
  /** "keep" | "isolate" */
  action: string;
  /** "done" | "skipped" | "failed" | "notAttempted" at plan time. */
  state: string;
  backupPath: string;
  reason: string;
  /** Content fingerprint of the source that the host recorded when planning. */
  fingerprint?: string;
}

/**
 * The host-owned tidy plan.
 *
 * `planId` + `planVersion` are the identity the user confirms; execution names them and the
 * host re-verifies the filesystem against them before moving anything. The page never
 * re-sends its own intent list, which is what stops "previewed A, executed B".
 */
export interface OrganizePlan {
  operations: OrganizePlannedOperation[];
  kept: number;
  isolated: number;
  skipped: number;
  warnings: string[];
  targetPath: string;
  quarantinePath: string;
  planId?: string;
  planVersion?: number;
  backupExisting?: boolean;
  /** Present and false only when the host refused to produce an executable plan. */
  executable?: boolean;
}

/** One book the batch runner will process: a directory containing 原文件. */
export interface BatchBook {
  name: string;
  path: string;
  imageCount: number;
  printStatus?: 'ready' | 'warning' | 'blocked' | 'deferred' | 'not_requested';
  printPlan?: Pick<ImpositionResult, 'canvasCount' | 'logicalPageCount' | 'canvases' | 'warnings' | 'audit' | 'printInstructions'> & {
    sheetCount: number | null;
    signatureCount: number | null;
  };
  printError?: { code: string; message: string; details?: string };
}

/** One step in the batch chain, as the native pipeline understands it. */
export interface BatchStepContract {
  index: number;
  /** "split" | "comic" | "pdf" | "final" | "pdf_to_img" */
  operation: string;
  label: string;
  accepts: string[];
  produces: string;
  terminal: boolean;
  keepsOutput: boolean;
  /** The real artifacts this step writes: a numbered folder, or 整理结果 / 隔离项. */
  outputs: string[];
}

/** Read-only batch preflight: books, step contracts, and the chain's problems. */
export interface BatchPreflight {
  root: string;
  books: BatchBook[];
  bookCount: number;
  booksWithoutImages: string[];
  steps: BatchStepContract[];
  pipelineValid: boolean;
  problems: string[];
  batchCompatibleDefault: boolean;
}

/** The native cover planner's geometry, in pixels and millimetres, at the chosen DPI. */
export interface CoverGeometry {
  coverWidthPx: number;
  flapWidthPx: number;
  spineWidthPx: number;
  totalWidthPx: number;
  totalHeightPx: number;
  canvasWidthPx: number;
  canvasHeightPx: number;
  coverWidthMm: number;
  flapWidthMm: number;
  spineWidthMm: number;
  totalWidthMm: number;
  totalHeightMm: number;
  canvasWidthMm: number;
  canvasHeightMm: number;
}

export interface CoverRect { x: number; y: number; width: number; height: number }

export type CoverRegionKey = 'leftFlap' | 'leftCover' | 'spine' | 'rightCover' | 'rightFlap';

export interface CoverUnfoldLayout {
  width: number;
  height: number;
  regions: (CoverRect & { region: CoverRegionKey })[];
  pageWindows: CoverRect[][];
}

/**
 * A real cover render from the native planner.
 *
 * `width`/`height` are the preview image's size, `scale` says how much it was shrunk for
 * display, and `geometry` is the UNSCALED truth about the artifacts that would be written.
 */
export interface CoverPreview {
  previewUrl: string;
  previewId: string;
  width: number;
  height: number;
  scale: number;
  unfoldExceedsCanvas: boolean;
  pageCount: number;
  cropMarksInPreview: boolean;
  geometry: CoverGeometry;
  sizesText: string;
  unfoldLayout?: CoverUnfoldLayout;
}

/** Thrown when the page runs outside the WebView2 host (a plain browser). */
export class NoHostError extends Error {
  constructor() {
    super('请从桌面启动漫画拼贴工作室以使用文件操作。');
    this.name = 'NoHostError';
  }
}

export class HostClient {
  private client: ProtocolClient | null = null;

  /** Attach to the host bridge, or throw NoHostError when there is none. */
  connect(): void {
    if (this.client !== null) return;
    const bridge = findBridge();
    if (bridge === null) {
      throw new NoHostError();
    }
    this.client = new ProtocolClient(bridge);
    this.client.start();
  }

  /** True when a host bridge is available. */
  static available(): boolean {
    return findBridge() !== null;
  }

  get protocol(): ProtocolClient {
    if (this.client === null) {
      throw new NoHostError();
    }
    return this.client;
  }

  onEvent(handler: Parameters<ProtocolClient['onEvent']>[0]): () => void {
    return this.protocol.onEvent(handler);
  }

  async initialize(): Promise<{ appVersion: string; capabilities: Record<string, unknown> }> {
    return this.protocol.request('app.initialize', { protocolVersion: 1 }, 10_000);
  }

  /**
   * Read the grants the host has already issued. Never shows a dialog.
   *
   * This used to call `dialogs.selectDirectory`, which opens a MODAL folder dialog
   * whenever a picker is installed. Every workspace used it merely to bind to an existing
   * grant, so pressing a button labelled "载入授权目录" produced a folder dialog instead of
   * loading anything — a real defect found by reading the router rather than the client.
   */
  async listGrants(): Promise<DirectoryGrant[]> {
    const result = await this.protocol.request<{ grants: DirectoryGrant[] }>(
      'grants.list',
      {},
      10_000,
    );
    return result.grants ?? [];
  }

  async openDirectory(grantId: string): Promise<{ opened: boolean }> {
    return this.protocol.request('shell.openDirectory', { directoryGrantId: grantId }, 15_000);
  }

  async preflightOutput(
    outputGrantId: string,
    sourceGrantId: string | undefined,
    estimatedBytes: number,
  ): Promise<OutputPreflight> {
    return this.protocol.request('outputs.preflight', { outputGrantId, sourceGrantId, estimatedBytes }, 30_000);
  }

  /**
   * Ask the user for a directory. This DOES open the native folder dialog, and returns an
   * empty list when the user cancels.
   *
   * The host answers asynchronously: it posts the dialog after the WebView2 callback has
   * returned, so the promise here can stay pending for as long as the dialog is open. The
   * timeout is therefore generous and, importantly, hitting it does NOT mean "no grant" --
   * callers must treat an empty result as "nothing chosen" and keep their previous state.
   */
  async pickDirectory(purpose: 'input' | 'output' = 'input'): Promise<DirectoryGrant[]> {
    const result = await this.protocol.request<{
      cancelled: boolean;
      grant?: DirectoryGrant;
      grants?: DirectoryGrant[];
    }>('dialogs.selectDirectory', { purpose }, 600_000);
    if (result.grant !== undefined) {
      return [result.grant];
    }
    return result.grants ?? [];
  }

  /**
   * Ask the user for a file. `save` opens the save dialog and returns a path the host
   * authorised for writing; otherwise an existing file is returned as an opaque id.
   *
   * This is what makes the PDF toolbox and the cover region images reachable without
   * typing a path into a text box.
   */
  async pickFile(
    purpose: 'pdf' | 'image' | 'project' | 'any',
    save = false,
  ): Promise<{ file: FileGrant | null; path: string }> {
    const result = await this.protocol.request<{
      cancelled: boolean;
      file?: FileGrant;
      filePath?: string;
    }>('dialogs.selectFiles', { purpose, save }, 600_000);
    return { file: result.file ?? null, path: result.filePath ?? '' };
  }

  /** Files already granted in this session. Read-only; never opens a dialog. */
  async listFiles(): Promise<FileGrant[]> {
    const result = await this.protocol.request<{ files: FileGrant[] }>('files.list', {}, 10_000);
    return result.files ?? [];
  }

  async scan(
    grantId: string,
    workspace: 'sort' | 'select' | 'split' | 'collage',
    probeDimensions: boolean,
    applyExif = true,
  ): Promise<ScanResult> {
    return this.protocol.request<ScanResult>(
      'assets.scan',
      { directoryGrantId: grantId, workspace, probeDimensions, applyExif },
      120_000,
    );
  }

  /** A small image for a list/tile. Served as a URL, exactly like a preview. */
  async requestThumbnail(assetPath: string, targetLongEdge = 220, applyExif = true, fileId?: string): Promise<ThumbnailResult> {
    return this.protocol.request<ThumbnailResult>(
      'previews.thumbnail',
      { assetId: assetPath, targetLongEdge, applyExif, fileId },
      60_000,
    );
  }

  async buildImposition(
    assets: string[],
    recipe: Record<string, unknown>,
  ): Promise<ImpositionResult> {
    return this.protocol.request<ImpositionResult>(
      'plans.buildImposition',
      { assets, ...recipe },
      120_000,
    );
  }

  /**
   * Render one canvas of a plan.
   *
   * `planVersion` and `requestGeneration` are sent so the host can refuse a request for a
   * plan that has already been replaced, and so the page can drop an answer that belongs to
   * a click the user has moved past. Without them a fast page-turn could paint an older
   * canvas over a newer one.
   */
  async requestPreview(
    planId: string,
    canvasIndex: number,
    targetLongEdge = 1200,
    planVersion = 1,
    requestGeneration = 0,
  ): Promise<PreviewResult> {
    return this.protocol.request<PreviewResult>(
      'previews.request',
      { planId, canvasIndex, targetLongEdge, planVersion, requestGeneration },
      180_000,
    );
  }

  /** Scan a root directory for final-tidy candidates. The host builds the list. */
  async scanOrganizeCandidates(
    rootGrantId: string,
  ): Promise<{ root: string; candidates: OrganizeCandidate[] }> {
    return this.protocol.request('organize.scan', { rootGrantId }, 120_000);
  }

  /**
   * Preview a tidy without moving anything.
   *
   * The host keeps the plan and returns its id; execution must name that id, so the plan the
   * user confirms is the plan that runs. See `runOrganize`.
   */
  async planOrganize(params: {
    outputGrantId: string;
    quarantineGrantId?: string;
    backupExisting?: boolean;
    items: { path: string; keep: boolean }[];
  }): Promise<OrganizePlan> {
    return this.protocol.request<OrganizePlan>('organize.plan', params, 120_000);
  }

  /**
   * Execute a confirmed tidy plan.
   *
   * `planId`/`planVersion` are required by the host: an unknown id, a superseded version, a
   * plan already consumed, or a filesystem that no longer matches the confirmed plan is
   * refused (STALE_VERSION / SOURCE_CHANGED) rather than executed differently.
   */
  async runOrganize(planId: string, planVersion: number): Promise<JobAccepted> {
    return this.protocol.request<JobAccepted>(
      'jobs.start',
      { operation: 'organizeOutput', planId, planVersion },
      30_000,
    );
  }

  /**
   * Read-only batch preflight.
   *
   * Returns the books the native runner will actually use (directories containing 原文件),
   * each step's type contract and real artifacts, and any problem with the chain. The page
   * must not derive the book list from a one-level image scan: that misses
   * `根目录\书A\原文件\001.png` entirely and, worse, treats images sitting directly in the
   * root as a book.
   */
  async batchPreflight(
    rootGrantId: string,
    steps: { operation: string; keep: boolean }[],
    options: { recipe?: Record<string, unknown>; batchCompatible?: boolean; pdfExportDpi?: number; bookPaths?: string[] } = {},
  ): Promise<BatchPreflight> {
    return this.protocol.request<BatchPreflight>(
      'batch.preflight',
      { rootGrantId, steps, ...options },
      120_000,
    );
  }

  /**
   * Render the cover the native planner would export.
   *
   * Read-only: nothing is written. The answer carries the real PNG as a URL plus the
   * unscaled geometry, so the page never has to recompute the cover's size itself.
   */
  async requestCoverPreview(params: Record<string, unknown>): Promise<CoverPreview> {
    return this.protocol.request<CoverPreview>('covers.preview', params, 180_000);
  }

  async startJob(operation: string, params: Record<string, unknown>): Promise<JobAccepted> {
    return this.protocol.request<JobAccepted>('jobs.start', { operation, ...params }, 30_000);
  }

  async getJob(jobId: string): Promise<JobInfo> {
    return this.protocol.request<JobInfo>('jobs.get', { jobId }, 30_000);
  }

  async cancelJob(jobId: string): Promise<{ cancelRequested: boolean }> {
    return this.protocol.request('jobs.cancel', { jobId }, 15_000);
  }

  /**
   * Wait for a job to reach a terminal state.
   *
   * Replaces the per-workspace polling loops that each had their own attempt count. Those
   * loops gave up after N tries and then reported nothing, so a slow export looked finished
   * while it was still running. This waits on a deadline, reports progress through the
   * callback, and stops early when the caller's cleanup signal fires.
   */
  async waitForJob(
    jobId: string,
    options: {
      onProgress?: (info: JobInfo) => void;
      /** Poll interval in ms. */
      intervalMs?: number;
      /** Give up after this long. */
      timeoutMs?: number;
      /** Set by the caller's cleanup so a component teardown stops the loop. */
      signal?: { cancelled: boolean };
    } = {},
  ): Promise<JobInfo> {
    const interval = options.intervalMs ?? 250;
    const deadline = Date.now() + (options.timeoutMs ?? 30 * 60 * 1000);
    for (;;) {
      const info = await this.getJob(jobId);
      const terminal =
        info.state === 'succeeded' ||
        info.state === 'failed' ||
        info.state === 'partial' ||
        info.state === 'cancelled';
      if (terminal) {
        return info;
      }
      options.onProgress?.(info);
      if (options.signal?.cancelled === true) {
        return info;
      }
      if (Date.now() >= deadline) {
        return info;
      }
      await new Promise((resolve) => setTimeout(resolve, interval));
    }
  }

  disconnect(): void {
    this.client?.stop();
    this.client = null;
  }
}

/** Turn a HostError into a message suitable for the UI. */
export function describeError(error: unknown): string {
  if (error instanceof HostError) {
    return error.details !== undefined && error.details !== ''
      ? `${error.message}（${error.details}）`
      : error.message;
  }
  if (error instanceof Error) {
    return error.message;
  }
  return String(error);
}

/**
 * The URL to put in an <img src> for a preview.
 *
 * This used to build a `data:image/png;base64,...` string from a base64 payload inside the
 * JSON response. 02 §5 forbids that: a real 1200 px comic page is hundreds of kilobytes of
 * PNG, base64 adds a third, the message path has a 32 MiB ceiling, and every decoded copy
 * stayed alive in JS. The host now serves the image from a bounded cache and returns a URL,
 * so the browser owns the pixels and can evict them.
 */
export function previewUrl(preview: PreviewResult): string {
  return preview.previewUrl;
}

/** @deprecated Previews are URLs now; kept only so an old build fails loudly, not silently. */
export function previewDataUrl(preview: PreviewResult): string {
  if (preview.previewUrl !== undefined && preview.previewUrl !== '') {
    return preview.previewUrl;
  }
  throw new Error(
    'previewDataUrl: this build expects a previewUrl from the host; ' +
      'the base64 transport was removed per 02 §5.',
  );
}
