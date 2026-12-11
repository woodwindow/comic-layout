<script lang="ts">
  /**
   * 最终整理 workspace.
   *
   * The operational chain is the legacy one, and it is deliberately NOT the concept mock-up's
   * image grid (see 07-用户修订与工作区职责.md §3):
   *
   *   1. pick a root directory;
   *   2. the HOST scans its first-level directories whose name contains "temp", in natural
   *      order, and returns them with an opaque candidate id;
   *   3. the user marks each candidate keep / isolate;
   *   4. the target and the quarantine directory are chosen with real dialogs;
   *   5. the HOST builds and keeps a plan, and returns its id and version;
   *   6. the user confirms, and execution names THAT plan — never a re-sent item list.
   *
   * Step 6 is the P0 defect this page used to have. It used to send `path + keep` twice: once
   * to preview and once to run. Nothing compared the two, so a directory replaced between
   * them, or a same-named target created in between, was executed differently from what the
   * user approved. Now the only thing the page may send at execution is the plan id, and the
   * host re-verifies sources, destinations and conflicts against the plan it kept. When they
   * no longer match the host answers SOURCE_CHANGED and this page says so in the user's
   * language and asks for a fresh preview.
   */
  import Card from './Card.svelte';
  import PageHeader from '../components/PageHeader.svelte';
  import {
    HostClient,
    describeError,
    HostError,
    type JobItemResult,
    type OrganizeCandidate,
    type OrganizePlan,
  } from '../lib/hostClient';
  import { baseName, type ProjectSession } from '../lib/session';

  interface Props {
    client: HostClient | null;
    session: ProjectSession;
  }

  let { client, session }: Props = $props();

  const saved = session.state('final');

  let rootGrant = $state(saved.inputGrant);
  let targetGrant = $state(saved.outputGrant);
  let quarantineGrant = $state(saved.quarantineGrant);

  let candidates = $state<OrganizeCandidate[]>([]);
  /** Which candidates are kept. Everything else is marked for isolation. */
  let keepSet = $state<Set<string>>(new Set());
  let backupExisting = $state(false);
  let plan = $state<OrganizePlan | null>(null);
  let results = $state<JobItemResult[]>([]);
  let warnings = $state<string[]>([]);
  let status = $state('');
  let busy = $state(false);
  let progress = $state('');
  /** Set when the host refused the plan because the filesystem moved on. */
  let planStale = $state('');
  let spentPlanId = $state('');
  let jobId = $state('');
  const teardown = { cancelled: false };

  $effect(() => {
    return () => {
      teardown.cancelled = true;
    };
  });

  const keepCount = $derived(candidates.filter((entry) => keepSet.has(entry.candidateId)).length);
  const isolateCount = $derived(candidates.length - keepCount);
  const hasPlanId = $derived(
    plan !== null && plan.planId !== undefined && plan.planId !== '' && plan.executable !== false,
  );
  /** A plan is required before executing: this is the operation preview the docs demand. */
  const canExecute = $derived(
    hasPlanId &&
      plan?.planId !== spentPlanId &&
      targetGrant !== null &&
      (isolateCount === 0 || quarantineGrant !== null) &&
      !busy,
  );
  /** How many planned operations would actually run. */
  const executableCount = $derived(
    plan === null
      ? 0
      : plan.operations.filter((operation) => operation.state !== 'skipped').length,
  );

  async function pickRoot(): Promise<void> {
    if (client === null) {
      status = '暂时无法访问文件，请重新打开应用。';
      return;
    }
    busy = true;
    status = '正在打开文件夹选择…';
    try {
      const grants = await client.pickDirectory('input');
      const grant = grants.find((entry) => entry.purpose === 'input');
      if (grant === undefined) {
        status = rootGrant === null ? '尚未选择根目录。' : '已取消选择，保留原根目录。';
        return;
      }
      rootGrant = grant;
      session.setInputGrant('final', grant);
      // A new root invalidates everything that referred to the old one.
      candidates = [];
      keepSet = new Set();
      plan = null;
      planStale = '';
      results = [];
      warnings = [];
      await scan();
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function scan(): Promise<void> {
    if (client === null || rootGrant === null) {
      return;
    }
    busy = true;
    status = '正在扫描根目录…';
    try {
      const result = await client.scanOrganizeCandidates(rootGrant.grantId);
      candidates = result.candidates;
      // Default to "isolate" (nothing kept): the user opts in to keeping, so an untouched
      // list never claims anything was preserved.
      keepSet = new Set();
      plan = null;
      planStale = '';
      results = [];
      warnings = [];
      status =
        candidates.length === 0
          ? '该根目录下没有名称包含 temp 的一级文件夹。'
          : `找到 ${candidates.length} 个候选目录（名称包含 temp，自然排序）。`;
    } catch (error) {
      candidates = [];
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function pickTarget(): Promise<void> {
    if (client === null) {
      return;
    }
    busy = true;
    try {
      const grants = await client.pickDirectory('output');
      const grant = grants.find((entry) => entry.purpose === 'output');
      if (grant === undefined) {
        status = targetGrant === null ? '尚未选择目标目录。' : '已取消选择，保留原目标目录。';
        return;
      }
      targetGrant = grant;
      session.setOutputGrant('final', grant);
      plan = null;
      planStale = '';
      status = `目标目录：${grant.path}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function pickQuarantine(): Promise<void> {
    if (client === null) {
      return;
    }
    busy = true;
    try {
      const grants = await client.pickDirectory('output');
      const grant = grants.find((entry) => entry.purpose === 'output');
      if (grant === undefined) {
        status = quarantineGrant === null ? '尚未选择隔离目录。' : '已取消选择，保留原隔离目录。';
        return;
      }
      // A quarantine directory identical to the target would put "isolated" items beside the
      // kept ones, which defeats the purpose.
      if (targetGrant !== null && grant.path === targetGrant.path) {
        status = '隔离目录不能与目标目录相同。';
        return;
      }
      quarantineGrant = grant;
      session.setQuarantineGrant('final', grant);
      plan = null;
      planStale = '';
      status = `隔离目录：${grant.path}`;
    } catch (error) {
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  function toggle(candidateId: string): void {
    const next = new Set(keepSet);
    if (next.has(candidateId)) {
      next.delete(candidateId);
    } else {
      next.add(candidateId);
    }
    keepSet = next;
    // Any change to the intent invalidates the plan computed from it.
    plan = null;
    planStale = '';
  }

  function setAll(keep: boolean): void {
    keepSet = keep ? new Set(candidates.map((entry) => entry.candidateId)) : new Set();
    plan = null;
    planStale = '';
  }

  function items(): { path: string; keep: boolean }[] {
    return candidates.map((entry) => ({
      path: entry.path,
      keep: keepSet.has(entry.candidateId),
    }));
  }

  async function previewPlan(): Promise<void> {
    if (client === null) {
      return;
    }
    if (targetGrant === null) {
      status = '请先选择目标目录。';
      return;
    }
    if (candidates.length === 0) {
      status = '没有可整理的候选目录。';
      return;
    }
    if (isolateCount > 0 && quarantineGrant === null) {
      status = '存在未保留的目录，必须先选择隔离目录；本程序不会永久删除用户数据。';
      return;
    }
    busy = true;
    status = '正在生成整理预览…';
    planStale = '';
    results = [];
    try {
      const built = await client.planOrganize({
        outputGrantId: targetGrant.grantId,
        ...(quarantineGrant !== null ? { quarantineGrantId: quarantineGrant.grantId } : {}),
        backupExisting,
        items: items(),
      });
      plan = built;
      warnings = built.warnings;
      if (built.executable === false) {
        status = `没有可以执行的操作：${built.skipped} 个候选被跳过，原因见下表。`;
      } else {
        status = `预览就绪：保留 ${built.kept} 个，隔离 ${built.isolated} 个，跳过 ${built.skipped} 个。`;
      }
    } catch (error) {
      plan = null;
      status = describeError(error);
    } finally {
      busy = false;
    }
  }

  async function execute(): Promise<void> {
    if (client === null || !canExecute || plan?.planId === undefined) {
      status = '请先生成并检查整理预览。';
      return;
    }
    busy = true;
    status = '正在整理…';
    progress = '';
    results = [];
    planStale = '';
    try {
      // Only the plan id and version travel. The page cannot describe a different operation
      // from the one it showed, because it does not send an operation at all.
      const accepted = await client.runOrganize(plan.planId, plan.planVersion ?? 1);
      spentPlanId = plan.planId;
      jobId = accepted.jobId;
      const info = await client.waitForJob(accepted.jobId, {
        signal: teardown,
        onProgress: (snapshot) => {
          if (!teardown.cancelled) {
            progress =
              `整理中：${snapshot.completed}` +
              (snapshot.total !== null ? `/${snapshot.total}` : '');
          }
        },
      });
      results = info.items ?? [];
      if (info.warnings !== undefined) {
        warnings = [...warnings, ...info.warnings];
      }
      // Each terminal state gets its own message. "partly worked" must never read as done.
      switch (info.state) {
        case 'succeeded':
          status = `整理完成：移动 ${info.producedPaths?.length ?? 0} 个目录。`;
          break;
        case 'partial':
          status = `整理部分完成：${info.error?.message ?? '部分目录未能整理'}。请查看逐项结果。`;
          break;
        case 'cancelled':
          status = '整理已取消：已完成的移动已保留，未开始的项目未受影响。';
          break;
        default:
          status = `整理失败：${info.error?.message ?? '没有目录被移动'}。`;
          break;
      }
    } catch (error) {
      // The host refuses a plan whose sources or targets moved on. Say that in the user's
      // terms, mark the plan unusable, and require a fresh preview rather than retrying.
      if (error instanceof HostError && error.code === 'SOURCE_CHANGED') {
        planStale =
          '预览之后来源或目标发生了变化，执行已停止。' +
          (error.details !== undefined ? `（${error.details}）` : '');
        status = '计划已过期：请重新扫描并生成预览。此前的预览没有执行任何移动。';
        plan = null;
      } else if (error instanceof HostError && error.code === 'STALE_VERSION') {
        planStale = '该计划已失效或已执行过。';
        status = '计划已失效：请重新扫描并生成预览。';
        plan = null;
      } else {
        status = describeError(error);
      }
    } finally {
      jobId = '';
      busy = false;
      progress = '';
    }
  }

  /** After a run (or a refusal) the intent is spent: force a re-scan before another attempt. */
  async function rescanAfterRun(): Promise<void> {
    plan = null;
    planStale = '';
    await scan();
  }

  async function cancel(): Promise<void> {
    if (!client || !jobId) return;
    try {
      await client.cancelJob(jobId);
      status = '正在取消整理…';
    } catch (error) {
      status = describeError(error);
    }
  }

  function formatBytes(bytes: number): string {
    if (bytes <= 0) return '0 B';
    const units = ['B', 'KiB', 'MiB', 'GiB'];
    let value = bytes;
    let unit = 0;
    while (value >= 1024 && unit < units.length - 1) {
      value /= 1024;
      unit += 1;
    }
    return `${value.toFixed(unit === 0 ? 0 : 1)} ${units[unit]}`;
  }

  function outcomeLabel(state: string): string {
    switch (state) {
      case 'done':
        return '已完成';
      case 'skipped':
        return '已跳过';
      case 'failed':
        return '失败';
      case 'notAttempted':
        return '未执行';
      default:
        return state;
    }
  }
</script>

<div class="final">
  <PageHeader
    index="06"
    latin="ORGANIZE"
    title="最终整理"
    subtitle="核对待整理目录的来源、动作和去向，再确认移动。"
  >
    {#snippet actions()}
      <button class="primary" onclick={pickRoot} disabled={busy}>
        {rootGrant === null ? '选择根目录并扫描' : '更换根目录'}
      </button>
      {#if rootGrant !== null}
        <button onclick={scan} disabled={busy}>重新扫描</button>
      {/if}
    {/snippet}
    {#snippet meta()}
      <span>{candidates.length} 个候选目录</span>
      {#if rootGrant}<span class="path muted" title={rootGrant.path}>{rootGrant.path}</span>{/if}
    {/snippet}
  </PageHeader>

  <div class="layout workspace-layout">
  <section class="stage workspace-pane" aria-label="整理清单">
  <header class="bar"><strong>整理清单</strong><span class="muted mono">保留 {keepCount} · 隔离 {isolateCount}</span></header>
  <div class="body scroll">
    {#if rootGrant === null}
      <div class="empty">
        <strong>尚未选择根目录</strong>
        <span>选择根目录后，查找名称包含 temp 的一级文件夹。</span>
      </div>
    {:else}
      {#if candidates.length === 0}
        <div class="empty">
          <strong>没有候选目录</strong>
          <span>该根目录下没有名称包含 temp 的一级文件夹。</span>
        </div>
      {:else}
        <Card title="候选目录" subtitle="默认全部隔离；勾选「保留」的项目会移入目标目录。">
          {#snippet meta()}
            <span class="num">保留 {keepCount}</span>
            <span class="num">隔离 {isolateCount}</span>
          {/snippet}
          {#snippet actions()}
            <button class="mini" onclick={() => setAll(true)} disabled={busy}>全部保留</button>
            <button class="mini" onclick={() => setAll(false)} disabled={busy}>全部隔离</button>
          {/snippet}

          <table class="flat candidates">
            <thead>
              <tr>
                <th class="col-intent">意图</th>
                <th>源目录</th>
                <th>预定去向</th>
                <th class="col-num">文件</th>
                <th class="col-num">大小</th>
              </tr>
            </thead>
            <tbody>
              {#each candidates as candidate (candidate.candidateId)}
                {@const destination = keepSet.has(candidate.candidateId) ? targetGrant : quarantineGrant}
                <tr class:keep={keepSet.has(candidate.candidateId)}>
                  <td class="col-intent">
                    <button
                      class="intent"
                      class:on={keepSet.has(candidate.candidateId)}
                      onclick={() => toggle(candidate.candidateId)}
                      disabled={busy}
                      aria-pressed={keepSet.has(candidate.candidateId)}
                    >
                      {keepSet.has(candidate.candidateId) ? '保留' : '隔离'}
                    </button>
                  </td>
                  <td class="mono name" title={candidate.path}>{candidate.name}</td>
                  <td class="dest" title={destination?.path ?? ''}>{destination?.path ?? '待选择'}</td>
                  <td class="col-num num">{candidate.fileCount}</td>
                  <td class="col-num num">{formatBytes(candidate.totalBytes)}</td>
                </tr>
              {/each}
            </tbody>
          </table>
        </Card>

        {#if planStale !== ''}
          <div class="dangerline stale">
            <strong>计划已过期</strong>
            <span>{planStale}</span>
            <button class="mini" onclick={rescanAfterRun} disabled={busy}>重新扫描并预览</button>
          </div>
        {/if}

        {#if plan !== null}
          {@const shown = plan}
          <Card
            title="操作预览"
            subtitle="执行前校验来源与目标。"
          >
            {#snippet meta()}
              <span class="num">保留 {shown.kept}</span>
              <span class="num">隔离 {shown.isolated}</span>
              <span class="num">跳过 {shown.skipped}</span>
            {/snippet}
            {#if shown.executable === false}
              <p class="dangerline">
                没有可以执行的操作：所有候选都被跳过。修正冲突后重新生成预览。
              </p>
            {/if}
              <table class="flat ops">
                <thead>
                  <tr>
                    <th class="col-intent">动作</th>
                    <th>源目录</th>
                    <th>目标位置</th>
                    <th>备份／原因</th>
                  </tr>
                </thead>
                <tbody>
                  {#each shown.operations as operation (operation.source)}
                    <tr class:skipped={operation.state === 'skipped'}>
                      <td class="col-intent">
                        <span class="chip" class:accent={operation.action === 'keep'}>
                          {operation.action === 'keep' ? '保留' : '隔离'}
                        </span>
                      </td>
                      <td class="mono name" title={operation.source}>{baseName(operation.source)}</td>
                      <td class="mono dest">
                        {operation.destination || '—'}
                      </td>
                      <td class="mono backup muted">
                        {operation.reason || operation.backupPath || '—'}
                      </td>
                    </tr>
                  {/each}
                </tbody>
              </table>
          </Card>
        {/if}

        {#if results.length > 0}
          <Card title="逐项结果">
            <table class="flat ops">
              <thead>
                <tr><th class="col-intent">状态</th><th>源目录</th><th>说明</th><th>实际去向</th></tr>
              </thead>
              <tbody>
                {#each results as item (item.source + item.state)}
                  <tr
                    class:failed={item.state === 'failed'}
                    class:skipped={item.state === 'skipped' || item.state === 'notAttempted'}
                  >
                    <td class="col-intent">
                      <span
                        class="chip"
                        class:ok={item.state === 'done'}
                        class:danger={item.state === 'failed'}
                      >
                        {outcomeLabel(item.state)}
                      </span>
                    </td>
                    <td class="mono name" title={item.source}>{baseName(item.source)}</td>
                    <td class="muted">{item.state === 'done' ? '' : item.message ?? ''}</td>
                    <td class="mono dest muted">{item.state === 'done' ? item.destination ?? '' : '—'}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          </Card>
        {/if}
      {/if}
    {/if}

    {#each warnings as warning, index (index)}
      <p class="warnline">{warning}</p>
    {/each}
  </div>
  <footer class="bar"><span role="status">{progress || status}</span>{#if jobId}<button onclick={cancel}>取消整理</button>{/if}</footer>
  </section>

  <aside class="settings inspector-pane" aria-label="整理设置">
    <header class="bar"><strong>整理设置</strong></header>
    <div class="pickers scroll">
      <div class="picker">
        <span class="label">保留项去向</span>
        <button onclick={pickTarget} disabled={busy}>选择目标目录</button>
        {#if targetGrant}<span class="dest" title={targetGrant.path}>{targetGrant.path}</span>{/if}
      </div>
      <div class="picker">
        <span class="label">隔离项去向</span>
        <button onclick={pickQuarantine} disabled={busy}>选择隔离目录</button>
        {#if quarantineGrant}<span class="dest" title={quarantineGrant.path}>{quarantineGrant.path}</span>{/if}
      </div>
      <label class="check">
        <input type="checkbox" bind:checked={backupExisting} disabled={busy}
          onchange={() => { plan = null; planStale = ''; }} />同名目录先备份
      </label>
      <button onclick={previewPlan} disabled={busy || !candidates.length || !targetGrant || (isolateCount > 0 && !quarantineGrant)}>生成整理预览</button>
      {#if plan !== null}<span class="num muted">可执行 {executableCount} · 跳过 {plan.skipped}</span>{/if}
      <button class="primary" onclick={execute} disabled={!canExecute}>确认执行</button>
    </div>
  </aside>
  </div>
</div>

<style>
  .final {
    display: flex;
    flex-direction: column;
    width: 100%;
    height: 100%;
    min-height: 0;
    padding-inline: var(--ccs-main-pad);
    overflow: hidden;
  }

  .layout { flex: 1; min-height: 0; }
  .stage, .settings { display: flex; flex-direction: column; min-height: 0; }
  .bar { display: flex; justify-content: space-between; align-items: center; min-height: 44px; gap: 10px; padding: 8px 16px; border-bottom: 1px solid var(--ccs-border); }
  footer.bar { border-top: 1px solid var(--ccs-border); border-bottom: 0; font-size: 11px; }
  .body {
    display: flex;
    flex-direction: column;
    gap: 10px;
    flex: 1;
    min-height: 0;
    padding: 14px;
  }

  .candidates,
  .ops {
    width: 100%;
  }

  .col-intent {
    width: 74px;
  }

  .col-num {
    width: 76px;
    text-align: right;
  }

  .intent {
    min-height: 22px;
    padding: 0 8px;
    font-size: 10.5px;
    width: 58px;
  }

  .intent.on {
    background: var(--ccs-accent-soft);
    border-color: var(--ccs-accent);
    color: var(--ccs-accent-ink);
    font-weight: 600;
  }

  tr.keep td.name {
    color: var(--ccs-text);
    font-weight: 600;
  }

  tr.skipped td.name,
  tr.skipped td.dest {
    color: var(--ccs-muted);
  }

  tr.failed td {
    color: var(--ccs-danger);
  }

  .name {
    word-break: break-all;
  }

  .dest,
  .backup {
    font-size: 10.5px;
    word-break: break-all;
  }

  .pickers {
    display: flex;
    flex-direction: column;
    gap: 14px;
    padding: 14px 16px;
    min-height: 0;
  }

  .picker {
    display: flex;
    flex-direction: column;
    gap: 8px;
    min-width: 0;
  }

  .stale {
    display: flex;
    align-items: center;
    gap: 10px;
    flex-wrap: wrap;
  }

</style>
