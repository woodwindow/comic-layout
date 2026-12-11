/**
 * Shared session and workspace-boundary tests.
 *
 * These cover the rules the review found untested (06-进度审计与恢复计划.md §3, S1/S2/S7):
 *
 *   * a new scan or a recipe edit must invalidate the plan, because preview and export
 *     consume one immutable plan;
 *   * selecting a new input directory must clear the assets, the ordered selection and the
 *     plan that belonged to the old directory;
 *   * the collage recipe is per-workspace state, so editing it in the batch workspace does
 *     not change the collage workspace's recipe (07 §1: no global layout panel);
 *   * the property list of every workspace's state is distinct enough that a page cannot
 *     accidentally read another page's parameters.
 */
import { describe, expect, it } from 'vitest';
import {
  ProjectSession,
  defaultCollageRecipe,
  recipeParams,
  restoreCollageRecipe,
  type WorkspaceId,
} from './session';
import type { DirectoryGrant, ImpositionResult, ScannedAsset } from './hostClient';

function grant(id: string, purpose: 'input' | 'output'): DirectoryGrant {
  return { grantId: id, path: `D:\\work\\${id}`, purpose };
}

function asset(name: string): ScannedAsset {
  return {
    path: `D:\\work\\${name}`,
    name,
    width: 100,
    height: 150,
    landscape: false,
    sizeBytes: 1024,
  };
}

function plan(id: string, version = 1): ImpositionResult {
  return {
    planId: id,
    planVersion: version,
    canvasCount: 2,
    logicalPageCount: 8,
    canvases: [],
    warnings: [],
    serialMapping: '{}',
  };
}

