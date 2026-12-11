/**
 * Shared project/session state.
 *
 * The shell used to create a workspace component with `{#if}` and destroy it on every
 * navigation, so each page's scanned assets, click order, recipe and valid plan lived in
 * component-local `$state` and were thrown away the moment the user switched tabs. Going
 * back to 漫画拼贴 therefore meant re-picking the folder and rebuilding the plan, and the
 * "shared project" the docs describe did not exist at all.
 *
 * The fix is not to keep every component mounted: that would keep eight sets of preview
 * timers and full-resolution canvases alive at once. Instead the durable facts live here,
 * outside Svelte's component lifetime, and each workspace rehydrates from it on mount.
 *
 * Two rules shape the shape of this file:
 *
 *   * selection is an ORDERED array, never a Set (see store.ts) -- the legacy numbering
 *     depends on click order;
 *   * a plan is only valid while the recipe and the asset order that produced it are
 *     unchanged. Editing a parameter invalidates the plan rather than silently exporting
 *     something the user never saw.
 *
 * `planEpoch` is the single generation counter for "the thing on screen is stale". It is
 * bumped by every event that makes a rendered preview or a built plan meaningless:
 * a new input grant, a re-scan, a recipe edit. Workspaces capture it before an async call
 * and drop the answer when it no longer matches, which is what stops a slow response from
 * painting over a newer state.
 */
import type { DirectoryGrant, ImpositionResult, ScannedAsset } from './hostClient';

export interface PageOption {
  sourceIndex: number;
  chapterStart?: boolean;
  splitPart?: 'left' | 'right';
  fit?: 'fill' | 'contain' | 'gutter';
}

export interface SourceInput {
  grant: DirectoryGrant;
  assets: ScannedAsset[];
  skipped: string[];
}

export interface RestoredProject {
  sourcePath: string;
  title: string;
  assets: ScannedAsset[];
  selected: string[];
}

export type WorkspaceId =
  | 'sort'
  | 'select'
  | 'split'
  | 'collage'
  | 'toolbox'
  | 'final'
  | 'batch'
  | 'cover';

/** The collage recipe, as the form edits it. */
export interface CollageRecipe {
  paper: string;
  orientation: 'landscape' | 'portrait';
  readingDirection: 'japanese' | 'chinese';
  baseMode: string;
  printOrder: string;
  margin: number;
  spacing: number;
  pageFontSize: number;
  pageOffsetX: number;
  pageOffsetY: number;
  dpi: number;
  sheetsPerGroup: number;
  nameDigits: number;
  startNumber: number;
  fillBlank: boolean;
  showPageNumbers: boolean;
  showGuides: boolean;
  impositionVersion: 'legacy' | 'corrected';
  fontPath?: string;
  threads?: number;
  extension?: string;
}

export function defaultCollageRecipe(): CollageRecipe {
  return {
    paper: 'A4',
    orientation: 'landscape',
    readingDirection: 'japanese',
    baseMode: '自然顺序',
    printOrder: '正常顺序',
    margin: 80,
    spacing: 60,
    pageFontSize: 40,
    pageOffsetX: 0,
    pageOffsetY: -10,
    dpi: 300,
    sheetsPerGroup: 4,
    nameDigits: 3,
    startNumber: 1,
    fillBlank: true,
    showPageNumbers: true,
    showGuides: false,
    impositionVersion: 'corrected',
  };
}

export function restoreCollageRecipe(recipe: Partial<CollageRecipe>): CollageRecipe {
  return { ...defaultCollageRecipe(), ...recipe, impositionVersion: recipe.impositionVersion ?? 'legacy' };
}

/**
 * One workspace's durable input/output pair.
 *
 * `plan` is deliberately part of the workspace state rather than a component variable: the
 * export must name the plan the user previewed, and re-deriving it after a remount would
 * produce a different plan id that the host would (correctly) refuse.
 */
