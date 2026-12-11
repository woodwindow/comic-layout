<script lang="ts">
  /**
   * Application shell.
   *
   * Structure, and why:
   *
   *   * **Sidebar** — the eight workspaces as a fixed numbered index, plus the current
   *     project line and the host state. The concept's left rail is the navigation and
   *     nothing else; it must not become a second parameter panel.
   *   * **App bar** — project position, the light/dark switch, and help. Every
   *     real page action lives in the page's own header band (PageHeader), not here, so a
   *     workspace owns its primary action and the bar stays quiet.
   *   * **Workspace area** — every workspace stays MOUNTED, hidden with `hidden` rather than
   *     unmounted. Unmounting was what made each page forget its scan, click order, recipe
   *     and valid plan the moment the user looked at another tab. The durable facts also
   *     live in the shared ProjectSession, so a remount would rehydrate rather than blank.
   *   * **Status bar** — a compact, honest host/job strip. Progress, cancel and the last
   *     finished result are reachable without hunting: the old shell printed six rows of
   *     job chrome and no cancel.
   */
  import { onMount } from 'svelte';
  import { AppStore, WORKSPACES, isTerminal, jobPercent, type WorkspaceId } from './lib/store';
  import { ProtocolClient, HostError, findBridge } from './lib/protocol';
  import { HostClient, type JobInfo } from './lib/hostClient';
  import { ProjectSession, type RestoredProject, type SourceInput } from './lib/session';
  import StudioIcon from './components/StudioIcon.svelte';
  import SortWorkspace from './workspaces/SortWorkspace.svelte';
  import CollageWorkspace from './workspaces/CollageWorkspace.svelte';
  import SelectWorkspace from './workspaces/SelectWorkspace.svelte';
  import SplitWorkspace from './workspaces/SplitWorkspace.svelte';
  import ToolboxWorkspace from './workspaces/ToolboxWorkspace.svelte';
  import FinalWorkspace from './workspaces/FinalWorkspace.svelte';
  import BatchWorkspace from './workspaces/BatchWorkspace.svelte';
  import CoverWorkspace from './workspaces/CoverWorkspace.svelte';

  const store = new AppStore();
  // Named appState, not state: a local binding called state would shadow the
  // `$state` rune and make it unparsable.
  const appState = store;
  /** Shared, session-scoped workspace state. One instance for the whole shell. */
  const session = new ProjectSession((id) => store.setActiveWorkspace(id));
  const navIcons = { sort: 'sort', select: 'select', split: 'split', collage: 'book',
                     toolbox: 'tool', final: 'folder', batch: 'flow', cover: 'cover' };
  const operationLabels: Record<string, string> = {
    exportOrder: '导出编号图片', exportSelection: '导出选图', splitImages: '分割图片',
    exportCollage: '导出拼贴', imagesToPdf: '生成 PDF', pdfToImages: '导出 PDF 页面',
    exportCoverCanvas: '导出封面画布', exportCoverUnfold: '导出封面展开图',
    exportCoverSizes: '导出封面尺寸', runBatch: '批量处理', organizeOutput: '整理目录',
  };
  const phaseLabels: Record<string, string> = {
    copying: '复制文件', splitting: '分割图片', rendering: '生成页面',
    reading: '读取图片', loading: '读取素材', writing: '写入文件',
    batch: '处理书籍', organizing: '整理目录',
  };
  let source = $state<SourceInput | null>(null);
  let restored = $state<RestoredProject | null>(null);
  let canvasCount = $state(0);
  let selectedCount = $state(0);
  let projectThumbnail = $state('');
  let projectPath = $derived(source?.grant.path ?? restored?.sourcePath ?? '');
  let projectName = $derived(source ? baseName(projectPath.replace(/[\\/]+$/, '')) || projectPath : restored?.title ?? '');
  let projectAssets = $derived(source?.assets ?? restored?.assets ?? []);
  let about: HTMLDialogElement;

  let client: ProtocolClient | null = null;
  /**
   * Shared host client, handed to every workspace so they all speak through one connection.
   * Null until the bridge is found; workspaces treat null as "no host" and say so.
   */
  let hostClient = $state<HostClient | null>(null);
  let hostMessage = $state('');
  /** Theme: light is the default the user asked for; dark is the concept's alternate. */
  let theme = $state<'light' | 'dark'>('light');
  /** Detailed record of finished jobs, fetched from the host rather than guessed. */
  let records = $state<Record<string, JobInfo>>({});
  /** Which finished record is expanded in the status bar. */
  let openRecord = $state('');

  const runningJobs = $derived($appState.jobs.filter((job) => !isTerminal(job.state)));
  const finishedJobs = $derived(
    $appState.jobs.filter((job) => isTerminal(job.state)).slice(-4).reverse(),
  );
  const lastFinished = $derived(finishedJobs[0] ?? null);
  /** The record the user expanded, or null. Narrowed once so the template needs no casts. */
  const openRecordInfo = $derived(
    openRecord === '' ? null : (records[openRecord] ?? null),
  );

  onMount(() => {
    try { theme = localStorage.getItem('ccs.theme') === 'dark' ? 'dark' : 'light'; } catch {}
    document.documentElement.dataset.theme = theme;
    store.setHostConnected(false);

    const bridge = findBridge();
    if (bridge === null) {
      // Opening the built page in a plain browser is a valid development check; the
      // shell must say so instead of silently doing nothing.
      hostMessage = '请从桌面启动漫画拼贴工作室以使用文件操作。';
      return () => {};
    }

    client = new ProtocolClient(bridge);
    client.start();
    store.setHostConnected(true);

    const shared = new HostClient();
    try {
      shared.connect();
      hostClient = shared;
    } catch {
      hostClient = null;
    }

    const unsubscribeSession = session.subscribe(() => {
      source = session.getSourceInput();
      restored = session.getRestoredProject();
      canvasCount = session.state('collage').plan?.canvasCount ?? 0;
      selectedCount = session.state('select').selected.length;
    });
    const unsubscribeEvents = client.onEvent((event) => {
      if (event.event === 'job.progress' || event.event === 'job.started') {
        const payload = event.payload;
        const totalRaw = payload['total'];
        store.upsertJob({
          jobId: event.jobId ?? '',
          operation: typeof payload['operation'] === 'string' ? payload['operation'] : '任务',
          state: normalizeJobState(payload['state']),
          total: typeof totalRaw === 'number' ? totalRaw : null,
          completed: typeof payload['completed'] === 'number' ? payload['completed'] : 0,
          phase: typeof payload['phase'] === 'string' ? payload['phase'] : '',
        });
      } else if (event.event === 'job.finished') {
        const jobId = event.jobId ?? '';
        const job = store.get().jobs.find((entry) => entry.jobId === jobId);
        const finalState = normalizeJobState(event.payload['state']);
        if (job !== undefined) {
          store.upsertJob({ ...job, state: finalState });
        } else {
          store.upsertJob({
            jobId,
            operation:
              typeof event.payload['operation'] === 'string' ? event.payload['operation'] : '任务',
            state: finalState,
            total: null,
            completed: 0,
            phase: '',
          });
        }
        // Ask the host for the final record so the status bar can show the real produced
        // files / warning / error rather than re-deriving them from an event payload.
        void fetchRecord(jobId);
      } else if (event.event === 'app.closing') {
        hostMessage = '应用正在关闭，请稍候…';
      }
    });

    // Keep initialization failures visible before a file operation is attempted.
    void client
      .request('app.initialize', { protocolVersion: 1 }, 10_000)
      .catch((error: unknown) => {
        const message = error instanceof HostError ? error.message : String(error);
        store.setError({
          code: error instanceof HostError ? error.code : 'INTERNAL_ERROR',
          message,
          retryable: error instanceof HostError ? error.retryable : false,
        });
      });

    return () => {
      unsubscribeEvents();
      unsubscribeSession();
      shared.disconnect();
      client?.stop();
    };
  });

  $effect(() => {
    const first = projectAssets[0];
    const host = hostClient;
    projectThumbnail = '';
    if (!first || !host) return;
    let obsolete = false;
    void host.requestThumbnail(first.path, 96, true, first.fileId).then((result) => {
      if (!obsolete) projectThumbnail = result.thumbnailUrl;
    }).catch(() => {});
    return () => { obsolete = true; };
  });

  async function fetchRecord(jobId: string): Promise<void> {
    if (hostClient === null || jobId === '') {
      return;
    }
    try {
      const info = await hostClient.getJob(jobId);
      records = { ...records, [jobId]: info };
    } catch {
      // A record we cannot fetch simply stays absent; the summary line still stands.
    }
  }

  function normalizeJobState(
    value: unknown,
  ): 'queued' | 'running' | 'cancelling' | 'succeeded' | 'failed' | 'partial' | 'cancelled' {
    switch (value) {
      case 'queued':
      case 'running':
      case 'cancelling':
      case 'succeeded':
      case 'failed':
      case 'partial':
      case 'cancelled':
        return value;
      default:
        return 'running';
    }
  }

  function selectWorkspace(id: WorkspaceId): void {
    store.setActiveWorkspace(id);
  }

  function toggleTheme(): void {
    theme = theme === 'light' ? 'dark' : 'light';
    try { localStorage.setItem('ccs.theme', theme); } catch {}
    document.documentElement.dataset.theme = theme;
  }

  async function cancel(jobId: string): Promise<void> {
    if (hostClient === null) {
      return;
    }
    try {
      await hostClient.cancelJob(jobId);
    } catch {
      // A cancellation that fails leaves the job running; its own state says so.
    }
  }

  function stateLabel(state: string): string {
    switch (state) {
      case 'queued':
        return '排队';
      case 'running':
        return '进行中';
      case 'cancelling':
        return '正在取消';
      case 'succeeded':
      case 'done':
        return '完成';
      case 'partial':
        return '部分完成';
      case 'failed':
        return '失败';
      case 'cancelled':
        return '已取消';
      case 'skipped':
        return '已跳过';
      case 'notAttempted':
        return '未执行';
      case 'blocked':
        return '无法执行';
      default:
        return '状态未知';
    }
  }

  /** File name only, for a compact produced-file list. The full path is in the title. */
  function baseName(path: string): string {
    const parts = path.split(/[\\/]/);
    return parts[parts.length - 1] ?? path;
  }