describe('ProjectSession', () => {
  it('starts every workspace with empty state and its own default recipe', () => {
    const session = new ProjectSession();
    const ids: WorkspaceId[] = [
      'sort',
      'select',
      'split',
      'collage',
      'toolbox',
      'final',
      'batch',
      'cover',
    ];
    for (const id of ids) {
      const state = session.state(id);
      expect(state.inputGrant).toBeNull();
      expect(state.outputGrant).toBeNull();
      expect(state.assets).toEqual([]);
      expect(state.plan).toBeNull();
      expect(state.recipe.paper).toBe('A4');
    }
  });

  it('starts collage and batch with corrected imposition enabled', () => {
    const session = new ProjectSession();
    for (const id of ['collage', 'batch'] as const) {
      expect(recipeParams(session.state(id).recipe)['impositionVersion']).toBe('corrected');
    }
  });

  it('opens unversioned projects as legacy and preserves an explicit project version', () => {
    expect(restoreCollageRecipe({ paper: 'A6' })).toMatchObject({ paper: 'A6', impositionVersion: 'legacy' });
    expect(restoreCollageRecipe({ impositionVersion: 'corrected' }).impositionVersion).toBe('corrected');
    expect(restoreCollageRecipe({ impositionVersion: 'legacy' }).impositionVersion).toBe('legacy');
  });

  it('keeps the selected order exactly as clicked, not as a set', () => {
    const session = new ProjectSession();
    session.setScan('select', [asset('a.png'), asset('b.png'), asset('c.png')], []);
    session.setSelected('select', ['c.png', 'a.png']);
    expect(session.state('select').selected).toEqual(['c.png', 'a.png']);
    session.setSelected('select', ['a.png']);
    expect(session.state('select').selected).toEqual(['a.png']);
  });

  it('clears assets, selection and plan when a new input directory is chosen', () => {
    // This is the rule that stops a plan built from one folder being exported against
    // another: the derived state cannot survive its source directory.
    const session = new ProjectSession();
    session.setInputGrant('collage', grant('in-1', 'input'));
    session.setScan('collage', [asset('p1.png')], []);
    session.setSelected('collage', ['p1.png']);
    session.setPlan('collage', plan('plan-1'));

    expect(session.state('collage').plan?.planId).toBe('plan-1');

    session.setInputGrant('collage', grant('in-2', 'input'));
    const after = session.state('collage');
    expect(after.inputGrant?.grantId).toBe('in-2');
    expect(after.assets).toEqual([]);
    expect(after.selected).toEqual([]);
    expect(after.plan).toBeNull();
  });

  it('drops the plan when the scan result changes', () => {
    const session = new ProjectSession();
    session.setScan('collage', [asset('p1.png')], []);
    session.setPlan('collage', plan('plan-1'));
    session.setScan('collage', [asset('p1.png'), asset('p2.png')], ['bad.png: unreadable']);
    expect(session.state('collage').plan).toBeNull();
    expect(session.state('collage').skipped).toEqual(['bad.png: unreadable']);
  });

  it('invalidates the plan on a recipe edit', () => {
    const session = new ProjectSession();
    session.setScan('collage', [asset('p1.png')], []);
    session.setPlan('collage', plan('plan-7'));
    const before = session.state('collage').planEpoch;

    session.setRecipe('collage', { ...defaultCollageRecipe(), margin: 120 });
    const after = session.state('collage');
    expect(after.plan).toBeNull();
    expect(after.recipe.margin).toBe(120);
    expect(after.planEpoch).toBeGreaterThan(before);
  });

  it('does not restart the epoch when only an output grant changes', () => {
    // Choosing where to write must not throw away a plan the user already previewed.
    const session = new ProjectSession();
    session.setScan('collage', [asset('p1.png')], []);
    session.setPlan('collage', plan('plan-3'));
    const before = session.state('collage').planEpoch;

    session.setOutputGrant('collage', grant('out-1', 'output'));
    const after = session.state('collage');
    expect(after.plan?.planId).toBe('plan-3');
    expect(after.outputGrant?.grantId).toBe('out-1');
    expect(after.planEpoch).toBe(before);
  });

  it('keeps each workspace recipe independent', () => {
    // 07 §1: the collage layout panel is not a global sidebar. Editing the batch snapshot
    // must not silently change the interactive collage page's parameters.
    const session = new ProjectSession();
    session.setRecipe('collage', { ...defaultCollageRecipe(), paper: 'A3', margin: 200 });
    session.setRecipe('batch', { ...defaultCollageRecipe(), paper: 'B5', margin: 10 });

    expect(session.state('collage').recipe.paper).toBe('A3');
    expect(session.state('collage').recipe.margin).toBe(200);
    expect(session.state('batch').recipe.paper).toBe('B5');
    expect(session.state('batch').recipe.margin).toBe(10);
  });

  it('notifies subscribers on every patch and stops after unsubscribe', () => {
    const session = new ProjectSession();
    let calls = 0;
    const unsubscribe = session.subscribe(() => {
      calls += 1;
    });
    session.setOutputGrant('sort', grant('out', 'output'));
    expect(calls).toBe(1);
    unsubscribe();
    session.setOutputGrant('sort', grant('out-2', 'output'));
    expect(calls).toBe(1);
  });
});

describe('recipeParams', () => {
  it('sends exactly the field names plans.buildImposition expects', () => {
    const params = recipeParams(defaultCollageRecipe());
    expect(params['paper']).toBe('A4');
    expect(params['orientation']).toBe('landscape');
    expect(params['readingDirection']).toBe('japanese');
    expect(params['baseMode']).toBe('自然顺序');
    expect(params['printOrder']).toBe('正常顺序');
    expect(params['margin']).toBe(80);
    expect(params['spacing']).toBe(60);
    expect(params['pageFontSize']).toBe(40);
    expect(params['dpi']).toBe(300);
    expect(params['sheetsPerGroup']).toBe(4);
    expect(params['fillBlank']).toBe(true);
    expect(params['showPageNumbers']).toBe(true);
    expect(params['showGuides']).toBe(false);
    // camelCase on the wire: the C++ side reads pageFontSize, not page_font_size.
    expect(Object.keys(params)).toContain('pageFontSize');
    expect(Object.keys(params)).not.toContain('page_font_size');
  });

  it('returns a fresh object each call, so mutating it cannot corrupt the session', () => {
    const recipe = defaultCollageRecipe();
    const first = recipeParams(recipe);
    first['margin'] = 999;
    expect(recipeParams(recipe)['margin']).toBe(80);
    expect(recipe.margin).toBe(80);
  });
});
