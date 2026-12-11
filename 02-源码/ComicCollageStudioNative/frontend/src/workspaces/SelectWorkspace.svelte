<script lang="ts">
  import { untrack } from 'svelte';
  import PageHeader from '../components/PageHeader.svelte';
  import { describeError, type HostClient, type ScannedAsset } from '../lib/hostClient';
  import type { ProjectSession } from '../lib/session';
  import VisibleThumbnail from './VisibleThumbnail.svelte';
  import { observeOriginalSource, publishOriginalScan } from './originalSource';

  let { client, session }: { client: HostClient | null; session: ProjectSession } = $props();

  const saved = session.state('select');
  const teardown = { cancelled: false };
  $effect(() => () => { teardown.cancelled = true; });

  let inputGrant = $state(saved.inputGrant);
  let outputGrant = $state(saved.outputGrant);
  let assets = $state(saved.assets);
  let restoredPath = $state('');
  let selected = $state(saved.selected);
  let selectedOnly = $state(false);
  let rangeAnchor = $state('');
  let tileSize = $state(148);
  let busy = $state(false);
  let status = $state('');
  let progress = $state('');
  let generation = $state(0);
  let zoomed = $state<ScannedAsset | null>(null);
  let dialog = $state<HTMLDialogElement>();

  const selectable = $derived(assets.filter((asset) => !asset.landscape));
  const landscapeCount = $derived(assets.length - selectable.length);
  const badges = $derived(new Map(selected.map((path, index) => [path, index + 1])));
  const shown = $derived(selectedOnly ? assets.filter((asset) => badges.has(asset.path)) : assets);

  $effect(() => untrack(() => observeOriginalSource(session, (source, replaced) => {
    const refresh = replaced || inputGrant?.grantId !== source.grant?.grantId;
    inputGrant = source.grant;
    restoredPath = source.grant ? '' : source.name;
    assets = [...new Map(source.assets.map((asset) => [asset.path, asset])).values()];
    const eligible = new Set(assets.filter((asset) => !asset.landscape).map((asset) => asset.path));
    selected = [...new Set(replaced ? source.restoredSelection : selected)].filter((path) => eligible.has(path));
    if (replaced) {
      selectedOnly = false;
      rangeAnchor = '';
      status = '';
    }
    if (!eligible.has(rangeAnchor)) rangeAnchor = '';
    if (refresh) generation += 1;
    session.patch('select', { inputGrant, assets, skipped: source.skipped, selected });
  })));

  function outputName(asset: ScannedAsset): string {
    if (!badges.has(asset.path) || asset.landscape) return asset.name;
    const dot = asset.name.lastIndexOf('.');
    return dot <= 0 ? `${asset.name}_00` : `${asset.name.slice(0, dot)}_00${asset.name.slice(dot)}`;
  }

  const collision = $derived.by(() => {
    const names = new Set<string>();
    for (const asset of assets) {
      const output = outputName(asset);
      const key = output.toLowerCase();
      if (names.has(key)) return output;
      names.add(key);
    }
    return '';
  });

  function setSelection(paths: string[]): void {
    selected = paths;
    session.setSelected('select', paths);
  }

  function toggle(asset: ScannedAsset, range: boolean): void {
    if (asset.landscape) return;
    if (range && rangeAnchor) {
      const start = assets.findIndex((item) => item.path === rangeAnchor);
      const end = assets.findIndex((item) => item.path === asset.path);
      if (start >= 0 && end >= 0) {
        const paths = assets.slice(Math.min(start, end), Math.max(start, end) + 1)
          .filter((item) => !item.landscape && !badges.has(item.path)).map((item) => item.path);
        if (start > end) paths.reverse();
        setSelection([...selected, ...paths]);
        return;
      }
    }
    rangeAnchor = asset.path;
    setSelection(badges.has(asset.path) ? selected.filter((path) => path !== asset.path) : [...selected, asset.path]);
  }

  function openZoom(asset: ScannedAsset): void {
    zoomed = asset;
    dialog?.showModal();
  }

  async function pickInput(): Promise<void> {
    if (client === null) return;
    busy = true;
    try {
      const grant = (await client.pickDirectory('input')).find((entry) => entry.purpose === 'input');
      if (!grant) return;
      const result = await client.scan(grant.grantId, 'select', true);
      publishOriginalScan(session, grant, result);
      status = result.skipped.length ? `跳过 ${result.skipped.length} 个无法读取的文件` : '';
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
      const grant = (await client.pickDirectory('output')).find((entry) => entry.purpose === 'output');
      if (grant) {
        outputGrant = grant;
        session.setOutputGrant('select', grant);
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function exportNow(): Promise<void> {
    if (client === null || outputGrant === null || collision) return;
    busy = true;
    status = '正在复制图片…';
    try {
      const accepted = await client.startJob('exportSelection', {
        outputGrantId: outputGrant.grantId,
        items: assets.map((asset) => ({
          path: asset.path,
          name: asset.name,
          landscape: asset.landscape,
          selected: badges.has(asset.path),
        })),
      });
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        onProgress: (job) => { progress = `正在复制 ${job.completed} / ${job.total ?? assets.length}`; },
      });
      status = info.state === 'succeeded' ? `已复制 ${info.producedPaths?.length ?? 0} 张图片，${selected.length} 张追加 _00` :
        info.state === 'cancelled' ? '已取消复制。' : `导出${info.state === 'partial' ? '部分完成' : '失败'}，${info.error?.message ?? '请检查输出目录'}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
      progress = '';
    }
  }
</script>

<div class="workspace-page select">
  <PageHeader index="02" latin="SELECTION" title="图片选取" subtitle="复制全部图片，为选中的竖版或方图追加 _00。">
    {#snippet actions()}
      <button onclick={pickInput} disabled={busy}>选择原稿目录</button>
      <button onclick={pickOutput} disabled={busy}>选择输出目录</button>
      <button class="primary" onclick={exportNow} disabled={busy || !assets.length || !!collision || !outputGrant}>导出结果 →</button>
    {/snippet}
    {#snippet meta()}
      <span>{assets.length} 张原稿</span>{#if inputGrant || restoredPath}<span class="path muted" title={inputGrant?.path ?? restoredPath}>{inputGrant?.path ?? restoredPath}</span>{/if}
    {/snippet}
  </PageHeader>

  <section class="stage workspace-pane" aria-label="选择原稿">
    <header class="toolbar">
      <strong>选择原稿</strong>
      <div class="row tight">
        <button class="mini" aria-pressed={selectedOnly} onclick={() => { selectedOnly = !selectedOnly; }}>只看已选</button>
        <button class="mini" onclick={() => setSelection([...selected, ...selectable.filter((asset) => !badges.has(asset.path)).map((asset) => asset.path)])}
          disabled={busy || selectable.length === selected.length}>选择全部</button>
        <button class="mini" onclick={() => { setSelection([]); rangeAnchor = ''; }} disabled={busy || !selected.length}>清空勾选</button>
      </div>
    </header>
    <div class="summary">
      <span>全部原稿 <b>{assets.length}</b></span>
      <span class="muted">横版 {landscapeCount} · 已选 {selected.length}</span>
      <label class="tile-setting"><span>缩略图</span><input type="range" min="112" max="240" step="4" bind:value={tileSize} /></label>
    </div>
    {#if collision}
      <p class="dangerline">输出名 <span class="mono">{collision}</span> 重复。请调整选择后导出。</p>
    {/if}
    {#if !assets.length}
      <div class="empty"><strong>尚未扫描原稿</strong><span>选择原稿目录后，这里会显示图片。</span></div>
    {:else if !shown.length}
      <div class="empty"><strong>尚未选择图片</strong><button onclick={() => { selectedOnly = false; }}>查看全部原稿</button></div>
    {:else}
      <div class="grid scroll" style:grid-template-columns={`repeat(auto-fill, minmax(min(${tileSize}px, 100%), 1fr))`}>
        {#each shown as asset (asset.path)}
          {@const badge = badges.get(asset.path)}
          <button class="tile" class:chosen={badge !== undefined} class:landscape={asset.landscape}
            aria-pressed={badge !== undefined} aria-label={`${asset.name}${asset.landscape ? '，横版' : ''}`}
            title={asset.landscape ? `${asset.name}，横版保持原名` : asset.name} disabled={busy}
            onclick={(event) => toggle(asset, event.shiftKey)}
            onkeydown={(event) => {
              if (event.code === 'Space') {
                event.preventDefault();
                if (!event.repeat) openZoom(asset);
              }
            }}>
            <span class="art">
              <VisibleThumbnail {client} path={asset.path} fileId={asset.fileId} edge={320} {generation} />
              {#if !asset.landscape}<span class="checkmark">{badge ?? ''}</span>{/if}
            </span>
            <span class="caption mono" title={asset.name}>{asset.name}</span>
            <small class="caption" title={outputName(asset)}>{asset.landscape ? '横版 · 保持原名' : badge ? outputName(asset) : '原始图片'}</small>
          </button>
        {/each}
      </div>
    {/if}
    <footer>
      <span class="path" title={outputGrant?.path ?? inputGrant?.path ?? ''}>{outputGrant ? `输出 ${outputGrant.path}` : inputGrant?.path ?? ''}</span>
      <span role="status">{progress || status || 'Shift 选取范围 · 空格放大当前图片'}</span>
    </footer>
  </section>
</div>

<dialog bind:this={dialog} onclose={() => { zoomed = null; }}>
  {#if zoomed}
    <div class="lightbox-bar">
      <span class="path mono">{zoomed.name} · {zoomed.width} × {zoomed.height}</span>
      <form method="dialog"><button aria-label="关闭图片预览">关闭</button></form>
    </div>
    <div class="large-art"><VisibleThumbnail {client} path={zoomed.path} fileId={zoomed.fileId} edge={1600} alt={zoomed.name} /></div>
  {/if}
</dialog>

<style>
  .select { display: flex; flex-direction: column; height: 100%; min-height: 0; padding-inline: var(--ccs-main-pad); }
  .stage { display: flex; flex-direction: column; min-height: 0; flex: 1; border: 1px solid var(--ccs-border); background: var(--ccs-panel); }
  .toolbar, .summary, footer { display: flex; align-items: center; gap: 18px; padding: 8px 18px; min-height: 44px; border-bottom: 1px solid var(--ccs-border); }
  .toolbar { justify-content: space-between; }
  .toolbar [aria-pressed="true"] { background: var(--ccs-accent-soft); border-color: var(--ccs-accent); }
  .summary { font-size: 12px; margin: 0 18px; padding-inline: 0; }
  .summary b { font-family: var(--ccs-mono); margin-left: 6px; }
  .tile-setting { display: flex; align-items: center; gap: 8px; margin-left: auto; white-space: nowrap; font-size: 11px; }
  .tile-setting input { width: 100px; }
  .grid { display: grid; flex: 1; min-height: 0; align-content: start; gap: 20px 14px; padding: 18px; }
  .tile { display: flex; flex-direction: column; gap: 0; align-items: stretch; text-align: left; height: auto; min-width: 0; padding: 0; background: transparent; border-color: transparent; }
  .art { display: block; position: relative; width: 100%; aspect-ratio: .71; min-height: 0; background: var(--ccs-canvas); padding: 7px; border: 1px solid var(--ccs-border); }
  .tile:hover .art, .tile.chosen .art { border-color: var(--ccs-accent); }
  .tile.chosen .art { box-shadow: inset 0 0 0 1px var(--ccs-accent); }
  .tile:focus-visible { outline: 2px solid var(--ccs-accent); outline-offset: 2px; }
  .checkmark { position: absolute; right: 7px; top: 7px; min-width: 18px; height: 18px; padding-inline: 3px; border: 1px solid var(--ccs-border-strong); font: 10px/16px var(--ccs-mono); text-align: center; background: var(--ccs-panel); }
  .chosen .checkmark { background: var(--ccs-accent); color: #fff; border-color: var(--ccs-accent); }
  .caption { display: block; max-width: 100%; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; padding-top: 5px; }
  small.caption { padding-top: 1px; color: var(--ccs-muted); }
  .chosen small.caption { color: var(--ccs-accent-ink); }
  footer { margin-top: auto; border-bottom: 0; border-top: 1px solid var(--ccs-border); justify-content: space-between; color: var(--ccs-muted); font-size: 11px; }
  footer [role="status"] { text-align: right; }
  .dangerline { margin: 10px 18px 0; }
  dialog { width: min(680px, 90vw); max-height: 90vh; padding: 0; color: var(--ccs-text); background: var(--ccs-panel); border: 1px solid var(--ccs-border); }
  dialog::backdrop { background: #12140ece; }
  .lightbox-bar { display: flex; justify-content: space-between; gap: 12px; align-items: center; padding: 10px 14px; border-bottom: 1px solid var(--ccs-border); }
  .large-art { height: 74vh; padding: 12px; background: var(--ccs-canvas); }
</style>
