<script lang="ts">
  /**
   * 工具箱 workspace: image ↔ PDF.
   *
   * Two independent flows, each with its own real native pickers, input, output, DPI and
   * result. They are presented as two flows rather than one shared form because they have
   * different inputs (a folder vs. a PDF file) and different limits:
   *
   *   * images → one PDF, where the FIRST image's DPI decides every page's physical size
   *     (legacy behaviour, deliberately not per-page);
   *   * PDF → PNG pages at a chosen DPI, named 001.png… in toolbox mode.
   */
  import Card from './Card.svelte';
  import PageHeader from '../components/PageHeader.svelte';
  import { HostClient, describeError, type ScannedAsset } from '../lib/hostClient';
  import { baseName, type ProjectSession } from '../lib/session';
  import { scanOutputSequence } from './outputSequence';
  import { useSequenceInCollage } from './originalSource';
  interface Props {
    client: HostClient | null;
    session: ProjectSession;
  }

  let { client, session }: Props = $props();

  const saved = session.state('toolbox');

  let status = $state('');
  let busy = $state(false);
  let progress = $state('');
  let conversion = $state<'toPdf' | 'toImages'>('toPdf');
  const teardown = { cancelled: false };

  $effect(() => {
    return () => {
      teardown.cancelled = true;
    };
  });

  // ---- images -> pdf
  let inputGrant = $state(saved.inputGrant);
  let images = $state<ScannedAsset[]>(saved.assets);
  let collageImages = $state<string[]>([]);
  let lastHandoff: ReturnType<ProjectSession['getPdfHandoff']> = null;
  const imagePaths = $derived(collageImages.length ? collageImages : images.map((asset) => asset.path));
  let pdfOutputGrant = $state(saved.outputGrant);
  let pdfName = $state('合并文档.pdf');
  let pdfResult = $state('');
  let pdfResultPath = $state('');
  let pdfWarnings = $state<string[]>([]);

  // ---- pdf -> images
  let pdfFileId = $state('');
  let pdfPath = $state('');
  let pdfDpi = $state(300);
  let pagesOutputGrant = $state(saved.quarantineGrant);
  let renderedGrant = $state<typeof saved.quarantineGrant>(null);
  let pageResult = $state<string[]>([]);
  let pageWarnings = $state<string[]>([]);

  $effect(() => {
    function receiveHandoff(): void {
      const handoff = session.getPdfHandoff();
      if (!handoff || handoff === lastHandoff) return;
      lastHandoff = handoff;
      conversion = 'toPdf';
      inputGrant = handoff.grant;
      collageImages = handoff.imagePaths;
      pdfResult = '';
      pdfResultPath = '';
      status = `已接收 ${handoff.imagePaths.length} 张拼贴画布，按导出顺序合并。`;
    }
    receiveHandoff();
    return session.subscribe(receiveHandoff);
  });

  async function pickImageFolder(): Promise<void> {
    conversion = 'toPdf';
    if (client === null) {
      status = '暂时无法访问文件，请重新打开应用。';
      return;
    }
    busy = true;
    status = '正在打开文件夹选择…';
    try {
      const grants = await client.pickDirectory('input');
      const input = grants.find((grant) => grant.purpose === 'input');
      if (input === undefined) {
        status = inputGrant === null ? '尚未选择图片目录。' : '已取消选择，保留原目录。';
        return;
      }
      inputGrant = input;
      session.setInputGrant('toolbox', input);
      images = [];
      collageImages = [];
      pdfResult = '';
      pdfResultPath = '';
      pdfWarnings = [];
      const result = await client.scan(input.grantId, 'sort', true);
      images = result.assets;
      session.setScan('toolbox', images, result.skipped);
      status =
        images.length === 0 ? '该目录没有可用的图片。' : `已读取 ${images.length} 张图片。`;
    } catch (error) {
      images = [];
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function pickPdfOutputFolder(): Promise<void> {
    if (client === null) {
      return;
    }
    busy = true;
    try {
      const grants = await client.pickDirectory('output');
      const output = grants.find((grant) => grant.purpose === 'output');
      if (output === undefined) {
        status = pdfOutputGrant === null ? '尚未选择 PDF 输出目录。' : '已取消选择，保留原目录。';
        return;
      }
      pdfOutputGrant = output;
      session.setOutputGrant('toolbox', output);
      status = `PDF 输出目录：${output.path}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function pickPdfFile(): Promise<void> {
    conversion = 'toImages';
    if (client === null) {
      return;
    }
    busy = true;
    try {
      const picked = await client.pickFile('pdf', false);
      if (picked.file === null) {
        status = pdfPath === '' ? '尚未选择 PDF 文件。' : '已取消选择，保留原文件。';
        return;
      }
      pdfFileId = picked.file.fileId;
      pdfPath = picked.file.path;
      pageResult = [];
      renderedGrant = null;
      pageWarnings = [];
      status = `PDF：${picked.file.path}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function pickPagesOutputFolder(): Promise<void> {
    if (client === null) {
      return;
    }
    busy = true;
    try {
      const grants = await client.pickDirectory('output');
      const output = grants.find((grant) => grant.purpose === 'output');
      if (output === undefined) {
        status = pagesOutputGrant === null ? '尚未选择图片输出目录。' : '已取消选择，保留原目录。';
        return;
      }
      pagesOutputGrant = output;
      session.setQuarantineGrant('toolbox', output);
      status = `图片输出目录：${output.path}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function imagesToPdf(): Promise<void> {
    if (client === null) {
      return;
    }
    if (imagePaths.length === 0) {
      status = '当前目录没有可用的图片。';
      return;
    }
    if (pdfOutputGrant === null) {
      status = '请先选择 PDF 输出目录。';
      return;
    }
    const name = pdfName.trim();
    if (!name || /[\\/:*?"<>|]/.test(name)) {
      status = '请输入有效的 PDF 文件名。';
      return;
    }
    busy = true;
    status = '正在生成 PDF…';
    progress = '';
    pdfWarnings = [];
    pdfResult = '';
    pdfResultPath = '';
    try {
      const accepted = await client.startJob('imagesToPdf', {
        images: imagePaths,
        outputGrantId: pdfOutputGrant.grantId,
        fileName: /\.pdf$/i.test(name) ? name : `${name}.pdf`,
        fallbackDpi: 72,
        mergeIntoTarget: true,
      });
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        onProgress: (snapshot) => {
          if (!teardown.cancelled) {
            progress =
              `生成中：${snapshot.completed}` +
              (snapshot.total !== null ? `/${snapshot.total}` : '');
          }
        },
      });
      pdfWarnings = info.warnings ?? [];
      if (info.state === 'succeeded') {
        pdfResult = info.producedPaths?.[0] ?? '';
        pdfResultPath = pdfResult ? `${pdfOutputGrant.path.replace(/[\\/]$/, '')}\\${pdfResult}` : '';
        status = `PDF 生成完成：${baseName(pdfResult)}`;
      } else {
        status =
          `PDF 生成${info.state === 'cancelled' ? '已取消' : info.state === 'partial' ? '部分完成' : '失败'}：` +
          (info.error?.message ?? '未知原因');
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
      progress = '';
    }
  }

  async function pdfToImages(): Promise<void> {
    if (client === null) {
      return;
    }
    if (pdfPath === '') {
      status = '请先选择 PDF 文件。';
      return;
    }
    if (pagesOutputGrant === null) {
      status = '请先选择图片输出目录。';
      return;
    }
    busy = true;
    status = `正在以 ${pdfDpi} DPI 渲染 PDF…`;
    progress = '';
    pageWarnings = [];
    pageResult = [];
    renderedGrant = null;
    try {
      const accepted = await client.startJob('pdfToImages', {
        ...(pdfFileId !== '' ? { pdfFileId } : { pdfPath }),
        outputGrantId: pagesOutputGrant.grantId,
        dpi: pdfDpi,
        stemPrefixed: false,
        mergeIntoTarget: true,
      });
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        onProgress: (snapshot) => {
          if (!teardown.cancelled) {
            progress =
              `渲染中：${snapshot.completed}` +
              (snapshot.total !== null ? `/${snapshot.total}` : '');
          }
        },
      });
      pageWarnings = info.warnings ?? [];
      if (info.state === 'succeeded') {
        pageResult = info.producedPaths ?? [];
        renderedGrant = pagesOutputGrant;
        status = `PDF 转图片完成：${pageResult.length} 页`;
      } else {
        status =
          `PDF 转图片${info.state === 'cancelled' ? '已取消' : info.state === 'partial' ? '部分完成' : '失败'}：` +
          (info.error?.message ?? '未知原因');
      }
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
      progress = '';
    }
  }

  function useGeneratedPdf(): void {
    conversion = 'toImages';
    pdfFileId = '';
    pdfPath = pdfResultPath;
    pageResult = [];
    renderedGrant = null;
    pageWarnings = [];
  }

  async function useRenderedPages(): Promise<void> {
    if (client === null || renderedGrant === null || !pageResult.length) return;
    busy = true;
    try {
      const assets = await scanOutputSequence(client, renderedGrant, pageResult);
      useSequenceInCollage(session, renderedGrant, assets);
      session.navigate('collage');
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }
</script>

<div class="toolbox">
  <PageHeader
    index="05"
    latin="UTILITIES"
    title="工具箱"
    subtitle="合并图片为 PDF，或按页导出 PNG 并用于拼贴。"
  >
    {#snippet actions()}
      {#if progress !== ''}<span class="mono muted">{progress}</span>{/if}
    {/snippet}
    {#snippet meta()}<span>图片与 PDF</span>{/snippet}
  </PageHeader>

  <div class="layout workspace-layout">
  <div class="body scroll">
    <div class="flows">
      <Card title="图片 → PDF" subtitle="页面物理尺寸由第一张图片的 DPI 决定。">
        <div class="flow-head">
          <button class="primary" onclick={pickImageFolder} disabled={busy}>
            选择图片文件夹
          </button>
          <span class="path" title={inputGrant?.path ?? ''}>
            {inputGrant === null ? '尚未选择图片目录' : inputGrant.path}
          </span>
        </div>

        <div class="readout">
          <span class="chip">已读取 {imagePaths.length} 张</span>
          {#if collageImages.length > 0}
            <span>拼贴导出顺序 · 首张 {baseName(collageImages[0] ?? '')}</span>
          {:else if images.length > 0 && images[0] !== undefined}
            <span class="num">
              第一张 {images[0].name} · {images[0].width}×{images[0].height}
            </span>
          {/if}
          <span class="muted">无有效 DPI 时按 72 换算</span>
        </div>

        <div class="row tight">
          <button
            class="accent"
            onclick={imagesToPdf}
            disabled={busy || imagePaths.length === 0 || pdfOutputGrant === null}
          >
            生成 PDF
          </button>
          {#if pdfResult !== ''}
            <span class="mono small" title={pdfResultPath}>{pdfResult}</span>
            <button class="mini" onclick={useGeneratedPdf} disabled={busy}>用于 PDF 转图片</button>
          {/if}
        </div>
        {#if imagePaths.length > 0}
          <details>
            <summary>查看输入图片顺序</summary>
            <ol class="file-list scroll">
              {#each imagePaths as path, index (index)}<li class="mono" title={path}>{baseName(path)}</li>{/each}
            </ol>
          </details>
        {/if}
        {#each pdfWarnings as warning, index (index)}<p class="warnline">{warning}</p>{/each}
      </Card>

      <Card title="PDF → 图片" subtitle="按所选 DPI 逐页渲染为 PNG，命名为 001.png、002.png…">
        <div class="flow-head">
          <button class="primary" onclick={pickPdfFile} disabled={busy}>选择 PDF 文件</button>
          <span class="path" title={pdfPath}>
            {pdfPath === '' ? '尚未选择 PDF' : pdfPath}
          </span>
        </div>

        <div class="row tight">
          <button
            class="accent"
            onclick={pdfToImages}
            disabled={busy || pdfPath === '' || pagesOutputGrant === null}
          >
            导出图片
          </button>
          {#if pageResult.length > 0}
            <span class="num">已导出 {pageResult.length} 页</span>
            <button class="primary" onclick={useRenderedPages} disabled={busy}>用于漫画拼贴 →</button>
          {/if}
        </div>
        {#each pageWarnings as warning, index (index)}<p class="warnline">{warning}</p>{/each}

      </Card>
    </div>

    {#if pageResult.length > 0}
      <Card title="本次导出的页面">
        {#snippet meta()}<span class="num">{pageResult.length}</span>{/snippet}
        <div class="produced scroll">
          {#each pageResult as name (name)}
            <span class="mono produced-item" title={name}>{baseName(name)}</span>
          {/each}
        </div>
      </Card>
    {/if}

    {#if status !== ''}<p class="status muted" role="status">{status}</p>{/if}
  </div>
  <aside class="settings inspector-pane" aria-label="转档设置">
    <header><strong>转档设置</strong></header>
    <div class="settings-body scroll">
      <div class="mode" aria-label="选择转档设置" role="group">
        <button aria-pressed={conversion === 'toPdf'} onclick={() => { conversion = 'toPdf'; }}>图片生成 PDF</button>
        <button aria-pressed={conversion === 'toImages'} onclick={() => { conversion = 'toImages'; }}>PDF 导出图片</button>
      </div>
      {#if conversion === 'toPdf'}
        <label class="field"><span class="label">输出文件名</span><input bind:value={pdfName} disabled={busy} /></label>
        <button onclick={pickPdfOutputFolder} disabled={busy}>选择 PDF 输出目录</button>
        {#if pdfOutputGrant}<span class="destination" title={pdfOutputGrant.path}>{pdfOutputGrant.path}</span>{/if}
        {#if pdfResult}<span class="destination mono" title={pdfResultPath}>{pdfResult}</span>{/if}
      {:else}
        <label class="field"><span class="label">渲染 DPI</span><input type="number" bind:value={pdfDpi} min="36" max="1200" disabled={busy} /></label>
        <button onclick={pickPagesOutputFolder} disabled={busy}>选择图片输出目录</button>
        {#if pagesOutputGrant}<span class="destination" title={pagesOutputGrant.path}>{pagesOutputGrant.path}</span>{/if}
        {#if pageResult.length}<span class="muted">本次导出 {pageResult.length} 页</span>{/if}
      {/if}
    </div>
  </aside>
  </div>
</div>

<style>
  .toolbox {
    display: flex;
    flex-direction: column;
    gap: 0;
    width: 100%;
    height: 100%;
    min-height: 0;
    padding-inline: var(--ccs-main-pad);
    overflow: hidden;
  }

  .body {
    display: flex;
    flex-direction: column;
    gap: 10px;
    flex: 1;
    min-height: 0;
  }

  .layout { min-height: 0; flex: 1; }
  .settings { display: flex; flex-direction: column; min-height: 0; }
  .settings header { min-height: 44px; display: flex; align-items: center; padding: 0 16px; border-bottom: 1px solid var(--ccs-border); }
  .settings-body { display: grid; align-content: start; min-height: 0; gap: 12px; padding: 16px; }
  .mode { display: grid; grid-template-columns: 1fr 1fr; gap: 4px; }
  .mode button { padding-inline: 4px; font-size: 11px; }
  .mode button[aria-pressed="true"] { background: var(--ccs-accent-soft); border-color: var(--ccs-accent); }
  .destination { font-size: 11px; overflow-wrap: anywhere; }
  .file-list { max-height: 160px; margin: 8px 0; padding-inline-start: 25px; }

  .flows {
    display: grid;
    gap: 12px;
    align-items: start;
  }

  .flow-head {
    display: flex;
    align-items: center;
    gap: 10px;
    min-width: 0;
    flex-wrap: wrap;
  }

  .flow-head .path {
    flex: 1;
    min-width: 120px;
  }

  .readout {
    display: flex;
    align-items: center;
    gap: 10px;
    flex-wrap: wrap;
    font-size: 11px;
  }

  .small {
    font-size: 10.5px;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    max-width: 100%;
  }

  .produced {
    display: flex;
    flex-wrap: wrap;
    gap: 4px 10px;
    font-size: 10.5px;
    max-height: 180px;
  }

  .produced-item {
    border-bottom: 1px dotted var(--ccs-border);
  }

  .status {
    margin: 0;
    font-size: 11.5px;
  }
</style>
