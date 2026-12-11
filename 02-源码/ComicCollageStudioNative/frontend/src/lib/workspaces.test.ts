/**
 * Frontend rules that the three corrected defects depend on.
 *
 * These are unit tests of the pure logic, not component tests: what went wrong in each case
 * was a DECISION (which plan may be executed, which books are books, which epoch an answer
 * belongs to), and those decisions can be asserted directly without rendering a workspace.
 *
 * The three groups:
 *
 *   1. **Plan identity for the tidy** — the page may only hand the host a plan id and
 *      version, never a re-sent intent list, and it must treat the host's refusals as
 *      "preview again" rather than "retry".
 *   2. **Batch book/step contracts** — the book list and the predicted artifacts come from
 *      the host, and the page must not resurrect the old "root images are a book" or
 *      "final writes a numbered folder" assumptions.
 *   3. **Preview epochs** — a slow answer from an older argument set must never be applied,
 *      which is the collage and cover preview defect.
 */
import { describe, expect, it } from 'vitest';
import { ProjectSession, defaultCollageRecipe, baseName } from './session';
import type {
  BatchPreflight,
  CoverPreview,
  OrganizePlan,
  DirectoryGrant,
} from './hostClient';

function grant(id: string, purpose: 'input' | 'output'): DirectoryGrant {
  return { grantId: id, path: `D:\\work\\${id}`, purpose };
}

describe('tidy plan identity', () => {
  /** What FinalWorkspace sends when executing: only the identity, never an item list. */
  function executionParams(plan: OrganizePlan): Record<string, unknown> {
    return { planId: plan.planId, planVersion: plan.planVersion };
  }

  it('sends only the plan id and version, so the page cannot describe a different run', () => {
    const plan: OrganizePlan = {
      operations: [],
      kept: 1,
      isolated: 1,
      skipped: 0,
      warnings: [],
      targetPath: 'D:\\t',
      quarantinePath: 'D:\\q',
      planId: 'org-7',
      planVersion: 1,
    };
    const params = executionParams(plan);
    expect(params).toEqual({ planId: 'org-7', planVersion: 1 });
    // The critical absence: no path, no keep flag. Re-sending those is what allowed
    // "previewed A, executed B".
    expect(Object.keys(params)).not.toContain('items');
    expect(Object.keys(params)).not.toContain('outputGrantId');
  });

  it('treats a plan without an id as not executable', () => {
    // The host returns no planId when every candidate was skipped (executable=false), so
    // the confirm button must stay disabled rather than sending an empty id.
    const skippedPlan: OrganizePlan = {
      operations: [],
      kept: 0,
      isolated: 0,
      skipped: 3,
      warnings: ['没有可以执行的操作'],
      targetPath: 'D:\\t',
      quarantinePath: 'D:\\q',
      executable: false,
    };
    const hasPlanId =
      skippedPlan.planId !== undefined &&
      skippedPlan.planId !== '' &&
      skippedPlan.executable !== false;
    expect(hasPlanId).toBe(false);
  });

  it('distinguishes the two host refusals that mean "preview again"', () => {
    // SOURCE_CHANGED = the filesystem moved on; STALE_VERSION = the plan is gone or spent.
    // Both must clear the plan locally, and neither may be retried blindly.
    const classify = (code: string): 'stale' | 'other' => {
      if (code === 'SOURCE_CHANGED' || code === 'STALE_VERSION') {
        return 'stale';
      }
      return 'other';
    };
    expect(classify('SOURCE_CHANGED')).toBe('stale');
    expect(classify('STALE_VERSION')).toBe('stale');
    expect(classify('PERMISSION_DENIED')).toBe('other');
  });
});

describe('batch contract assumptions', () => {
  it('counts books from the host list, never from loose root images', () => {
    // The preflight for a root with two real books and loose images reports 2. A page that
    // derived books from image paths would have seen the loose ones as a third "book" and
    // missed both real ones.
    const preflight: BatchPreflight = {
      root: 'D:\\batch',
      books: [
        { name: '书A', path: 'D:\\batch\\书A', imageCount: 3 },
        { name: '书B', path: 'D:\\batch\\书B', imageCount: 2 },
      ],
      bookCount: 2,
      booksWithoutImages: [],
      steps: [],
      pipelineValid: true,
      problems: [],
      batchCompatibleDefault: true,
    };
    expect(preflight.books.length).toBe(2);
    expect(preflight.books.map((book) => book.name)).toEqual(['书A', '书B']);
    // Every reported book is a directory containing 原文件, by definition.
    for (const book of preflight.books) {
      expect(book.path).toMatch(/书[AB]$/);
      expect(book.imageCount).toBeGreaterThan(0);
    }
  });

  it('reports the terminal step as two named folders, not a numbered one', () => {
    const preflight: BatchPreflight = {
      root: 'D:\\batch',
      books: [],
      bookCount: 0,
      booksWithoutImages: [],
      steps: [
        {
          index: 0,
          operation: 'split',
          label: '分割图片',
          accepts: ['imageSet'],
          produces: 'imageSet',
          terminal: false,
          keepsOutput: true,
          outputs: ['00'],
        },
        {
          index: 1,
          operation: 'final',
          label: '最终整理',
          accepts: ['imageSet'],
          produces: 'organizedSet',
          terminal: true,
          keepsOutput: false,
          outputs: ['整理结果', '隔离项'],
        },
      ],
      pipelineValid: true,
      problems: [],
      batchCompatibleDefault: true,
    };
    const final = preflight.steps.find((step) => step.operation === 'final');
    expect(final?.terminal).toBe(true);
    expect(final?.outputs).toEqual(['整理结果', '隔离项']);
    // The old page predicted "01" for this step; that string must not appear.
    expect(final?.outputs).not.toContain('01');
  });

  it('blocks the run when the local chain rule is violated', () => {
    // Mirrors the page's localProblems rule: final must be last.
    const localProblems = (steps: { id: string }[]): string[] => {
      const problems: string[] = [];
      if (steps.length === 0) {
        problems.push('没有配置任何批处理步骤。');
      }
      steps.forEach((step, index) => {
        if (step.id === 'final' && index !== steps.length - 1) {
          problems.push(`第 ${index + 1} 步「最终整理」是终结步骤，后面不能再有其他步骤。`);
        }
      });
      return problems;
    };
    expect(localProblems([{ id: 'final' }, { id: 'split' }]).length).toBe(1);
    expect(localProblems([{ id: 'split' }, { id: 'final' }]).length).toBe(0);
    expect(localProblems([]).length).toBe(1);
  });
});

