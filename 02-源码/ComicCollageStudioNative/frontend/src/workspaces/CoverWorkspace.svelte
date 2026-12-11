<script lang="ts">
  import PageHeader from '../components/PageHeader.svelte';
  import {
    describeError, type CoverPreview, type CoverRect, type CoverRegionKey as Region, type FileGrant, type HostClient,
  } from '../lib/hostClient';
  import { baseName, type ProjectSession } from '../lib/session';

  let { client, session }: { client: HostClient | null; session: ProjectSession } = $props();
  const saved = session.state('cover');
  const teardown = { cancelled: false };
  $effect(() => () => { teardown.cancelled = true; });

  const regionNames: Record<Region, string> = {
    leftFlap: '左勒口', leftCover: '封底', spine: '书脊', rightCover: '封面', rightFlap: '右勒口',
  };
  const papers = ['A3', 'A4', 'A5', 'B4', 'B5', '16开', '32开'];
  let canvasPaper = $state('A4');
  let bookPaper = $state('A4');
  let bookLandscape = $state(true);
  let showFlap = $state(true);
  let spineWidth = $state<number | undefined>(10);
  let dpi = $state<number | undefined>(300);
  let puzzleMode = $state(false);
  let doubleExport = $state(false);
  let cropMarks = $state(false);
  let showGuides = $state(true);
  let spineColor = $state('#a3a88c');
  let baseNameInput = $state('封面');
  let outputGrant = $state(saved.outputGrant);
  let regionFiles = $state<Partial<Record<Region, FileGrant>>>({});
  let currentRegion = $state<Region>('rightCover');
  let view = $state<'unfold' | 'canvas'>('unfold');
  let page = $state(0);
  let pageCount = $state(1);
  let preview = $state<CoverPreview | null>(null);
  let previewState = $state<'loading' | 'ready' | 'failed'>('loading');
  let previewError = $state('');
  let viewport = $state<HTMLDivElement>();
  let visible = $state(false);
  let refresh = $state(0);
  let busy = $state(false);
  let status = $state('');
  let progress = $state('');
  let produced = $state<string[]>([]);

  const validGeometry = $derived(dpi !== undefined && Number.isInteger(dpi) && dpi >= 72 && dpi <= 1200 &&
    spineWidth !== undefined && Number.isFinite(spineWidth) && spineWidth >= 0);
  const validName = $derived(baseNameInput.trim().length > 0 && !/[\\/:*?"<>|]/.test(baseNameInput));
  const common = $derived({
    canvasPaper, bookPaper, bookLandscape, showFlap, spineWidthMm: spineWidth, dpi, puzzleMode,
    doubleExport: puzzleMode && doubleExport,
    images: Object.fromEntries(Object.entries(regionFiles)
      .filter(([region]) => showFlap || (region !== 'leftFlap' && region !== 'rightFlap'))
      .map(([region, file]) => [region, file.fileId])),
  });

  $effect(() => {
    if (!viewport) return;
    const observer = new IntersectionObserver(([entry]) => { visible = entry?.isIntersecting ?? false; });
    observer.observe(viewport);
    return () => observer.disconnect();
  });

  $effect(() => {
    const host = client;
    const params = { ...common, spineColor, view, pageIndex: page, maxLongEdge: 1200 };
    void refresh;
    if (!host || !visible || !validGeometry) return;
    let active = true;
    previewState = 'loading';
    const timer = setTimeout(() => {
      void host.requestCoverPreview(params).then((answer) => {
        if (!active) return;
        preview = answer;
        pageCount = answer.pageCount;
        previewState = 'ready';
      }).catch((error) => {
        if (!active) return;
        previewState = 'failed';
        previewError = describeError(error);
      });
    }, 150);
    return () => { active = false; clearTimeout(timer); };
  });

  function rectStyle(rect: CoverRect, width: number, height: number): string {
    return `left:${rect.x * 100 / width}%;top:${rect.y * 100 / height}%;width:${rect.width * 100 / width}%;height:${rect.height * 100 / height}%`;
  }

  async function pickRegion(region: Region): Promise<void> {
    currentRegion = region;
    if (client === null) return;
    busy = true;
    try {
      const { file } = await client.pickFile('image', false);
      if (file) regionFiles = { ...regionFiles, [region]: file };
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  function clearRegion(): void {
    const next = { ...regionFiles };
    delete next[currentRegion];
    regionFiles = next;
  }

  async function pickOutput(): Promise<void> {
    if (client === null) return;
    busy = true;
    try {
      const grant = (await client.pickDirectory('output')).find((entry) => entry.purpose === 'output');
      if (grant) {
        outputGrant = grant;
        session.setOutputGrant('cover', grant);
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function exportArtefact(operation: 'exportCoverCanvas' | 'exportCoverUnfold' | 'exportCoverSizes'): Promise<void> {
    if (!client || !outputGrant || !validGeometry || !validName) return;
    busy = true;
    status = '正在导出…';
    produced = [];
    try {
      const accepted = await client.startJob(operation, {
        outputGrantId: outputGrant.grantId, ...common, spineColor, cropMarks,
        baseName: baseNameInput.trim(), format: 'png',
      });
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        onProgress: (job) => { progress = `正在导出 ${job.completed} / ${job.total ?? 1}`; },
      });
      produced = info.producedPaths ?? [];
      status = info.state === 'succeeded' ? `已生成 ${produced.length} 个文件` :
        info.state === 'cancelled' ? '已取消导出。' : `导出失败，${info.error?.message ?? '请检查输出目录'}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
      progress = '';
    }
  }
</script>

<div class="workspace-page cover">
  <PageHeader index="08" latin="COVER" title="封面生成" subtitle="在展开图上替换区域图片，核对印刷画布的裁切范围。">
    {#snippet actions()}
      <button onclick={pickOutput} disabled={busy}>选择输出目录</button>
      <button class="primary" onclick={() => exportArtefact('exportCoverCanvas')} disabled={busy || !outputGrant || !validGeometry || !validName}>导出画布封面 →</button>
    {/snippet}
    {#snippet meta()}
      <span>已指定 {Object.keys(regionFiles).length} 个区域</span>
      {#if preview}<span class="muted">{canvasPaper} 横向 · {dpi} DPI</span>{/if}
    {/snippet}
  </PageHeader>

  <div class="body workspace-layout">
    <section class="stage workspace-pane" aria-label="封面工作台">
      <header class="bar">
        <div class="tabs">
          <button aria-pressed={view === 'unfold'} onclick={() => { view = 'unfold'; }}>完整展开图</button>
          <button aria-pressed={view === 'canvas'} onclick={() => { view = 'canvas'; }}>画布预览</button>
        </div>
        {#if view === 'unfold'}<button class="mini" aria-pressed={showGuides} onclick={() => { showGuides = !showGuides; }}>裁切窗口</button>{/if}
      </header>
      <div class="viewport" bind:this={viewport}>
        {#if !validGeometry}
          <div class="empty"><strong>请检查封面参数</strong><span>书脊宽度不可小于 0，输出 DPI 为 72–1200 的整数。</span></div>
        {:else if previewState === 'ready' && preview}
          {@const geometry = preview.geometry}
          {@const layout = preview.unfoldLayout}
          <div class="bench">
            <div class="bench-caption mono">{view === 'unfold' ? '完整展开图' : `画布 ${page + 1} / ${pageCount}`}
              {#if view === 'unfold'} · {layout ? (layout.width * 25.4 / (dpi ?? 300)).toFixed(1) : geometry.totalWidthMm.toFixed(1)} × {layout ? (layout.height * 25.4 / (dpi ?? 300)).toFixed(1) : geometry.totalHeightMm.toFixed(1)} mm
              {:else} · {geometry.canvasWidthMm.toFixed(1)} × {geometry.canvasHeightMm.toFixed(1)} mm{/if}
            </div>
            <div class="ruler"></div>
            <div class="sheet" style:--image-ratio={preview.width / preview.height}>
              <img src={preview.previewUrl} alt={view === 'unfold' ? '完整封面展开图' : '封面打印画布'} />
              {#if view === 'unfold' && layout}
                {#each layout.regions as region, index (index)}
                  <button class="region" class:assigned={!!regionFiles[region.region]}
                    style={rectStyle(region, layout.width, layout.height)}
                    title={`${regionNames[region.region]} · ${regionFiles[region.region] ? baseName(regionFiles[region.region]?.path ?? '') : '选择图片'}`}
                    aria-label={`更换${regionNames[region.region]}图片`}
                    onclick={() => pickRegion(region.region)} disabled={busy}>
                    <span>{regionNames[region.region]}</span>
                  </button>
                {/each}
                {#if showGuides}
                  {#each layout.pageWindows[page] ?? [] as window, index (index)}
                    <span class="crop" style={rectStyle(window, layout.width, layout.height)}></span>
                  {/each}
                {/if}
              {/if}
            </div>
            {#if view === 'unfold' && showGuides}
              <p class="bench-caption muted">{preview.unfoldExceedsCanvas ? '虚线内为此画布保留部分' : '完整展开图落在画布内'}</p>
            {/if}
          </div>
        {:else if previewState === 'failed'}
          <div class="empty"><strong>预览失败</strong><span>{previewError}</span><button onclick={() => { refresh += 1; }}>重试</button></div>
        {:else}
          <div class="empty"><strong>{client ? '正在渲染封面…' : '连接工作室后显示封面预览'}</strong></div>
        {/if}
      </div>
      <footer class="bar">
        <div class="row tight">
          {#if view === 'unfold'}
            <label class="region-control">
              <span>区域</span>
              <select bind:value={currentRegion} disabled={busy}>
                {#each Object.entries(regionNames) as [key, label] (key)}
                  {#if showFlap || (key !== 'leftFlap' && key !== 'rightFlap')}<option value={key}>{label}</option>{/if}
                {/each}
              </select>
            </label>
            <button class="mini" onclick={() => pickRegion(currentRegion)} disabled={busy}>选择图片</button>
            {#if regionFiles[currentRegion]}<button class="mini" onclick={clearRegion} disabled={busy}>清除</button>{/if}
          {/if}
        </div>
        {#if pageCount > 1}
          <div class="row tight" aria-label="画布翻页">
            <button class="mini" disabled={page === 0} onclick={() => { page -= 1; }}>上一张</button>
            <span class="mono">{page + 1} / {pageCount}</span>
            <button class="mini" disabled={page === pageCount - 1} onclick={() => { page += 1; }}>下一张</button>
          </div>
        {/if}
      </footer>
    </section>

    <aside class="settings inspector-pane" aria-label="封面参数">
      <header class="bar"><strong>封面参数</strong></header>
      <div class="fields scroll">
        <section>
          <h3>纸张与封面</h3>
          <label class="field"><span class="label">画布纸张（横向）</span><select bind:value={canvasPaper} disabled={busy}>{#each papers as paper (paper)}<option>{paper}</option>{/each}</select></label>
          <label class="field"><span class="label">书籍纸张</span><select bind:value={bookPaper} disabled={busy}>{#each papers as paper (paper)}<option>{paper}</option>{/each}</select></label>
          <div class="row tight directions">
            <button aria-pressed={bookLandscape} disabled={busy} onclick={() => { bookLandscape = true; }}>横向</button>
            <button aria-pressed={!bookLandscape} disabled={busy} onclick={() => { bookLandscape = false; }}>竖向</button>
          </div>
          <label class="field"><span class="label">输出 DPI</span><input type="number" min="72" max="1200" bind:value={dpi} disabled={busy} /></label>
        </section>
        <section>
          <h3>区域设置</h3>
          <label class="field"><span class="label">书脊宽度 mm</span><input type="number" min="0" step=".5" bind:value={spineWidth} disabled={busy} /></label>
          <label class="field swatch"><span class="label">书脊颜色</span><input type="color" bind:value={spineColor} disabled={busy} /></label>
          <label class="check"><input type="checkbox" bind:checked={showFlap} disabled={busy} onchange={() => {
            if (!showFlap && (currentRegion === 'leftFlap' || currentRegion === 'rightFlap')) currentRegion = 'rightCover';
          }} />添加勒口</label>
          <label class="check"><input type="checkbox" bind:checked={puzzleMode} disabled={busy} onchange={() => { page = 0; }} />拼贴封面模式</label>
          {#if puzzleMode}<label class="check"><input type="checkbox" bind:checked={doubleExport} disabled={busy} onchange={() => { page = 0; }} />分两张画布导出</label>{/if}
          <label class="check"><input type="checkbox" bind:checked={cropMarks} disabled={busy} />将裁切线写入画布</label>
        </section>
        <section>
          <h3>导出封面</h3>
          <label class="field"><span class="label">文件名</span><input bind:value={baseNameInput} disabled={busy} /></label>
          {#if outputGrant}<span class="destination" title={outputGrant.path}>{outputGrant.path}</span>{/if}
          <button onclick={() => exportArtefact('exportCoverUnfold')} disabled={busy || !outputGrant || !validGeometry || !validName}>导出完整展开图</button>
          <button onclick={() => exportArtefact('exportCoverSizes')} disabled={busy || !outputGrant || !validGeometry || !validName}>导出尺寸信息</button>
          {#if preview?.sizesText}<details><summary>查看尺寸</summary><pre>{preview.sizesText}</pre></details>{/if}
          <span role="status" class="muted">{progress || status}</span>
          {#each produced as file (file)}<span class="destination mono" title={file}>{baseName(file)}</span>{/each}
        </section>
      </div>
    </aside>
  </div>
</div>

<style>
  .cover { display: flex; flex-direction: column; height: 100%; min-height: 0; padding-inline: var(--ccs-main-pad); }
  .body { min-height: 0; flex: 1; }
  .stage, .settings { display: flex; flex-direction: column; min-height: 0; }
  .bar { display: flex; justify-content: space-between; align-items: center; min-height: 44px; padding: 0 16px; gap: 10px; border-bottom: 1px solid var(--ccs-border); }
  footer.bar { border-bottom: 0; border-top: 1px solid var(--ccs-border); }
  .tabs { display: flex; height: 44px; gap: 12px; }
  .tabs button { height: 100%; padding: 0 7px; background: transparent; border: 0; border-bottom: 2px solid transparent; }
  .tabs button[aria-pressed="true"] { border-bottom-color: var(--ccs-text); }
  .viewport { display: grid; place-items: center; flex: 1; min-height: 0; overflow: hidden; background: var(--ccs-canvas); container-type: size; }
  .bench { display: grid; justify-items: center; align-content: center; width: 100%; gap: 10px; }
  .bench-caption { margin: 0; font-size: 11px; }
  .ruler { height: 9px; width: 76%; opacity: .55; background-image: repeating-linear-gradient(90deg, var(--ccs-border-strong) 0 1px, transparent 1px 10px); border-top: 1px solid var(--ccs-border-strong); }
  .sheet { position: relative; width: min(calc(100cqw - 54px), calc(max(80px, 100cqh - 112px) * var(--image-ratio))); aspect-ratio: var(--image-ratio); box-shadow: 0 7px 20px #0002; }
  .sheet img { display: block; width: 100%; height: 100%; }
  .region { position: absolute; display: grid; place-items: center; min-height: 0; padding: 0; overflow: hidden; border: 1px dashed #5555; border-radius: 0; background: transparent; color: #43453a; }
  .region span { max-width: 100%; background: #f6f4e9d9; padding: 2px 4px; overflow: hidden; font-size: 10px; }
  .region.assigned span { opacity: 0; }
  .region:hover, .region:focus-visible { z-index: 1; border: 2px solid var(--ccs-accent); background: #ad7c4525; }
  .region:hover span, .region:focus-visible span { opacity: 1; }
  .crop { position: absolute; z-index: 2; pointer-events: none; border: 2px dashed #97713e; box-shadow: inset 0 0 0 1px #ffffef; }
  .region-control { display: flex; align-items: center; gap: 6px; font-size: 11px; }
  .fields { padding: 0 16px 12px; }
  .fields section { display: grid; gap: 10px; padding: 14px 0; border-bottom: 1px solid var(--ccs-border); }
  .fields h3 { font-size: 12px; margin: 0; }
  .directions { display: grid; grid-template-columns: 1fr 1fr; }
  .directions button[aria-pressed="true"] { background: var(--ccs-accent-soft); border-color: var(--ccs-accent); }
  .swatch { flex-direction: row; justify-content: space-between; align-items: center; }
  input[type="color"] { width: 38px; height: 28px; padding: 2px; }
  .destination { overflow-wrap: anywhere; font-size: 11px; }
  pre { white-space: pre-wrap; font-family: var(--ccs-mono); font-size: 10px; }
</style>