export interface WorkspaceState {
  inputGrant: DirectoryGrant | null;
  outputGrant: DirectoryGrant | null;
  /** Set by final-tidy: where non-kept directories go. Never defaulted by guesswork. */
  quarantineGrant: DirectoryGrant | null;
  assets: ScannedAsset[];
  skipped: string[];
  /** Ordered selection (click order), per store.ts. */
  selected: string[];
  plan: ImpositionResult | null;
  recipe: CollageRecipe;
  /** Incremented on every user edit that invalidates the current plan. */
  planEpoch: number;
}

function emptyWorkspace(): WorkspaceState {
  return {
    inputGrant: null,
    outputGrant: null,
    quarantineGrant: null,
    assets: [],
    skipped: [],
    selected: [],
    plan: null,
    recipe: defaultCollageRecipe(),
    planEpoch: 0,
  };
}

type Listener = () => void;

/**
 * Session-scoped shared state.
 *
 * A plain class with a subscriber set rather than a Svelte store: the shell owns one
 * instance, workspaces read and write it, and nothing here needs to be reactive at the
 * module level. Each workspace keeps its own `$state` mirror and calls `persist()` when it
 * changes something worth keeping.
 */
export class ProjectSession {
  private workspaces = new Map<WorkspaceId, WorkspaceState>();
  private listeners = new Set<Listener>();
  private sourceInput: SourceInput | null = null;
  private restoredProject: RestoredProject | null = null;
  private pdfHandoff: { grant: DirectoryGrant; imagePaths: string[] } | null = null;

  constructor(readonly navigate: (id: WorkspaceId) => void = () => {}) {
    for (const id of [
      'sort',
      'select',
      'split',
      'collage',
      'toolbox',
      'final',
      'batch',
      'cover',
    ] as WorkspaceId[]) {
      this.workspaces.set(id, emptyWorkspace());
    }
  }

  state(id: WorkspaceId): WorkspaceState {
    const existing = this.workspaces.get(id);
    if (existing !== undefined) {
      return existing;
    }
    const created = emptyWorkspace();
    this.workspaces.set(id, created);
    return created;
  }

  /** Replace part of one workspace's state and notify listeners. */
  patch(id: WorkspaceId, partial: Partial<WorkspaceState>): void {
    const current = this.state(id);
    this.workspaces.set(id, { ...current, ...partial });
    this.notify();
  }

  private notify(): void {
    for (const listener of this.listeners) {
      listener();
    }
  }

  getSourceInput(): SourceInput | null {
    return this.sourceInput;
  }

  getRestoredProject(): RestoredProject | null {
    return this.restoredProject;
  }

  restoreProject(project: RestoredProject, skipped: string[]): void {
    this.restoredProject = project;
    const sort = this.state('sort');
    const select = this.state('select');
    this.workspaces.set('sort', { ...sort, inputGrant: null, assets: project.assets, skipped,
      selected: project.selected, planEpoch: sort.planEpoch + 1 });
    this.workspaces.set('select', { ...select, inputGrant: null, assets: project.assets, skipped,
      selected: project.selected, planEpoch: select.planEpoch + 1 });
    this.setCollageInput(null, project.assets, skipped);
  }

  setSourceInput(grant: DirectoryGrant, assets: ScannedAsset[], skipped: string[] = []): void {
    this.sourceInput = { grant, assets, skipped };
    this.notify();
  }

  setCollageInput(grant: DirectoryGrant | null, assets: ScannedAsset[], skipped: string[] = []): void {
    this.sourceInput = grant ? { grant, assets, skipped } : null;
    this.patch('collage', {
      inputGrant: grant, assets, skipped, selected: [], plan: null,
      planEpoch: this.state('collage').planEpoch + 1,
    });
  }

  getPdfHandoff(): { grant: DirectoryGrant; imagePaths: string[] } | null {
    return this.pdfHandoff;
  }

  setPdfHandoff(grant: DirectoryGrant, imagePaths: string[]): void {
    this.pdfHandoff = { grant, imagePaths: [...imagePaths] };
    this.notify();
  }