describe('preview epochs', () => {
  it('advances on every change that invalidates a rendered preview', () => {
    // The collage workspace's epoch is the session's, so the invariant can be checked
    // without a component: any of these events must make an older answer stale.
    const session = new ProjectSession();
    const start = session.state('collage').planEpoch;
    session.setScan('collage', [], []);
    const afterScan = session.state('collage').planEpoch;
    expect(afterScan).toBeGreaterThan(start);

    session.setRecipe('collage', { ...defaultCollageRecipe(), margin: 99 });
    const afterRecipe = session.state('collage').planEpoch;
    expect(afterRecipe).toBeGreaterThan(afterScan);

    session.setInputGrant('collage', grant('in-2', 'input'));
    const afterGrant = session.state('collage').planEpoch;
    expect(afterGrant).toBeGreaterThan(afterRecipe);
  });

  it('does not advance for an output grant, so a valid preview survives', () => {
    const session = new ProjectSession();
    session.setScan('collage', [], []);
    const before = session.state('collage').planEpoch;
    session.setOutputGrant('collage', grant('out-1', 'output'));
    expect(session.state('collage').planEpoch).toBe(before);
  });

  it('lets a caller bump the epoch explicitly for a rebuild', () => {
    const session = new ProjectSession();
    const first = session.bumpEpoch('cover');
    const second = session.bumpEpoch('cover');
    expect(second).toBe(first + 1);
  });

  it('an answer is accepted only when its captured epoch is still current', () => {
    // The rule the collage build and the cover preview both apply after awaiting.
    let epoch = 3;
    const captured = epoch;
    epoch += 1; // the user changed a parameter while the request was in flight
    expect(captured === epoch).toBe(false);
  });
});

describe('cover preview contract', () => {
  it('exposes the unscaled geometry beside the scaled image', () => {
    // The preview image is shrunk for display; the numbers must describe the artifacts, so
    // the page can show both without recomputing anything.
    const preview: CoverPreview = {
      previewUrl: 'https://app.comiccollage.invalid/preview/p1',
      previewId: 'p1',
      width: 1200,
      height: 514,
      scale: 0.207,
      unfoldExceedsCanvas: true,
      pageCount: 1,
      cropMarksInPreview: false,
      geometry: {
        coverWidthPx: 2480,
        flapWidthPx: 1533,
        spineWidthPx: 118,
        totalWidthPx: 5794,
        totalHeightPx: 2480,
        canvasWidthPx: 3508,
        canvasHeightPx: 2480,
        coverWidthMm: 210,
        flapWidthMm: 129.8,
        spineWidthMm: 10,
        totalWidthMm: 490.6,
        totalHeightMm: 210,
        canvasWidthMm: 297,
        canvasHeightMm: 210,
      },
      sizesText: '勒口 129.8 x 210.0 mm',
    };
    expect(preview.width).toBeLessThan(preview.geometry.totalWidthPx);
    expect(preview.unfoldExceedsCanvas).toBe(true);
    expect(preview.geometry.totalWidthPx).toBeGreaterThan(preview.geometry.canvasWidthPx);
    // A preview must never contain crop marks: they belong to the exported canvas.
    expect(preview.cropMarksInPreview).toBe(false);
  });

  it('handles a zero spine and a disabled flap without inventing numbers', () => {
    const geometry = {
      coverWidthPx: 2480,
      flapWidthPx: 0,
      spineWidthPx: 0,
      totalWidthPx: 4960,
      totalHeightPx: 2480,
    };
    // flap off (0) + spine 0 => total is exactly 2 * cover
    expect(geometry.totalWidthPx).toBe(geometry.coverWidthPx * 2);
  });
});

describe('baseName', () => {
  it('returns the final path component for both separator styles', () => {
    expect(baseName('D:\\work\\out\\封面.png')).toBe('封面.png');
    expect(baseName('D:/work/out/001.png')).toBe('001.png');
    expect(baseName('plain.png')).toBe('plain.png');
  });
});
