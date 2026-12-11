<script lang="ts">
  import { untrack } from 'svelte';
  import PageHeader from '../components/PageHeader.svelte';
  import { describeError, type DirectoryGrant, type HostClient, type ScannedAsset } from '../lib/hostClient';
  import type { ProjectSession } from '../lib/session';
  import { scanOutputSequence } from './outputSequence';
  import { observeOriginalSource, publishOriginalScan, useSequenceInCollage } from './originalSource';

  let { client, session }: { client: HostClient | null; session: ProjectSession } = $props();
  const saved = session.state('split');
  const teardown = { cancelled: false };
  $effect(() => () => { teardown.cancelled = true; });

  let inputGrant = $state(saved.inputGrant);
  let sourceName = $state(saved.inputGrant?.path ?? '');
  let outputGrant = $state(saved.outputGrant);
  let produced = $state<{ grant: DirectoryGrant; paths: string[]; parts: Map<string, 'left' | 'right'> } | null>(null);
  let assets = $state(saved.assets);
  let rawAssets = $state<Map<string, ScannedAsset> | null>(null);
  let loadingPolicy = $state(false);
  let direction = $state<'japanese' | 'chinese'>(saved.recipe.readingDirection);
  let batchCompatible = $state(false);
  let inspectedPath = $state('');
  let thumb = $state('');
  let previewError = $state('');
  let generation = $state(0);
  let status = $state('');
  let busy = $state(false);
  let progress = $state('');

  const effective = $derived(batchCompatible ? 'japanese' : direction);
  const splitAssets = $derived(batchCompatible && rawAssets ? assets.map((asset) => rawAssets?.get(asset.path) ?? asset) : assets);
  const plan = $derived(splitAssets.map((asset) => {
    if (!asset.landscape) return { asset, mid: 0, left: '', right: '', outputs: [asset.name] };
    const dot = asset.name.lastIndexOf('.');
    const stem = dot > 0 ? asset.name.slice(0, dot) : asset.name;
    const ext = dot > 0 ? asset.name.slice(dot).toLowerCase() : '';
    const format = ext === '.jpg' || ext === '.jpeg' ? ext : '.png';
    const first = `${stem}_01${format}`;
    const second = `${stem}_02${format}`;
    return {
      asset, mid: Math.floor(asset.width / 2),
      left: effective === 'japanese' ? first : second,
      right: effective === 'japanese' ? second : first,
      outputs: [first, second],
    };
  }));
  const splitCount = $derived(plan.filter((row) => row.mid > 0).length);
  const copyCount = $derived(plan.length - splitCount);
  const names = $derived(plan.flatMap((row) => row.outputs));
  const collision = $derived.by(() => {
    const used = new Set<string>();
    for (const name of names) {
      const key = name.toLowerCase();
      if (used.has(key)) return name;
      used.add(key);
    }
    return '';
  });
  const inspected = $derived(plan.find((row) => row.asset.path === inspectedPath) ??
    plan.find((row) => row.mid > 0) ?? plan[0]);

  $effect(() => untrack(() => observeOriginalSource(session, (source, replaced) => {
    const refresh = replaced || inputGrant?.grantId !== source.grant?.grantId;
    inputGrant = source.grant;
    sourceName = source.name;
    assets = source.assets;
    if (replaced) {
      inspectedPath = '';
      produced = null;
      status = '';
    }
    if (refresh) {
      generation += 1;
      rawAssets = null;
      if (batchCompatible) void changePolicy(Boolean(inputGrant));
    }
    session.patch('split', { inputGrant, assets, skipped: source.skipped });
  })));

  $effect(() => {
    const path = inspected?.asset.path;
    const fileId = inspected?.asset.fileId;
    const host = client;
    const applyExif = !batchCompatible;
    void generation;
    thumb = '';
    previewError = '';
    if (!path || !host) return;
    let active = true;
    void host.requestThumbnail(path, 1400, applyExif, fileId).then((preview) => {
      if (active) thumb = preview.thumbnailUrl;
    }).catch((error) => {
      if (active) previewError = describeError(error);
    });
    return () => { active = false; };
  });

  async function pickInput(): Promise<void> {
    if (client === null) return;
    busy = true;
    try {
      const grant = (await client.pickDirectory('input')).find((entry) => entry.purpose === 'input');
      if (grant) {
        const result = await client.scan(grant.grantId, 'split', true);
        publishOriginalScan(session, grant, result);
        status = result.skipped.length ? `跳过 ${result.skipped.length} 个无法读取的文件` : '';
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function changePolicy(compatible: boolean): Promise<void> {
    const grant = inputGrant;
    if (!compatible || !grant || !client) {
      batchCompatible = false;
      loadingPolicy = false;
      return;
    }
    loadingPolicy = true;
    try {
      const result = await client.scan(grant.grantId, 'split', true, false);
      if (inputGrant?.grantId !== grant.grantId) return;
      const dimensions = new Map(result.assets.map((asset) => [asset.path, asset]));
      if (assets.some((asset) => !dimensions.has(asset.path))) {
        throw new Error('有原稿无法按旧版分割策略读取。');
      }
      rawAssets = dimensions;
      batchCompatible = true;
    } catch (error) {
      if (inputGrant?.grantId !== grant.grantId) return;
      batchCompatible = false;
      status = describeError(error);
    } finally {
      if (inputGrant?.grantId === grant.grantId) loadingPolicy = false;
    }
  }

  async function pickOutput(): Promise<void> {
    if (client === null) return;
    busy = true;
    try {
      const grant = (await client.pickDirectory('output')).find((entry) => entry.purpose === 'output');
      if (grant) {
        outputGrant = grant;
        session.setOutputGrant('split', grant);
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function start(): Promise<void> {
    const grant = outputGrant;
    if (client === null || !grant || collision || loadingPolicy) return;
    const submittedGeneration = generation;
    const parts = new Map<string, 'left' | 'right'>();
    for (const row of plan) {
      if (row.mid === 0) continue;
      parts.set(row.left.toLowerCase(), 'left');
      parts.set(row.right.toLowerCase(), 'right');
    }
    busy = true;
    produced = null;
    status = '正在分割…';
    try {
      const accepted = await client.startJob('splitImages', {
        outputGrantId: grant.grantId, direction, batchCompatible,
        items: splitAssets.map(({ path, width, height }) => ({ path, width, height })),
      });
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        onProgress: (job) => { progress = `正在处理 ${job.completed} / ${job.total ?? assets.length}`; },
      });
      if (submittedGeneration !== generation) return;
      if (info.state === 'succeeded') {
        const paths = info.producedPaths ?? [];
        if (paths.length) produced = { grant, paths, parts };
        status = `分割完成，已输出 ${paths.length} 张图片`;
      } else {
        status = info.state === 'cancelled' ? '已取消分割。' :
          `分割${info.state === 'partial' ? '部分完成' : '失败'}，${info.error?.message ?? '请检查输出目录'}`;
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
      progress = '';
    }
  }

  async function useInCollage(): Promise<void> {
    if (client === null || produced === null) return;
    busy = true;
    try {
      const output = produced;
      const assets = await scanOutputSequence(client, output.grant, output.paths);
      if (produced !== output) return;
      const marked = assets.map((asset) => ({ ...asset, splitPart: output.parts.get(asset.name.toLowerCase()) }));
      useSequenceInCollage(session, output.grant, marked);
      session.navigate('collage');
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }
</script>

<div class="workspace-page split">
  <PageHeader index="03" latin="SPLIT" title="自动分割" subtitle="横向跨页沿中线切分；竖版与方图原样复制。">
    {#snippet actions()}
      <button onclick={pickInput} disabled={busy}>选择原稿目录</button>
      <button class="primary" onclick={start} disabled={busy || loadingPolicy || !assets.length || !!collision || !outputGrant}>开始分割</button>
    {/snippet}
    {#snippet meta()}
      <span>{assets.length} 张原稿</span>{#if sourceName}<span class="path muted" title={sourceName}>{sourceName}</span>{/if}
    {/snippet}
  </PageHeader>

  <div class="body workspace-layout">
    <section class="stage workspace-pane" aria-label="分割预览">
      <header class="bar"><strong>分割预览</strong><span class="muted num">原稿 {assets.length} · 切分 {splitCount} · 复制 {copyCount} · 输出 {names.length}</span></header>
      {#if inspected}
        {@const row = inspected}
        <div class="stage-body scroll">
          <div class="preview">
            <div class="preview-info"><strong>{row.asset.name}</strong><span class="num">{row.asset.width} × {row.asset.height} px</span></div>
            {#if thumb}
              <figure style:max-width={`min(100%, ${300 * row.asset.width / row.asset.height}px)`}>
                <img src={thumb} alt={row.asset.name} />
                {#if row.mid > 0}
                  <span class="cut" style:left={`${100 * row.mid / row.asset.width}%`}></span>
                {/if}
              </figure>
            {:else}
              <div class="preview-empty">{previewError || '正在加载原稿…'}</div>
            {/if}
            {#if row.mid > 0}
              <div class="parts" style:grid-template-columns={`${row.mid}fr ${row.asset.width - row.mid}fr`}>
                <div><span>左半 · {row.mid} px</span><strong class="mono">{row.left}</strong></div>
                <div><span>右半 · {row.asset.width - row.mid} px</span><strong class="mono">{row.right}</strong></div>
              </div>
            {:else}
              <div class="parts"><div><span>原样复制</span><strong class="mono">{row.asset.name}</strong></div></div>
            {/if}
          </div>
          <div class="list">
            {#each plan as entry (entry.asset.path)}
              <button class="list-row" class:current={row.asset.path === entry.asset.path}
                aria-pressed={row.asset.path === entry.asset.path} onclick={() => { inspectedPath = entry.asset.path; }}>
                <span class="path mono" title={entry.asset.name}>{entry.asset.name}</span>
                <span class="muted">{entry.mid > 0 ? '分割两张' : '复制一张'}</span>
                <span class="path mono" title={entry.outputs.join(' · ')}>{entry.outputs.join(' · ')}</span>
              </button>
            {/each}
          </div>
        </div>
      {:else}
        <div class="empty"><strong>尚未扫描原稿</strong><span>选择原稿目录后，第一张跨页会自动显示。</span></div>
      {/if}
      <footer class="bar">
        <span class="path muted" title={sourceName}>{sourceName}</span>
        <span role="status">{progress || status}</span>
      </footer>
    </section>

    <aside class="settings inspector-pane" aria-label="分割设置">
      <header class="bar"><strong>分割设置</strong></header>
      <div class="fields scroll">
        <label class="field"><span class="label">命名方向</span>
          <select bind:value={direction} disabled={batchCompatible || busy}>
            <option value="japanese">日漫 · 左半排在前</option>
            <option value="chinese">国漫 · 右半排在前</option>
          </select>
        </label>
        <label class="check">
          <input type="checkbox" checked={batchCompatible} disabled={busy || loadingPolicy || !inputGrant}
            onchange={(event) => void changePolicy(event.currentTarget.checked)} />
          兼容旧版批处理分割
        </label>
        {#if batchCompatible}<p class="muted">按文件像素方向分割，左半编号 _01。</p>{:else}<p class="muted">先按 EXIF 方向转正，再按中线分割。</p>{/if}
        <p class="muted">JPEG 跨页输出为 JPEG，其余跨页输出为 PNG。</p>
        <div class="output">
          <button onclick={pickOutput} disabled={busy}>选择输出目录</button>
          {#if outputGrant}<span class="muted destination" title={outputGrant.path}>{outputGrant.path}</span>{/if}
          {#if produced}<button class="primary" onclick={useInCollage} disabled={busy}>用本次输出做漫画拼贴 →</button>{/if}
          {#if collision}<p class="dangerline">输出名 {collision} 重复。</p>{/if}
        </div>
      </div>
    </aside>
  </div>
</div>

<style>
  .split { display: flex; flex-direction: column; height: 100%; min-height: 0; padding-inline: var(--ccs-main-pad); }
  .body { display: grid; grid-template-columns: minmax(0, 1fr) 266px; gap: 18px; flex: 1; min-height: 0; }
  .stage, .settings { display: flex; flex-direction: column; min-width: 0; min-height: 0; border: 1px solid var(--ccs-border); background: var(--ccs-panel); }
  .bar { display: flex; justify-content: space-between; align-items: center; gap: 10px; min-height: 44px; padding: 8px 16px; border-bottom: 1px solid var(--ccs-border); }
  footer.bar { margin-top: auto; border-bottom: 0; border-top: 1px solid var(--ccs-border); font-size: 11px; }
  .stage-body { flex: 1; min-height: 0; }
  .preview { padding: 14px 18px 18px; background: var(--ccs-canvas); }
  .preview-info { display: flex; justify-content: space-between; gap: 10px; font-size: 11px; }
  figure { position: relative; width: fit-content; margin: 16px auto 0; line-height: 0; background: #fff; box-shadow: 0 5px 20px #0002; }
  figure img { display: block; max-width: 100%; max-height: 300px; }
  .cut { position: absolute; top: 0; bottom: 0; border-left: 2px dashed var(--ccs-accent); }
  .preview-empty { display: grid; place-items: center; min-height: 140px; color: var(--ccs-muted); }
  .parts { display: grid; margin: 12px auto 0; gap: 8px; max-width: 540px; }
  .parts div { display: grid; gap: 4px; padding: 7px 10px; min-width: 0; text-align: center; background: var(--ccs-panel); border: 1px solid var(--ccs-border); }
  .parts span { font-size: 10px; color: var(--ccs-muted); }
  .parts strong { font-size: 11px; overflow-wrap: anywhere; }
  .list-row { display: grid; grid-template-columns: minmax(0, 1fr) 76px minmax(0, 1.15fr); gap: 10px; width: 100%; height: auto; min-height: 34px; border-width: 0 0 1px; padding: 6px 14px; text-align: left; }
  .list-row.current { background: var(--ccs-accent-soft); color: var(--ccs-accent-ink); }
  .fields, .output { display: grid; align-content: start; gap: 12px; }
  .fields { padding: 16px; }
  .fields p { margin: 0; font-size: 11px; line-height: 1.6; }
  .output { margin-top: 4px; padding-top: 12px; border-top: 1px solid var(--ccs-border); }
  .destination { font-size: 11px; overflow-wrap: anywhere; }
  @media (max-width: 1000px) { .body { grid-template-columns: minmax(0, 1fr) 210px; gap: 12px; } }
</style>