  /**
   * Advance the generation counter for a workspace.
   *
   * Every workspace that owns an asynchronous answer (a preview, a plan, a preflight)
   * captures the epoch before the request and compares after it. Advancing it on things
   * that change nothing (an output grant, a selection click) would cause needless
   * re-renders, so those deliberately do NOT bump it.
   */
  bumpEpoch(id: WorkspaceId): number {
    const current = this.state(id);
    const next = current.planEpoch + 1;
    this.patch(id, { planEpoch: next });
    return next;
  }

  /**
   * Record a new input grant, clearing everything derived from the previous one.
   *
   * Clearing is the honest behaviour: assets, selection and plans belong to the directory
   * they came from, so keeping them across a new folder would let the user export a plan
   * built from files that are no longer on screen.
   */
  setInputGrant(id: WorkspaceId, grant: DirectoryGrant): void {
    const current = this.state(id);
    this.patch(id, {
      inputGrant: grant,
      assets: [],
      skipped: [],
      selected: [],
      plan: null,
      planEpoch: current.planEpoch + 1,
    });
  }

  setOutputGrant(id: WorkspaceId, grant: DirectoryGrant): void {
    this.patch(id, { outputGrant: grant });
  }

  setQuarantineGrant(id: WorkspaceId, grant: DirectoryGrant): void {
    this.patch(id, { quarantineGrant: grant });
  }

  /** Record a scan result. Also drops the plan: it described the old asset list. */
  setScan(id: WorkspaceId, assets: ScannedAsset[], skipped: string[]): void {
    const current = this.state(id);
    this.patch(id, { assets, skipped, plan: null, planEpoch: current.planEpoch + 1 });
  }

  setSelected(id: WorkspaceId, selected: string[]): void {
    this.patch(id, { selected });
  }

  setPlan(id: WorkspaceId, plan: ImpositionResult): void {
    this.patch(id, { plan });
  }

  /** Drop a plan without touching the recipe, e.g. after an export consumed it. */
  clearPlan(id: WorkspaceId): void {
    this.patch(id, { plan: null });
  }

  setRecipe(id: WorkspaceId, recipe: CollageRecipe): void {
    const current = this.state(id);
    // A recipe edit invalidates the plan. Keeping the old plan would let "导出" write a
    // canvas the user never previewed, which is the exact guarantee 01 §5 asks for.
    this.patch(id, { recipe, plan: null, planEpoch: current.planEpoch + 1 });
  }

  subscribe(listener: Listener): () => void {
    this.listeners.add(listener);
    return () => {
      this.listeners.delete(listener);
    };
  }
}

/** Recipe object in the shape the host's `plans.buildImposition` expects. */
export function recipeParams(recipe: CollageRecipe): Record<string, unknown> {
  return {
    paper: recipe.paper,
    orientation: recipe.orientation,
    readingDirection: recipe.readingDirection,
    baseMode: recipe.baseMode,
    printOrder: recipe.printOrder,
    margin: recipe.margin,
    spacing: recipe.spacing,
    pageFontSize: recipe.pageFontSize,
    pageOffsetX: recipe.pageOffsetX,
    pageOffsetY: recipe.pageOffsetY,
    dpi: recipe.dpi,
    sheetsPerGroup: recipe.sheetsPerGroup,
    nameDigits: recipe.nameDigits,
    startNumber: recipe.startNumber,
    fillBlank: recipe.fillBlank,
    showPageNumbers: recipe.showPageNumbers,
    showGuides: recipe.showGuides,
    impositionVersion: recipe.impositionVersion,
    fontPath: recipe.fontPath,
    threads: recipe.threads,
    extension: recipe.extension,
  };
}

/** File name of a path, for compact display. */
export function baseName(path: string): string {
  const parts = path.split(/[\\/]/);
  return parts[parts.length - 1] ?? path;
}
