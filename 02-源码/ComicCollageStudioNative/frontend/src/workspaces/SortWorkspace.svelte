<script lang="ts">
  import { untrack } from 'svelte';
  import PageHeader from '../components/PageHeader.svelte';
  import VisibleThumbnail from './VisibleThumbnail.svelte';
  import { describeError, type HostClient, type ScannedAsset } from '../lib/hostClient';
  import type { ProjectSession } from '../lib/session';
  import { observeOriginalSource, publishOriginalScan, useSequenceInCollage } from './originalSource';
  import {
    exportFileName, mergeCheckExport, reorderBlock, shiftSelection, sortAutoOrder,
    type SortDirection, type SortField,
  } from './sortOrder';

  let { client, session }: { client: HostClient | null; session: ProjectSession } = $props();
  type Mode = 'auto' | 'drag' | 'check';
  const saved = session.state('sort');
  const teardown = { cancelled: false };
  $effect(() => () => { teardown.cancelled = true; });

  let inputGrant = $state(saved.inputGrant);
  let outputGrant = $state(saved.outputGrant);
  let assets = $state(saved.assets);
  let restoredPath = $state('');
  let skipped = $state(saved.skipped);
  let mode = $state<Mode>('auto');
  let selected = $state(saved.selected);
  let sortField = $state<SortField>('name');
  let sortDirection = $state<SortDirection>('asc');
  let manualOrder = $state<string[]>([]);
  let history = $state<string[][]>([]);
  let separate = $state(false);
  let digits = $state<number | undefined>(3);
  let startNumber = $state<number | undefined>(1);
  let busy = $state(false);
  let status = $state('');
  let progress = $state('');
  let generation = $state(0);
  let dragged = $state('');
  let dropTarget = $state('');
  let dropAfter = $state(false);

  const byId = $derived(new Map(assets.map((asset) => [assetId(asset), asset])));
  const selection = $derived(new Set(selected));
  const autoOrder = $derived(sortAutoOrder(assets.map((asset) => ({
    ...asset, id: assetId(asset), modifiedTicks: asset.modifiedTicks ?? 0,
    createdTicks: asset.createdTicks ?? 0,
  })), sortField, sortDirection).map((item) => item.id));
  const effectiveOrder = $derived(
    mode === 'drag' && manualOrder.length === assets.length ? manualOrder :
      mode === 'check' ? mergeCheckExport(selected, autoOrder) : autoOrder,
  );
  const separateGroups = $derived(mode === 'check' && separate && selected.length > 0);
  const validNumbering = $derived(digits !== undefined && Number.isInteger(digits) && digits >= 1 &&
    digits <= 6 && startNumber !== undefined && Number.isInteger(startNumber) &&
    startNumber >= 1 && startNumber + assets.length < 2147483647);

  function assetId(asset: ScannedAsset): string { return asset.projectAssetId ?? asset.path; }

  $effect(() => untrack(() => observeOriginalSource(session, (source, replaced) => {
    const refresh = replaced || source.grant?.grantId !== inputGrant?.grantId;
    inputGrant = source.grant;
    restoredPath = source.grant ? '' : source.name;
    assets = source.assets;
    skipped = source.skipped;
    manualOrder = source.assets.map(assetId);
    if (replaced) {
      const byPath = new Map(source.assets.map((asset) => [asset.path, assetId(asset)]));
      selected = [...new Set(source.restoredSelection.flatMap((path) => byPath.get(path) ?? []))];
      mode = source.grant && manualOrder.every((id, index) => id === autoOrder[index]) ? 'auto' : 'drag';
      history = [];
      status = '';
    } else {
      selected = selected.filter((id) => byId.has(id));
      history = history.filter((order) => order.length === assets.length && order.every((id) => byId.has(id)));
    }
    if (refresh) generation += 1;
    session.patch('sort', {
      inputGrant: source.grant, assets: source.assets, skipped: source.skipped,
      selected: selected.flatMap((id) => byId.get(id)?.path ?? []),
    });
  })));

  function orderedAssets(): ScannedAsset[] {
    return effectiveOrder.flatMap((id) => byId.get(id) ?? []);
  }

  function publishOrder(): void {
    const ordered = orderedAssets();
    const current = inputGrant ? session.getSourceInput()?.assets : session.state('sort').assets;
    if (!current || (current.length === ordered.length && ordered.every((asset, i) => {
      const prior = current[i];
      return prior && assetId(asset) === assetId(prior);
    }))) return;
    if (inputGrant) session.setSourceInput(inputGrant, ordered, skipped);
    else if (session.getRestoredProject()) session.patch('sort', { assets: ordered });
  }

  function changeMode(next: Mode): void {
    if (next === 'drag' && mode !== 'drag') manualOrder = [...effectiveOrder];
    mode = next;
    publishOrder();
  }

  function pickRow(path: string): void {
    selected = selection.has(path) ? selected.filter((id) => id !== path) : [...selected, path];
    session.setSelected('sort', selected.flatMap((id) => byId.get(id)?.path ?? []));
    if (mode === 'check') publishOrder();
  }

  function clearSelected(): void {
    selected = [];
    session.setSelected('sort', []);
    if (mode === 'check') publishOrder();
  }

  function outputName(path: string, index: number): string {
    if (!validNumbering) return '—';
    const name = byId.get(path)?.name ?? '';
    const extension = (name.match(/\.[^.]+$/)?.[0] ?? '').toLowerCase();
    const chosen = selection.has(path);
    const prefix = separateGroups ? (chosen ? '勾选图片/' : '未勾选图片/') : '';
    const offset = separateGroups && !chosen ? selected.length : 0;
    return prefix + exportFileName((startNumber ?? 1) + index - offset, digits ?? 3, extension);
  }

  function rememberOrder(next: string[]): void {
    if (next.every((path, index) => path === effectiveOrder[index])) return;
    history = [...history, [...effectiveOrder]];
    manualOrder = next;
    mode = 'drag';
    publishOrder();
  }

  function shift(delta: -1 | 1, path?: string): void {
    const items = path !== undefined && !selection.has(path) ? new Set([path]) : selection;
    rememberOrder(shiftSelection(effectiveOrder, items, delta));
  }

  function undo(): void {
    const previous = history.at(-1);
    if (!previous) return;
    manualOrder = previous;
    mode = 'drag';
    history = history.slice(0, -1);
    publishOrder();
  }

  function dragStart(event: DragEvent, path: string): void {
    dragged = path;
    event.dataTransfer?.setData('text/plain', path);
    if (event.dataTransfer) event.dataTransfer.effectAllowed = 'move';
  }

  function dragOver(event: DragEvent, path: string): void {
    if (!dragged || dragged === path || (selection.has(dragged) && selection.has(path))) return;
    event.preventDefault();
    const target = (event.currentTarget as HTMLElement).getBoundingClientRect();
    dropTarget = path;
    dropAfter = event.clientY > target.top + target.height / 2;
  }

  function clearDrag(): void {
    dragged = '';
    dropTarget = '';
  }

  function drop(event: DragEvent, path: string): void {
    event.preventDefault();
    if (dragged && dropTarget === path) {
      const items = selection.has(dragged) ? selection : new Set([dragged]);
      rememberOrder(reorderBlock(effectiveOrder, items, path, dropAfter));
    }
    clearDrag();
  }

  async function loadInput(grant: NonNullable<typeof inputGrant>): Promise<void> {
    if (client === null) return;
    const result = await client.scan(grant.grantId, 'sort', true);
    publishOriginalScan(session, grant, result);
    status = `已扫描 ${assets.length} 张图片` + (skipped.length ? `，跳过 ${skipped.length} 项` : '');
  }

  async function pickInput(): Promise<void> {
    if (client === null) return;
    busy = true;
    try {
      const grant = (await client.pickDirectory('input')).find((item) => item.purpose === 'input');
      if (grant) await loadInput(grant);
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function pickOutput(): Promise<void> {
    if (client === null) return;
    busy = true;
    try {
      const output = (await client.pickDirectory('output')).find((grant) => grant.purpose === 'output');
      if (output) {
        outputGrant = output;
        session.setOutputGrant('sort', output);
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  function openCollage(): void {
    useSequenceInCollage(session, inputGrant, orderedAssets(), skipped);
    session.navigate('collage');
  }

  async function exportNow(): Promise<void> {
    if (client === null || outputGrant === null || !validNumbering) return;
    busy = true;
    status = '正在复制编号副本…';
    try {
      const accepted = await client.startJob('exportOrder', {
        outputGrantId: outputGrant.grantId,
        orderedSources: (separateGroups ? selected : effectiveOrder).flatMap((id) => byId.get(id)?.path ?? []),
        unselectedSources: separateGroups ? effectiveOrder.filter((id) => !selection.has(id)).flatMap((id) => byId.get(id)?.path ?? []) : [],
        separateUnselected: separateGroups,
        digits, startNumber,
      });
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        onProgress: (job) => { progress = `${job.completed} / ${job.total ?? assets.length}`; },
      });
      status = info.state === 'succeeded' ? `已复制 ${info.producedPaths?.length ?? 0} 个编号文件` :
        info.state === 'cancelled' ? '已取消导出。' : `导出${info.state === 'partial' ? '部分完成' : '失败'}，${info.error?.message ?? '请检查输出目录'}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
      progress = '';
    }
  }
</script>

<div class="workspace-page sort">
  <PageHeader index="01" latin="SEQUENCE" title="排序命名" subtitle="调整原稿顺序，直接用于拼贴或另存编号副本。">
    {#snippet actions()}
      <button onclick={pickInput} disabled={busy}>选择原稿目录</button>
      <button class="primary" onclick={openCollage} disabled={busy || !assets.length}>用于漫画拼贴 →</button>
    {/snippet}
    {#snippet meta()}
      <span>{assets.length} 张原稿</span>{#if inputGrant || restoredPath}<span class="path muted" title={inputGrant?.path ?? restoredPath}>{inputGrant?.path ?? restoredPath}</span>{/if}
    {/snippet}
  </PageHeader>

  <div class="body workspace-layout">
    <section class="stage workspace-pane" aria-label="原稿顺序">
      <header class="toolbar">
        <strong>原稿顺序</strong>
        <div class="row tight">
          <button class="mini" onclick={() => shift(-1)} disabled={busy || !selected.length}>上移已选</button>
          <button class="mini" onclick={() => shift(1)} disabled={busy || !selected.length}>下移已选</button>
          <button class="mini" onclick={undo} disabled={busy || !history.length}>撤销调整</button>
        </div>
      </header>
      {#if selected.length}<div class="details"><span class="num">已选 {selected.length} 张</span></div>{/if}
      {#if assets.length === 0}
        <div class="empty"><strong>尚未扫描原稿</strong><span>选择原稿目录后可拖动任意一行，或勾选多行一起移动。</span></div>
      {:else}
        <div class="list scroll">
          <div class="list-head">
            <span></span><span>序号</span><span></span><span>原稿</span><span>输出名</span>
          </div>
          {#each effectiveOrder as path, index (path)}
            {@const asset = byId.get(path)}
            <!-- svelte-ignore a11y_no_static_element_interactions -->
            <div class="list-row" class:chosen={selection.has(path)} class:before={dropTarget === path && !dropAfter}
              class:after={dropTarget === path && dropAfter} draggable={!busy}
              ondragstart={(event) => dragStart(event, path)} ondragover={(event) => dragOver(event, path)}
              ondrop={(event) => drop(event, path)} ondragend={clearDrag}>
              <input type="checkbox" aria-label={`选取 ${asset?.name}`} disabled={busy} checked={selection.has(path)}
                onchange={() => pickRow(path)}
                onkeydown={(event) => {
                  if (event.altKey && (event.key === 'ArrowUp' || event.key === 'ArrowDown')) {
                    event.preventDefault();
                    shift(event.key === 'ArrowUp' ? -1 : 1, path);
                  }
                }} />
              <span class="mono muted">{String(index + 1).padStart(2, '0')}</span>
              <span class="preview">{#if asset}<VisibleThumbnail {client} path={asset.path} fileId={asset.fileId} edge={100} {generation} />{/if}</span>
              <span class="name" title={asset?.name}>{asset?.name}</span>
              <span class="name mono output" title={outputName(path, index)}>{outputName(path, index)}</span>
            </div>
          {/each}
        </div>
      {/if}
      <footer class="details" role="status">{progress || status}</footer>
    </section>

    <aside class="settings inspector-pane" aria-label="排序与编号">
      <header class="toolbar"><strong>排序与编号</strong></header>
      <div class="setting-fields scroll">
        <label class="field"><span class="label">排序方式</span>
          <select value={mode} onchange={(event) => changeMode(event.currentTarget.value as Mode)} disabled={busy}>
            <option value="auto">自动排序</option><option value="drag">手动顺序</option><option value="check">勾选顺序</option>
          </select>
        </label>
        {#if mode === 'auto'}
          <label class="field"><span class="label">排序依据</span>
            <select value={sortField} disabled={busy} onchange={(event) => {
              sortField = event.currentTarget.value as SortField;
              publishOrder();
            }}>
              <option value="name">文件名称</option><option value="size">文件大小</option><option value="type">文件类型</option>
              <option value="modified">修改日期</option><option value="created">创建日期</option>
            </select>
          </label>
          <label class="field"><span class="label">顺序</span>
            <select value={sortDirection} disabled={busy} onchange={(event) => {
              sortDirection = event.currentTarget.value as SortDirection;
              publishOrder();
            }}><option value="asc">正序</option><option value="desc">倒序</option></select>
          </label>
        {/if}
        {#if mode === 'check'}
          <label class="check"><input type="checkbox" bind:checked={separate} disabled={busy} />编号副本按勾选分目录</label>
        {/if}
        <button onclick={clearSelected} disabled={busy || !selected.length}>清空勾选</button>
        <section class="copies" aria-label="编号副本">
          <h3>编号副本</h3>
          <label class="field"><span class="label">编号位数</span><input type="number" min="1" max="6" bind:value={digits} disabled={busy} /></label>
          <label class="field"><span class="label">起始序号</span><input type="number" min="1" bind:value={startNumber} disabled={busy} /></label>
          <button onclick={pickOutput} disabled={busy}>选择输出目录</button>
          {#if outputGrant}<span class="destination" title={outputGrant.path}>{outputGrant.path}</span>{/if}
          <button onclick={exportNow} disabled={busy || !assets.length || !outputGrant || !validNumbering}>导出编号副本</button>
        </section>
      </div>
    </aside>
  </div>
</div>

<style>
  .sort { display: flex; flex-direction: column; height: 100%; min-height: 0; min-width: 0; padding-inline: var(--ccs-main-pad); }
  .body { display: grid; grid-template-columns: minmax(0, 1fr) 266px; gap: 18px; flex: 1; min-height: 0; }
  .stage, .settings { display: flex; flex-direction: column; min-width: 0; min-height: 0; border: 1px solid var(--ccs-border); background: var(--ccs-panel); }
  .toolbar, .details { display: flex; justify-content: space-between; align-items: center; gap: 12px; min-height: 44px; padding: 8px 16px; border-bottom: 1px solid var(--ccs-border); }
  .details { font-size: 11px; color: var(--ccs-muted); min-height: 35px; }
  .details .num { flex: none; }
  .list { flex: 1; min-height: 0; }
  .list-head, .list-row { display: grid; align-items: center; grid-template-columns: 26px 44px 52px minmax(0, 1.1fr) minmax(0, .9fr); gap: 10px; padding: 6px 16px; }
  .list-head { position: sticky; top: 0; z-index: 1; min-height: 35px; background: var(--ccs-panel); border-bottom: 1px solid var(--ccs-border); color: var(--ccs-muted); font-size: 11px; }
  .list-row { min-height: 57px; background: var(--ccs-panel-2); border-bottom: 1px solid var(--ccs-border-soft); cursor: grab; }
  .list-row.chosen { background: var(--ccs-accent-soft); }
  .list-row.before { box-shadow: inset 0 2px var(--ccs-accent); }
  .list-row.after { box-shadow: inset 0 -2px var(--ccs-accent); }
  .name { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .preview { display: block; width: 42px; height: 44px; padding: 2px; background: var(--ccs-canvas); }
  .output { color: var(--ccs-accent-ink); font-size: 11px; }
  footer.details { border-bottom: 0; border-top: 1px solid var(--ccs-border); }
  .setting-fields, .copies { display: grid; align-content: start; gap: 12px; }
  .setting-fields { padding: 16px; }
  .copies { margin-top: 6px; padding-top: 12px; border-top: 1px solid var(--ccs-border); }
  .copies h3 { margin: 0 0 2px; font-size: 12px; }
  .destination { font-size: 10px; overflow-wrap: anywhere; color: var(--ccs-muted); }
  @media (max-width: 1000px) { .body { grid-template-columns: minmax(0, 1fr) 210px; gap: 12px; } }
</style>
