<script lang="ts">
  import PageHeader from '../components/PageHeader.svelte';
  import { describeError, type BatchBook, type BatchPreflight, type HostClient, type JobItemResult } from '../lib/hostClient';
  import { baseName, recipeParams, type CollageRecipe, type ProjectSession } from '../lib/session';

  let { client, session }: { client: HostClient | null; session: ProjectSession } = $props();

  const descriptions = {
    split: { title: '分割图片', description: '按中线切分横向跨页，原样复制单页' },
    comic: { title: '漫画拼贴', description: '按此流程的配方排出打印画布' },
    pdf: { title: '生成 PDF', description: '将上一步的图片按页序合并' },
    final: { title: '最终整理', description: '分开保留产物和中间文件' },
    pdf_to_img: { title: 'PDF 导出图片', description: '按指定 DPI 输出各页 PNG' },
  };
  type StepId = keyof typeof descriptions;
  type Step = { id: StepId; enabled: boolean; keep: boolean };
  type RunMode = 'all' | 'retry';
  const saved = session.state('batch');
  const teardown = { cancelled: false };
  $effect(() => () => { teardown.cancelled = true; });

  let steps = $state<Step[]>([
    { id: 'split', enabled: true, keep: false },
    { id: 'comic', enabled: true, keep: false },
    { id: 'pdf', enabled: true, keep: true },
    { id: 'pdf_to_img', enabled: false, keep: true },
    { id: 'final', enabled: true, keep: false },
  ]);
  let selectedStep = $state<StepId>('comic');
  let recipe = $state<CollageRecipe>({ ...saved.recipe });
  let pdfDpi = $state<number | undefined>(300);
  let batchCompatible = $state(false);
  let root = $state(saved.inputGrant);
  let status = $state('');
  let progress = $state('');
  let busy = $state(false);
  let checking = $state(false);
  let jobId = $state('');
  let preflight = $state<BatchPreflight | null>(null);
  let preflightKey = $state('');
  let preflightError = $state('');
  let refresh = $state(0);
  let trialBook = $state('');
  let trial = $state<BatchBook | null>(null);
  let trialKey = $state('');
  let canvasIndex = $state(0);
  let results = $state<JobItemResult[]>([]);
  let warnings = $state<string[]>([]);

  const activeSteps = $derived(steps.filter((step) => step.enabled));
  const nativeSteps = $derived(activeSteps.map((step) => ({ operation: step.id, keep: step.keep })));
  const step = $derived(steps.find((item) => item.id === selectedStep));
  const hasFinal = $derived(activeSteps.some((item) => item.id === 'final'));
  const corrected = $derived(recipe.impositionVersion === 'corrected');
  const saddleStitch = $derived(recipe.baseMode === '骑马钉');
  const config = $derived({
    recipe: recipeParams(recipe), pdfExportDpi: pdfDpi,
    batchCompatible: recipe.impositionVersion === 'legacy' && batchCompatible,
  });
  const configKey = $derived(JSON.stringify({ grant: root?.grantId, nativeSteps, config }));
  const ready = $derived(preflightKey === configKey && preflight?.pipelineValid === true && preflight.bookCount > 0);
  const books = $derived(preflight?.books ?? []);
  const failedPaths = $derived(results.flatMap((item) => item.state === 'failed' && item.destination ? [item.destination] : []));
  const shownTrial = $derived(trialKey === configKey ? trial : null);
  const printPlan = $derived(shownTrial?.printPlan);
  const trialCanvas = $derived(printPlan?.canvases[canvasIndex]);

  $effect(() => {
    const host = client;
    const grant = root;
    const current = configKey;
    const requestSteps = nativeSteps;
    const options = config;
    void refresh;
    if (!host || !grant) return;
    let active = true;
    checking = true;
    preflightError = '';
    const timer = setTimeout(() => {
      void host.batchPreflight(grant.grantId, requestSteps, options).then((answer) => {
        if (!active) return;
        preflight = answer;
        preflightKey = current;
      }).catch((error) => {
        if (!active) return;
        preflight = null;
        preflightError = describeError(error);
      }).finally(() => {
        if (active) checking = false;
      });
    }, 250);
    return () => { active = false; clearTimeout(timer); };
  });

  function changeStep(id: StepId, change: Partial<Step>): void {
    steps = steps.map((item) => item.id === id ? { ...item, ...change } : item);
  }

  function moveStep(id: StepId, delta: -1 | 1): void {
    const index = steps.findIndex((item) => item.id === id);
    const next = index + delta;
    if (next < 0 || next >= steps.length) return;
    const copy = [...steps];
    const current = copy[index];
    const displaced = copy[next];
    if (!current || !displaced) return;
    copy[index] = displaced;
    copy[next] = current;
    steps = copy;
  }

  function saveRecipe(): void {
    session.patch('batch', { recipe: { ...recipe } });
  }

  function changeVersion(version: CollageRecipe['impositionVersion']): void {
    recipe.impositionVersion = version;
    if (version === 'legacy') recipe.sheetsPerGroup = Math.max(2, recipe.sheetsPerGroup);
    saveRecipe();
  }

  function updateSheetCount(input: HTMLInputElement): void {
    if (input.value !== '' && input.validity.valid) {
      recipe.sheetsPerGroup = input.valueAsNumber;
      saveRecipe();
    } else {
      input.value = String(recipe.sheetsPerGroup);
    }
  }

  async function chooseRoot(): Promise<void> {
    if (client === null) return;
    busy = true;
    try {
      const grant = (await client.pickDirectory('input')).find((item) => item.purpose === 'input');
      if (!grant) return;
      root = grant;
      session.setInputGrant('batch', grant);
      preflight = null;
      trial = null;
      trialBook = '';
      results = [];
      status = '';
      warnings = [];
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function previewOne(): Promise<void> {
    if (!client || !root || !trialBook || !ready) return;
    busy = true;
    const key = configKey;
    status = '正在试排…';
    try {
      const answer = await client.batchPreflight(root.grantId, nativeSteps, { ...config, bookPaths: [trialBook] });
      trial = answer.books[0] ?? null;
      trialKey = key;
      canvasIndex = 0;
      status = trial?.printPlan ? `试排完成，${trial.name} 共 ${trial.printPlan.canvasCount} 个画布` :
        trial?.printError?.message ?? '这本书在当前流程中暂无拼贴画布。';
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function start(mode: RunMode): Promise<void> {
    if (!client || !root || !ready || (mode === 'retry' && !failedPaths.length)) return;
    const only = mode === 'retry' ? [...failedPaths] : undefined;
    busy = true;
    status = mode === 'retry' ? `正在重跑 ${only?.length ?? 0} 本失败书籍…` : '正在运行整批…';
    if (mode === 'all') results = [];
    warnings = [];
    try {
      const accepted = await client.startJob('runBatch', {
        outputGrantId: root.grantId, steps: nativeSteps, ...config,
        ...(only ? { bookPaths: only } : {}),
      });
      jobId = accepted.jobId;
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        timeoutMs: 4 * 60 * 60 * 1000,
        onProgress: (job) => { progress = `已执行 ${job.completed} / ${job.total ?? '—'} 个步骤`; },
      });
      const returned = info.items ?? [];
      if (only) {
        const updated = new Map(returned.map((item) => [item.destination ?? item.source, item]));
        results = results.map((item) => updated.get(item.destination ?? item.source) ?? item);
      } else {
        results = returned;
      }
      warnings = info.warnings ?? [];
      const done = returned.filter((item) => item.state === 'done').length;
      const failed = returned.filter((item) => item.state === 'failed').length;
      status = info.state === 'cancelled' ? '已取消批处理。' :
        done || failed ? `本次成功 ${done} 本，失败 ${failed} 本` :
        info.error?.message ?? '本次流程没有书籍结果。';
    } catch (error) {
      status = describeError(error);
    } finally {
      jobId = '';
      busy = false;
      progress = '';
    }
  }

  async function cancel(): Promise<void> {
    if (!client || !jobId) return;
    try {
      await client.cancelJob(jobId);
      status = '正在取消批处理…';
    } catch (error) {
      status = describeError(error);
    }
  }
</script>

<div class="workspace-page batch">
  <PageHeader index="07" latin="WORKFLOW" title="批量处理" subtitle="配置处理步骤，先试排一本，再运行整批。">
    {#snippet actions()}
      <button onclick={chooseRoot} disabled={busy}>选择批处理根目录</button>
      <button class="primary" onclick={() => start('all')} disabled={busy || checking || !ready}>运行整批 →</button>
    {/snippet}
    {#snippet meta()}
      <span>{books.length} 本书 · {activeSteps.length} 个启用步骤</span>
      {#if root}<span class="path muted" title={root.path}>{root.path}</span>{/if}
    {/snippet}
  </PageHeader>

  <div class="body workspace-layout">
    <section class="stage workspace-pane" aria-label="处理流程">
      <header class="bar"><strong>处理流程</strong><span class="mono muted">{activeSteps.length} 步</span></header>
      <div class="flow scroll">
        <div class="source"><strong>批处理根目录</strong>
          <span class="path" title={root?.path ?? ''}>{root?.path ?? '选择含「书名 / 原文件」的根目录'}</span>
          {#if checking}<small>正在预检…</small>{/if}
        </div>
        {#if preflightError}<p class="dangerline">{preflightError}</p>{/if}
        {#each (preflightKey === configKey ? preflight?.problems ?? [] : []) as problem, index (index)}
          <p class="dangerline">{problem}</p>
        {/each}
        <ol class="steps">
          {#each steps as item, index (item.id)}
            {@const contract = preflightKey === configKey ? preflight?.steps.find((entry) => entry.operation === item.id) : undefined}
            <li class:off={!item.enabled} class:current={selectedStep === item.id}>
              <button class="step-main" aria-pressed={selectedStep === item.id} onclick={() => { selectedStep = item.id; }}>
                <span class="mono order">{String(index + 1).padStart(2, '0')}</span>
                <span><strong>{descriptions[item.id].title}</strong>
                <small>{descriptions[item.id].description}</small></span>
                {#if contract}<span class="mono target" title={contract.outputs.join(' / ')}>{contract.outputs.join(' / ')}</span>{/if}
              </button>
              <div class="step-tools">
                <button class="mini" aria-label={`上移${descriptions[item.id].title}`} disabled={busy || index === 0} onclick={() => moveStep(item.id, -1)}>↑</button>
                <button class="mini" aria-label={`下移${descriptions[item.id].title}`} disabled={busy || index === steps.length - 1} onclick={() => moveStep(item.id, 1)}>↓</button>
                <button class="switch" role="switch" aria-label={`启用${descriptions[item.id].title}`} aria-checked={item.enabled} disabled={busy} onclick={() => changeStep(item.id, { enabled: !item.enabled })}><span></span></button>
              </div>
            </li>
          {/each}
        </ol>

        {#if books.length}
          <section class="books">
            <h3>逐书预检与结果</h3>
            <div class="book-tools">
              <label class="field"><span class="label">试排书目</span>
                <select bind:value={trialBook} disabled={busy || !ready}>
                  <option value="">选择一本书</option>
                  {#each books as book (book.path)}<option value={book.path}>{book.name}</option>{/each}
                </select>
              </label>
              <button onclick={previewOne} disabled={busy || checking || !ready || !trialBook || !activeSteps.some((item) => item.id === 'comic')}>试排一本</button>
              {#if failedPaths.length}<button class="primary" onclick={() => start('retry')} disabled={busy || checking || !ready}>仅重跑失败的 {failedPaths.length} 本</button>{/if}
            </div>
            {#if shownTrial}
              <div class="trial">
                <strong>{shownTrial.name} · 试排</strong>
                {#if printPlan}
                  <p class="muted mono">{printPlan.logicalPageCount} 逻辑页 · {printPlan.canvasCount} 画布{printPlan.sheetCount ? ` · ${printPlan.sheetCount} 张纸` : ''}{printPlan.signatureCount ? ` · ${printPlan.signatureCount} 署` : ''}{printPlan.audit ? ` · ${printPlan.audit.blankCount} 空白页` : ''}</p>
                  {#if trialCanvas}
                    <div class="row tight">
                      <button class="mini" disabled={canvasIndex === 0} onclick={() => { canvasIndex -= 1; }}>上一画布</button>
                      <span class="mono">{trialCanvas.groupDir ? `${trialCanvas.groupDir}/` : ''}{trialCanvas.fileName}</span>
                      <button class="mini" disabled={canvasIndex === printPlan.canvases.length - 1} onclick={() => { canvasIndex += 1; }}>下一画布</button>
                    </div>
                    <p>{[...trialCanvas.pages].sort((a, b) => (a.visualSlot ?? 0) - (b.visualSlot ?? 0)).map((slot) => slot.blank ? '空白' : baseName(slot.assetPath)).join(' · ')}</p>
                  {/if}
                  {#each printPlan.warnings as warning, index (index)}<p class="warnline">{warning.message}</p>{/each}
                {:else}
                  <p class="muted">{shownTrial.printError?.message ?? '需先运行前序步骤，才能确定打印画布。'}</p>
                {/if}
              </div>
            {/if}
            <ul class="book-list">
              {#each books as book (book.path)}
                {@const result = results.find((entry) => entry.destination === book.path)}
                {@const forecast = book.printPlan}
                <li>
                  <strong title={book.path}>{book.name}</strong>
                  <span class="mono muted">{book.imageCount} 张原稿{forecast ? ` · ${forecast.canvasCount} 画布` : ''}</span>
                  {#if result}
                    <span class:failed={result.state === 'failed'}>{result.state === 'done' ? '已完成' : '失败'}</span>
                  {:else if book.printStatus === 'blocked'}
                    <span class="failed">预检阻塞</span>
                  {:else if book.printStatus === 'warning'}
                    <span>预检有提示</span>
                  {/if}
                  {#if result?.message || book.printError?.message}<small>{result?.message || book.printError?.message}</small>{/if}
                </li>
              {/each}
            </ul>
          </section>
        {:else if root && !checking && !preflightError}
          <p class="note">根目录下未找到含「原文件」的书籍目录。</p>
        {/if}
        {#each warnings as warning, index (index)}<p class="warnline">{warning}</p>{/each}
      </div>
      <footer class="bar"><span role="status">{progress || status}</span>{#if jobId}<button class="mini" onclick={cancel}>取消运行</button>{/if}</footer>
    </section>

    <aside class="settings inspector-pane" aria-label="流程设置">
      <header class="bar"><strong>步骤设置</strong></header>
      <div class="fields scroll">
        {#if step}
          <section>
            <h3>{descriptions[step.id].title}</h3>
            <label class="check"><input type="checkbox" checked={step.enabled} disabled={busy}
              onchange={(event) => changeStep(step.id, { enabled: event.currentTarget.checked })} />启用此步骤</label>
            {#if step.id !== 'final'}
              <label class="check"><input type="checkbox" checked={step.keep} disabled={busy}
                onchange={(event) => changeStep(step.id, { keep: event.currentTarget.checked })} />作为成品保留</label>
              {#if hasFinal}<p class="muted">{step.keep ? '最终整理时移入「整理结果」。' : '最终整理时移入「隔离项」。'}</p>
              {:else}<p class="muted">最终整理关闭，产物保留在编号步骤目录中。</p>{/if}
            {:else}
              <p class="muted">按上游步骤的保留设置，将产物移入「整理结果」或「隔离项」。</p>
            {/if}
          </section>
          {#if step.id === 'comic'}
            <section>
              <h3>拼贴配方</h3>
              <label class="field"><span class="label">排页版本</span><select value={recipe.impositionVersion}
                onchange={(event) => changeVersion(event.currentTarget.value as CollageRecipe['impositionVersion'])} disabled={busy}>
                <option value="corrected">修正版</option><option value="legacy">兼容旧版</option>
              </select></label>
              <label class="field"><span class="label">纸张</span><select bind:value={recipe.paper} onchange={saveRecipe} disabled={busy}>{#each ['A3', 'A4', 'A5', 'B4', 'B5', '16开', '32开'] as paper (paper)}<option>{paper}</option>{/each}</select></label>
              <label class="field"><span class="label">方向</span><select bind:value={recipe.orientation} onchange={saveRecipe} disabled={busy}><option value="landscape">横向</option><option value="portrait">竖向</option></select></label>
              <label class="field"><span class="label">装订</span><select bind:value={recipe.baseMode} onchange={saveRecipe} disabled={busy}>{#each ['自然顺序', '骑马钉', '单页装订（竖版）'] as mode (mode)}<option>{mode}</option>{/each}</select></label>
              <label class="field"><span class="label">阅读方向</span><select bind:value={recipe.readingDirection} onchange={saveRecipe} disabled={busy}><option value="japanese">日漫</option><option value="chinese">国漫</option></select></label>
              <label class="field"><span class="label">打印顺序</span><select bind:value={recipe.printOrder} onchange={saveRecipe} disabled={busy}>{#each ['正常顺序', '双页打印', '单页打印'] as mode (mode)}<option>{mode}</option>{/each}</select></label>
              <div class="field-row">
                <label class="field"><span class="label">边距 px</span><input type="number" min="0" bind:value={recipe.margin} onchange={saveRecipe} disabled={busy} /></label>
                <label class="field"><span class="label">间距 px</span><input type="number" min="0" bind:value={recipe.spacing} onchange={saveRecipe} disabled={busy} /></label>
              </div>
              <label class="field"><span class="label">输出 DPI（仅元数据）</span>
                <input type="number" min="72" max="1200" bind:value={recipe.dpi} onchange={saveRecipe} disabled={busy} aria-describedby="batch-dpi-note" />
              </label>
              <p class="muted" id="batch-dpi-note">画布像素按 300 DPI 换算。</p>
              {#if saddleStitch || !corrected}
                {#key corrected}
                  <label class="field"><span class="label">{corrected ? '每帖纸张数' : '旧版每组参数'}</span>
                    <input type="number" min={corrected ? 1 : 2} max="10000" value={recipe.sheetsPerGroup}
                      onchange={(event) => updateSheetCount(event.currentTarget)} disabled={busy || !saddleStitch} />
                  </label>
                {/key}
              {/if}
              <label class="check"><input type="checkbox" bind:checked={recipe.fillBlank} onchange={saveRecipe} disabled={busy} />自动补白</label>
              <label class="check"><input type="checkbox" bind:checked={recipe.showPageNumbers} onchange={saveRecipe} disabled={busy} />生成页码</label>
            </section>
          {:else if step.id === 'pdf_to_img'}
            <section><label class="field"><span class="label">渲染 DPI</span><input type="number" min="36" max="1200" bind:value={pdfDpi} disabled={busy} /></label></section>
          {/if}
        {/if}
        <section>
          <h3>流程选项</h3>
          <label class="check"><input type="checkbox" checked={config.batchCompatible} disabled={busy || recipe.impositionVersion !== 'legacy'}
            onchange={(event) => { batchCompatible = event.currentTarget.checked; }} />启用旧版批处理回退</label>
          <button onclick={() => { refresh += 1; }} disabled={!root || busy || checking}>重新预检</button>
        </section>
      </div>
    </aside>
  </div>
</div>

<style>
  .batch { display: flex; flex-direction: column; height: 100%; min-height: 0; padding-inline: var(--ccs-main-pad); }
  .body { flex: 1; min-height: 0; }
  .stage, .settings { display: flex; flex-direction: column; min-height: 0; }
  .bar { display: flex; justify-content: space-between; align-items: center; min-height: 44px; padding: 8px 16px; border-bottom: 1px solid var(--ccs-border); }
  footer.bar { margin-top: auto; border-bottom: 0; border-top: 1px solid var(--ccs-border); font-size: 11px; }
  .flow { display: grid; align-content: start; flex: 1; min-height: 0; gap: 14px; padding: 24px clamp(14px, 3vw, 36px); }
  .source { display: grid; gap: 5px; background: var(--ccs-bg); border: 1px solid var(--ccs-border); padding: 13px 17px; }
  .source span, .source small { font-size: 11px; color: var(--ccs-muted); }
  .steps { display: grid; gap: 12px; padding: 0 0 0 16px; margin: 0; list-style: none; }
  .steps li { position: relative; display: flex; align-items: center; gap: 10px; border: 1px solid var(--ccs-border); background: var(--ccs-panel-2); }
  .steps li::before { content: ''; position: absolute; left: 22px; height: 13px; bottom: 100%; border-left: 1px solid var(--ccs-border-strong); }
  .steps li.current { border-color: var(--ccs-accent); box-shadow: inset 2px 0 var(--ccs-accent); }
  .steps li.off { color: var(--ccs-muted); }
  .step-main { display: grid; grid-template-columns: 26px minmax(0, 1fr) auto; align-items: center; text-align: left; gap: 10px; flex: 1; min-width: 0; height: auto; min-height: 56px; padding: 9px 10px; border: 0; background: transparent; }
  .step-main strong, .step-main small { display: block; }
  .step-main small { margin-top: 3px; font-size: 10px; color: var(--ccs-muted); }
  .order, .target { font-size: 10px; color: var(--ccs-accent-ink); }
  .target { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 102px; }
  .step-tools { display: flex; align-items: center; gap: 4px; margin-right: 12px; }
  .step-tools .mini { min-height: 23px; padding-inline: 6px; }
  .switch { position: relative; width: 26px; height: 14px; padding: 0; min-height: 0; border: 1px solid var(--ccs-border-strong); background: var(--ccs-bg); }
  .switch span { display: block; width: 8px; height: 8px; margin: 2px; background: var(--ccs-muted); }
  .switch[aria-checked="true"] { background: var(--ccs-ink); }
  .switch[aria-checked="true"] span { margin-left: 14px; background: var(--ccs-panel); }
  .books { border-top: 1px solid var(--ccs-border); padding-top: 12px; }
  .books h3, .fields h3 { font-size: 12px; margin: 0 0 4px; }
  .book-tools { display: flex; gap: 8px; align-items: flex-end; flex-wrap: wrap; }
  .book-tools .field { min-width: min(160px, 100%); }
  .book-list { display: grid; padding: 0; margin: 12px 0 0; list-style: none; }
  .book-list li { display: grid; grid-template-columns: minmax(0, 1fr) auto auto; gap: 7px 12px; padding: 8px 10px; border-top: 1px solid var(--ccs-border-soft); }
  .book-list small { grid-column: 1 / -1; color: var(--ccs-muted); }
  .book-list .failed { color: var(--ccs-danger); }
  .trial { margin-top: 12px; padding: 12px; border: 1px solid var(--ccs-border); background: var(--ccs-canvas); }
  .trial p { margin: 6px 0; overflow-wrap: anywhere; }
  .fields { padding: 0 16px 12px; }
  .fields section { display: grid; gap: 10px; padding: 14px 0; border-bottom: 1px solid var(--ccs-border); }
  .fields p { margin: 0; font-size: 11px; }
  .field-row { display: grid; grid-template-columns: 1fr 1fr; gap: 8px; }
</style>