</script>

<header class="appbar">
  <div class="brand">
    <div class="brand-mark" aria-hidden="true"><span></span><span></span><span></span></div>
    <div><strong>COMIC COLLAGE</strong><small>STUDIO / 漫画拼贴工作室</small></div>
  </div>
  <div class="project-crumb">
    <StudioIcon name="folder" size={15} />
    <span>我的项目</span><span aria-hidden="true">/</span>
    <strong class="path" title={projectPath}>{projectName || '未选择原稿'}</strong>
    {#if projectPath}<span class="signal" aria-hidden="true"></span>{/if}
  </div>
  <div class="appbar-right">
    <button class="icon-button" onclick={toggleTheme} title="切换明暗主题" aria-label={theme === 'light' ? '切换深色' : '切换浅色'}><StudioIcon name={theme === 'light' ? 'sun' : 'moon'} size={18} /></button>
    <button class="icon-button" onclick={() => about.showModal()} title="关于漫画拼贴工作室" aria-label="关于漫画拼贴工作室"><StudioIcon name="info" size={17} /></button>
  </div>
</header>

<aside class="sidebar">
  <div class="rail-head"><span>工作区</span><span class="eyebrow">WORKSPACE</span></div>
  <nav aria-label="工作区导航">
    {#each WORKSPACES as workspace (workspace.id)}
      <button class="nav" class:active={$appState.activeWorkspace === workspace.id}
        onclick={() => selectWorkspace(workspace.id)} title={workspace.hint} aria-label={workspace.label}
        aria-current={$appState.activeWorkspace === workspace.id ? 'page' : undefined}>
        <span class="nav-idx num">{workspace.index}</span>
        <StudioIcon name={navIcons[workspace.id]} size={17} />
        <span class="nav-text">
          <span>{workspace.label}</span><span class="nav-latin eyebrow">{workspace.latin}</span>
        </span>
        {#if $appState.activeWorkspace === workspace.id}<span class="marker" aria-hidden="true"></span>{/if}
      </button>
    {/each}
  </nav>
  <div class="project-block">
    <div class="eyebrow">当前素材</div>
    <div class="project-cover">
      <span class="cover-icon">
        {#if projectThumbnail}<img src={projectThumbnail} alt="" />{:else}<StudioIcon name="folder" size={21} />{/if}
      </span>
      <div class="col">
        <strong class="path" title={projectPath}>{projectName || '未导入原稿'}</strong>
        <span class="muted">{projectAssets.length} 张原稿</span>
      </div>
    </div>
    {#if projectPath}<div class="project-meta"><span>{canvasCount} 个画布</span><span>{selectedCount} 张已选</span></div>{/if}
  </div>
</aside>

<main>
  {#if $appState.lastError !== null}
    <div class="error-banner" role="alert">
      <strong>{$appState.lastError.message}</strong>
      {#if $appState.lastError.retryable}<span class="muted">（可重试）</span>{/if}
      <button class="mini ghost" onclick={() => store.setError(null)}>关闭</button>
    </div>
  {/if}

  {#if hostMessage !== ''}
    <div class="host-banner" role="status">{hostMessage}</div>
  {/if}

  <section class="workspace">
    <!--
      Every workspace stays mounted and is hidden with `hidden`. Unmounting was what made a
      page forget its scanned assets and rebuilt plan the moment the user looked elsewhere.
      Hiding costs only the component's own state, and each page loads its expensive work
      (thumbnails, previews) lazily on its own actions.
    -->
    <div class="pane" class:active={$appState.activeWorkspace === 'sort'}>
      <SortWorkspace client={hostClient} session={session} />
    </div>
    <div class="pane" class:active={$appState.activeWorkspace === 'select'}>
      <SelectWorkspace client={hostClient} session={session} />
    </div>
    <div class="pane" class:active={$appState.activeWorkspace === 'split'}>
      <SplitWorkspace client={hostClient} session={session} />
    </div>
    <div class="pane" class:active={$appState.activeWorkspace === 'collage'}>
      <CollageWorkspace client={hostClient} session={session} active={$appState.activeWorkspace === 'collage'} />
    </div>
    <div class="pane" class:active={$appState.activeWorkspace === 'toolbox'}>
      <ToolboxWorkspace client={hostClient} session={session} />
    </div>
    <div class="pane" class:active={$appState.activeWorkspace === 'final'}>
      <FinalWorkspace client={hostClient} session={session} />
    </div>
    <div class="pane" class:active={$appState.activeWorkspace === 'batch'}>
      <BatchWorkspace client={hostClient} session={session} />
    </div>
    <div class="pane" class:active={$appState.activeWorkspace === 'cover'}>
      <CoverWorkspace client={hostClient} session={session} />
    </div>
  </section>

  <footer class="statusbar">
    <div class="sb-main">
      {#if runningJobs.length > 0}
        {#each runningJobs as job (job.jobId)}
          <div class="sb-job">
            <span class="sb-state accentdot" aria-hidden="true"></span>
            <span class="sb-name">{operationLabels[job.operation] ?? '文件任务'}</span>
            {#if jobPercent(job) !== null}
              <progress value={job.completed} max={job.total ?? 1}></progress>
              <span class="num">{jobPercent(job)}%</span>
            {:else}
              <!-- Unknown total: indeterminate bar, never a fake percentage. -->
              <progress></progress>
            {/if}
            {#if phaseLabels[job.phase]}<span class="sb-phase">{phaseLabels[job.phase]}</span>{/if}
            <span class="chip">{stateLabel(job.state)}</span>
            <button class="mini" onclick={() => cancel(job.jobId)} disabled={job.state === 'cancelling'}>
              取消
            </button>
          </div>
        {/each}
      {:else if lastFinished !== null}
        <button
          class="sb-record"
          onclick={() => (openRecord = openRecord === lastFinished.jobId ? '' : lastFinished.jobId)}
        >
          <span class="chip" class:ok={lastFinished.state === 'succeeded'} class:warn={lastFinished.state === 'partial'} class:danger={lastFinished.state === 'failed' || lastFinished.state === 'cancelled'}>
            {stateLabel(lastFinished.state)}
          </span>
          <span class="sb-name">{operationLabels[lastFinished.operation] ?? '文件任务'}</span>
          <span class="muted num">
            {records[lastFinished.jobId]?.producedPaths?.length ?? 0} 项产物
          </span>
          <span class="muted">{openRecord === lastFinished.jobId ? '收起记录' : '查看记录'}</span>
        </button>
        {#if finishedJobs.length > 1}
          <span class="muted sb-more">另有 {finishedJobs.length - 1} 条完成记录</span>
        {/if}
      {:else}
        {#if $appState.hostConnected}<span class="signal" aria-hidden="true"></span><span>就绪</span>{/if}
        {#if projectPath}<span class="muted">{projectAssets.length} 张原稿 · {selectedCount} 张已选</span>{/if}
      {/if}
    </div>
    {#if openRecordInfo !== null}
      {@const info = openRecordInfo}
      <div class="sb-detail">
        <div class="row tight">
          <span class="eyebrow">任务记录</span>
          <span>{operationLabels[info.operation] ?? '文件任务'}</span>
          <span class="chip" class:ok={info.state === 'succeeded'} class:warn={info.state === 'partial'} class:danger={info.state === 'failed' || info.state === 'cancelled'}>{stateLabel(info.state)}</span>
          {#if info.error !== undefined}
            <span class="error-text">{info.error.message}</span>
          {/if}
        </div>
        {#if (info.producedPaths ?? []).length > 0}
          <div class="produced">
            {#each (info.producedPaths ?? []).slice(0, 24) as path (path)}
              <span class="produced-item mono" title={path}>{baseName(path)}</span>
            {/each}
            {(info.producedPaths ?? []).length > 24
              ? ` …共 ${(info.producedPaths ?? []).length} 个`
              : ''}
          </div>
        {:else}
          <p class="note">没有生成文件。</p>
        {/if}
        {#if (info.warnings ?? []).length > 0}
          {#each (info.warnings ?? []) as warning, index (index)}
            <p class="warnline">{warning}</p>
          {/each}
        {/if}
        {#if (info.items ?? []).length > 0}
          <table class="flat">
            <thead><tr><th>项目</th><th>状态</th><th>说明</th></tr></thead>
            <tbody>
              {#each (info.items ?? []) as item (item.source + item.state)}
                <tr>
                  <td class="mono">{baseName(item.source)}</td>
                  <td>{stateLabel(item.state)}</td>
                  <td class="muted">{item.state === 'done' && info.operation === 'organizeOutput' ? '' : item.message ?? ''}</td>
                </tr>
              {/each}
            </tbody>
          </table>
        {/if}
      </div>
    {/if}
  </footer>
</main>

<dialog bind:this={about} class="studio-dialog" aria-label="关于漫画拼贴工作室">
  <div class="dialog-heading">
    <h2>漫画拼贴工作室</h2>
    <button class="icon-button" onclick={() => about.close()} aria-label="关闭"><StudioIcon name="close" /></button>
  </div>
  <p>选择或拖入原稿文件夹开始。画布聚焦后可用方向键翻页，用加减号缩放，按 0 适应窗口。</p>
</dialog>

<style>
  .appbar { grid-column: 1 / -1; display: flex; align-items: center; gap: 34px; padding: 0 26px; border-bottom: 1px solid var(--ccs-border); background: var(--ccs-panel); }
  .brand { width: 272px; display: flex; align-items: center; gap: 11px; flex: 0 0 auto; }
  .brand strong, .brand small { display: block; }
  .brand strong { font-family: Bahnschrift, "Arial Narrow", Arial, sans-serif; font-size: 17px; letter-spacing: .9px; line-height: 1.05; }
  .brand small { margin-top: 5px; font-size: 8px; letter-spacing: 1.3px; }
  .brand-mark { width: 33px; height: 34px; position: relative; flex-shrink: 0; }
  .brand-mark span { position: absolute; width: 20px; height: 27px; border: 1.5px solid var(--ccs-text); top: 3px; left: 0; transform: skewY(-12deg); }
  .brand-mark span:nth-child(2) { left: 8px; top: 6px; background: var(--ccs-panel); }
  .brand-mark span:nth-child(3) { left: 16px; top: 9px; width: 11px; height: 21px; background: var(--ccs-panel); border-color: var(--ccs-accent); }
  .project-crumb, .appbar-right { display: flex; align-items: center; gap: 12px; min-width: 0; }
  .project-crumb { white-space: nowrap; color: var(--ccs-muted); font-size: 11px; }
  .project-crumb .path { font: inherit; color: var(--ccs-text); }
  .appbar-right { margin-left: auto; flex: 0 0 auto; gap: 14px; }
  .sidebar { display: flex; flex-direction: column; min-height: 0; padding: 25px 15px 0; border-right: 1px solid var(--ccs-border); background: var(--ccs-sidebar); }
  .rail-head { display: flex; justify-content: space-between; align-items: baseline; padding: 0 12px 15px; font-size: 11px; color: var(--ccs-muted); }
  .rail-head .eyebrow { font-size: 8px; }
  nav { display: flex; flex-direction: column; gap: 5px; min-height: 0; overflow-y: auto; }
  .nav { position: relative; display: flex; align-items: center; text-align: left; gap: 11px; height: clamp(44px, 6.34vh, 57px); flex: 0 0 auto; padding: 0 9px; border-radius: 0; border: 1px solid transparent; background: transparent; color: var(--ccs-muted); }
  .nav:hover:not(.active) { background: var(--ccs-border-soft); border-color: transparent; color: var(--ccs-text); }
  .nav.active { background: var(--ccs-ink); color: var(--ccs-bg); border-color: var(--ccs-ink); }
  .nav-text { display: flex; flex-direction: column; gap: 2px; }
  .nav-idx { font-size: 9px; }
  .active .nav-idx { color: var(--ccs-marker); }
  .nav-latin { font-size: 8px; opacity: .84; color: inherit; }
  .marker { width: 4px; height: 4px; position: absolute; right: 12px; background: var(--ccs-marker); }
  .project-block { margin-top: auto; margin-bottom: 35px; border-top: 1px solid var(--ccs-border); padding: 16px 11px 12px; }
  .project-cover { display: flex; gap: 11px; align-items: center; margin: 14px 0 12px; min-width: 0; }
  .project-cover .col { gap: 4px; font-size: 10px; }
  .project-cover strong { font-family: inherit; font-size: 12px; font-weight: 500; color: var(--ccs-text); }
  .cover-icon { display: grid; place-items: center; width: 45px; height: 61px; flex: 0 0 auto; border: 1px solid var(--ccs-border); background: var(--ccs-canvas); color: var(--ccs-muted); overflow: hidden; }
  .cover-icon img { width: 100%; height: 100%; object-fit: contain; background: var(--ccs-inset); }
  .project-meta { display: flex; justify-content: space-between; gap: 8px; border-top: 1px solid var(--ccs-border); padding-top: 10px; font-size: 10px; }
  main, .workspace, .pane { min-width: 0; min-height: 0; }
  main { display: flex; flex-direction: column; }
  .workspace { flex: 1; position: relative; overflow: hidden; }
  .pane { display: none; height: 100%; }
  .pane.active { display: block; }
  .error-banner, .host-banner { padding: 6px var(--ccs-main-pad); border-bottom: 1px solid var(--ccs-border); font-size: 11px; }
  .error-banner { color: var(--ccs-danger); background: var(--ccs-danger-soft); display: flex; align-items: center; gap: 8px; }
  .host-banner { color: var(--ccs-warning); background: var(--ccs-warning-soft); }
  .statusbar { position: relative; min-height: 37px; padding: 0 var(--ccs-main-pad); display: flex; align-items: center; justify-content: space-between; gap: 10px; font-size: 10px; }
  .sb-main, .sb-job, .sb-record { display: flex; align-items: center; gap: 10px; min-width: 0; }
  .sb-main { overflow-x: auto; }
  .sb-record { min-height: 24px; border: 0; background: transparent; padding: 0; }
  .sb-record:hover:not(:disabled) { background: transparent; }
  .sb-name, .sb-phase { white-space: nowrap; }
  .sb-state { width: 5px; height: 5px; background: var(--ccs-accent); }
  .sb-job progress { width: 74px; height: 6px; accent-color: var(--ccs-accent); }
  .sb-phase { max-width: 220px; }
  .sb-detail { position: absolute; padding: 15px; z-index: 4; bottom: 100%; left: var(--ccs-main-pad); right: var(--ccs-main-pad); max-height: 50vh; overflow: auto; background: var(--ccs-panel); border: 1px solid var(--ccs-border); box-shadow: var(--ccs-shadow); }
  .produced { padding: 7px 0; display: flex; gap: 6px 12px; flex-wrap: wrap; }
  .produced-item { border-bottom: 1px dotted var(--ccs-border-strong); }
  .error-text { color: var(--ccs-danger); }
  @media (max-height: 750px) { .sidebar { padding-top: 15px; } .project-block { margin-bottom: 8px; } }
  @media (max-height: 650px) { .project-block { display: none; } }
  @media (max-width: 1180px) { .sidebar { padding-inline: 10px; } .brand { width: 227px; } }
  @media (max-width: 1010px) {
    .sidebar { padding-inline: 7px; }
    .nav { justify-content: center; padding: 0; }
    .nav-idx, .nav-text, .rail-head, .project-block, .sb-more, .sb-phase { display: none; }
    .marker { right: 4px; }
  }
  @media (max-width: 760px) {
    .appbar { padding: 0 12px; gap: 10px; }
    .brand { width: auto; }
    .project-crumb { display: none; }
  }
</style>
