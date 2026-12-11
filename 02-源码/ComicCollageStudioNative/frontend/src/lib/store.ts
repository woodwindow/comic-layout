/**
 * UI store.
 *
 * Holds the state the eight workspaces share: the active workspace, the shared working
 * directory, the job list and the last error.  Deliberately a small hand-rolled store
 * rather than a dependency: the state surface is well defined by the protocol, and a
 * store library would be one more pinned version for no gain.
 *
 * Ordering rule that matters: `selectedIds` is an ORDERED array, never a Set.  The
 * legacy program's click-order numbering depends on insertion order, and the docs state
 * explicitly that a Set must not replace it.
 */

export type WorkspaceId =
  | 'sort'
  | 'select'
  | 'split'
  | 'collage'
  | 'toolbox'
  | 'final'
  | 'batch'
  | 'cover';

export interface WorkspaceDefinition {
  id: WorkspaceId;
  label: string;
  hint: string;
  /** Two-digit index. Used for navigation and page order only, never as decoration. */
  index: string;
  /** Latin micro-label under the Chinese name, as in the concept hand-off. */
  latin: string;
}

/** The eight workspaces, in the order the sidebar presents them. */
export const WORKSPACES: readonly WorkspaceDefinition[] = [
  {
    id: 'sort',
    label: '排序命名',
    hint: '按名称/时间/大小/类型排序，拖拽或勾选后重命名导出',
    index: '01',
    latin: 'SEQUENCE',
  },
  {
    id: 'select',
    label: '图片选取',
    hint: '竖版与方图可勾选，勾选项复制时追加 _00',
    index: '02',
    latin: 'SELECTION',
  },
  {
    id: 'split',
    label: '自动分割',
    hint: '横图按中线切分，日漫/国漫决定 _01 与 _02',
    index: '03',
    latin: 'SPLIT',
  },
  {
    id: 'collage',
    label: '漫画拼贴',
    hint: '纸张、装订、页序、页码与导出',
    index: '04',
    latin: 'IMPOSITION',
  },
  {
    id: 'toolbox',
    label: '工具箱',
    hint: '图片生成 PDF；PDF 按指定 DPI 逐页导出 PNG',
    index: '05',
    latin: 'UTILITIES',
  },
  {
    id: 'final',
    label: '最终整理',
    hint: '扫描候选目录，确认后移动或隔离而非直接删除',
    index: '06',
    latin: 'ORGANIZE',
  },
  {
    id: 'batch',
    label: '批量处理',
    hint: '按「原文件」书目录批量执行步骤，逐书进度与失败隔离',
    index: '07',
    latin: 'WORKFLOW',
  },
  {
    id: 'cover',
    label: '封面生成',
    hint: '勒口、书脊、展开图与画布窗口',
    index: '08',
    latin: 'COVER',
  },
];

export interface JobSummary {
  jobId: string;
  operation: string;
  state: 'queued' | 'running' | 'cancelling' | 'succeeded' | 'failed' | 'partial' | 'cancelled';
  /** null means the total is unknown; never treat it as 0. */
  total: number | null;
  completed: number;
  phase: string;
}

export interface AppState {
  activeWorkspace: WorkspaceId;
  /** Shared working directory, as the host presented it. Display only. */
  sharedFolder: string;
  sharedFolderGrantId: string | null;
  jobs: JobSummary[];
  lastError: { code: string; message: string; retryable: boolean } | null;
  hostConnected: boolean;
}

export function createInitialState(): AppState {
  return {
    activeWorkspace: 'collage',
    sharedFolder: '',
    sharedFolderGrantId: null,
    jobs: [],
    lastError: null,
    hostConnected: false,
  };
}

type Listener = (state: AppState) => void;

export class AppStore {
  private state: AppState = createInitialState();
  private listeners = new Set<Listener>();

  get(): AppState {
    return this.state;
  }

  subscribe(listener: Listener): () => void {
    this.listeners.add(listener);
    listener(this.state);
    return () => {
      this.listeners.delete(listener);
    };
  }

  /** Replace part of the state and notify. Always produces a new object. */
  patch(partial: Partial<AppState>): void {
    this.state = { ...this.state, ...partial };
    for (const listener of this.listeners) {
      listener(this.state);
    }
  }

  setActiveWorkspace(id: WorkspaceId): void {
    if (this.state.activeWorkspace === id) return;
    this.patch({ activeWorkspace: id });
  }

  setSharedFolder(path: string, grantId: string | null): void {
    this.patch({ sharedFolder: path, sharedFolderGrantId: grantId });
  }

  setHostConnected(connected: boolean): void {
    this.patch({ hostConnected: connected });
  }

  setError(error: { code: string; message: string; retryable: boolean } | null): void {
    this.patch({ lastError: error });
  }

  /**
   * Merge a progress event. Unknown totals stay null so the UI cannot divide by zero or
   * show a false 100%.
   */
  upsertJob(job: JobSummary): void {
    const index = this.state.jobs.findIndex((existing) => existing.jobId === job.jobId);
    const jobs = this.state.jobs.slice();
    if (index >= 0) {
      jobs[index] = job;
    } else {
      jobs.push(job);
    }
    this.patch({ jobs });
  }

  removeJob(jobId: string): void {
    this.patch({ jobs: this.state.jobs.filter((job) => job.jobId !== jobId) });
  }
}

/**
 * Percentage for a job, or null when the total is unknown.
 *
 * Returning null (rather than 0 or 100) is what lets the UI render an indeterminate
 * progress bar instead of lying about completion.
 */
export function jobPercent(job: JobSummary): number | null {
  if (job.total === null || job.total <= 0) return null;
  const ratio = job.completed / job.total;
  return Math.max(0, Math.min(100, Math.round(ratio * 100)));
}

/** True when a job can no longer change state. */
export function isTerminal(state: JobSummary['state']): boolean {
  return state === 'succeeded' || state === 'failed' || state === 'partial' || state === 'cancelled';
}

/**
 * Apply the legacy click-order toggle to an ordered selection.
 *
 * Clicking an already-selected item removes it; clicking a new item appends it.  The
 * legacy code then renumbers from 1 across the resulting array, so removing an item
 * closes the gap.  A Set would lose the order entirely.
 */
export function toggleSelection(selected: readonly string[], id: string): string[] {
  const index = selected.indexOf(id);
  if (index >= 0) {
    return [...selected.slice(0, index), ...selected.slice(index + 1)];
  }
  return [...selected, id];
}

/** 1-based badge numbers for the current selection order. */
export function selectionBadges(selected: readonly string[]): Map<string, number> {
  const badges = new Map<string, number>();
  selected.forEach((id, index) => badges.set(id, index + 1));
  return badges;
}

/**
 * Merge export order: selected items in click order, then the remaining items in their
 * base order.  This is the legacy `selected_order + unselected` rule.
 */
export function mergeExportOrder(selected: readonly string[], baseOrder: readonly string[]): string[] {
  const chosen = new Set(selected);
  const remaining = baseOrder.filter((id) => !chosen.has(id));
  return [...selected, ...remaining];
}
