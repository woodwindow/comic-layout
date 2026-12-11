<script lang="ts">
  import { onMount, tick, untrack } from 'svelte';
  import PageHeader from '../components/PageHeader.svelte';
  import Icon from '../components/StudioIcon.svelte';
  import { describeError, type CanvasPage, type DirectoryGrant, type HostClient,
           type ImpositionResult, type OutputPreflight, type PreviewResult, type ReadingPage, type ScannedAsset } from '../lib/hostClient';
  import { findBridge } from '../lib/protocol';
  import { baseName, recipeParams, restoreCollageRecipe, type CollageRecipe, type PageOption, type ProjectSession } from '../lib/session';
  import { retainOriginalOrder, useSequenceInCollage } from './originalSource';

  let { client, session, active = true }: {client: HostClient | null; session: ProjectSession; active?: boolean} = $props();

  const papers = ['A', 'B', 'C'].map((series) => ({
    label: series + ' 系列', values: Array.from({ length: 11 }, (_, index) => series + index),
  })).concat({ label: '开本规格', values: ['全开', '对开', '4开', '8开', '16开', '32开', '64开'] });
  const modes = ['自然顺序', '骑马钉', '单页装订（竖版）'];
  const printOrders = ['正常顺序', '双页打印', '单页打印'];
  const blankReasons = { chapter: '章节起始补白', signature: '印帖补白', canvas: '纸面补白', legacy_batch: '旧版批处理补白' };
  const fitLabels = { fill: '填满裁切', contain: '完整保留', gutter: '靠中缝' };
  const advancedFields = [
    ['margin', '页面边距'], ['spacing', '图片间距'], ['pageFontSize', '页码字号'],
    ['pageOffsetX', '页码水平偏移'], ['pageOffsetY', '页码垂直偏移'],
  ] as const;
  const pad = (n: number) => String(n).padStart(2, '0');
  const folderName = (path: string) => baseName(path.replace(/[\\/]+$/, '')) || path;
  const assetKey = (asset: ScannedAsset) => asset.projectAssetId ?? asset.path;

  interface ProjectAsset {
    assetId: string;
    displayName: string;
    path: string;
    directorySourcePath: string;
    width: number;
    height: number;
    sizeBytes: number;
    fileId: string | null;
    linkState: 'linked' | 'missing' | 'changed';
  }

  interface LoadedProject {
    projectId: string;
    title: string;
    activeWorkspace: string;
    assets: ProjectAsset[];
    orderedAssetIds: string[];
    selectedAssetIds: string[];
    warnings: string[];
    recipes: { collage: Partial<CollageRecipe> & { pageOptions?: PageOption[] }; cover: Record<string, unknown> };
  }

  const initial = untrack(() => session.state('collage'));
  let input = $state(initial.inputGrant);
  let output = $state(initial.outputGrant);
  let assets = $state(initial.assets);
  let skipped = $state(initial.skipped);
  let recipe = $state<CollageRecipe>({ ...initial.recipe });
  let options = $state<Record<string, Omit<PageOption, 'sourceIndex'>>>({});
  let plan = $state(initial.plan);
  let builtRecipe = $state<CollageRecipe | null>(null);
  let painted = $state<PreviewResult | null>(null);
  let paintedDpi = $state<number | null>(null);
  let paintedSize = $state('');
  let canvasIndex = $state(0);
  let readingIndex = $state(0);
  let readingAnchor: CanvasPage | undefined;
  let view = $state<'print' | 'reading' | 'sequence'>('print');
  let zoom = $state(1);
  let fitted = $state(true);
  let viewportWidth = $state(0);
  let viewportHeight = $state(0);
  let filmStrip = $state<HTMLDivElement>();
  let shared = $state(false);
  let openedProject = $state<{ path: string; fileId: string; data: LoadedProject; order: string[] } | null>(null);
  let scanning = $state(false);
  let dropping = $state(false);
  let dialogPending = $state(false);
  let exporting = $state(false);
  let building = $state(false);
  let loading = $state(false);
  let dirty = $state(false);
  let error = $state('');
  let status = $state('');
  let preflight = $state<OutputPreflight | null>(null);
  let checking = $state(false);
  let allowLegacyIssue = $state(false);
  let exportDialog: HTMLDialogElement;
  let sourceDialog: HTMLDialogElement;
  let compareDialog: HTMLDialogElement;
  let sourceIndex = $state(0);
  let exportResult = $state<{ directory: DirectoryGrant; paths: string[]; pdfPaths: string[] } | null>(null);
  let canvasThumbs = $state<Record<number, string>>({});
  let sourceThumbs = $state<Record<string, string>>({});
  let buildTimer: ReturnType<typeof setTimeout> | undefined;
  let previewGeneration = 0;
  let scanGeneration = 0;
  let observedAssets = initial.assets;
  let observedGrant = initial.inputGrant?.grantId;
  let unmounted = false;
  const thumbPending = new Set<string>();
  const sourcePending = new Set<string>();

  const readingPages = $derived(plan?.readingPages ?? []);
  const currentCanvas = $derived(plan?.canvases[canvasIndex]);
  const readGroup = $derived(readingPages.slice(readingIndex, readingIndex + (readingIndex === 0 ? 1 : 2)));
  const rtl = $derived((builtRecipe ?? recipe).readingDirection === 'japanese');
  const spread = $derived(readGroup.length === 2 && rtl ? [...readGroup].reverse() : readGroup);
  const pickedAsset = $derived(assets[sourceIndex]);
  const sourceOption = $derived(pickedAsset ? options[assetKey(pickedAsset)] : undefined);
  const editableMark = $derived(recipe.impositionVersion === 'corrected' && pickedAsset !== undefined);
  const sequenceCount = $derived(plan?.canvasCount ?? 0);
  const sourceName = $derived(input ? folderName(input.path) : openedProject?.data.title || (openedProject ? baseName(openedProject.path) : '未选择原稿'));
  const currentPages = $derived(view === 'reading' ? readGroup : currentCanvas?.pages ?? []);
  const corrected = $derived(recipe.impositionVersion === 'corrected');
  const isSaddleStitch = $derived(recipe.baseMode === '骑马钉');
  const sideSlots = $derived(recipe.orientation === 'portrait' ? 4 : 2);
  const canExport = $derived(client !== null && plan !== null && !scanning && !building && !loading &&
    !dirty && !exporting && !error && painted !== null &&
    (painted.planId === undefined || painted.planId === plan.planId) &&
    (painted.canvasIndex === undefined || painted.canvasIndex === canvasIndex));
  const exportReady = $derived(canExport && !checking && preflight?.ok === true && output !== null &&
    (!openedProject || skipped.length === 0) &&
    (plan?.audit?.ok !== false || (recipe.impositionVersion === 'legacy' && allowLegacyIssue)));
  const mmText = $derived(plan?.paperWidthMm && plan?.paperHeightMm
    ? plan.paperWidthMm + ' × ' + plan.paperHeightMm + ' mm' : '');
  const ratio = $derived(view === 'reading' ? (spread.length > 1 ? 1.414 : 0.707)
    : (painted ? painted.width / painted.height : 1.414));
  const fitWidth = $derived(Math.max(1, Math.min(viewportWidth - 50, (viewportHeight - 50) * ratio, 700)));

  onMount(() => {
    const unsubscribe = session.subscribe(() => {
      const state = session.state('collage');
      output = state.outputGrant;
      shared = session.getSourceInput() !== null;
      if (state.assets === observedAssets && state.inputGrant?.grantId === observedGrant) return;
      observedAssets = state.assets;
      observedGrant = state.inputGrant?.grantId;
      input = state.inputGrant;
      assets = state.assets;
      skipped = state.skipped;
      plan = null;
      builtRecipe = null;
      painted = null;
      paintedDpi = null;
      paintedSize = '';
      canvasThumbs = {};
      sourceThumbs = {};
      sourceIndex = 0;
      canvasIndex = 0;
      readingIndex = 0;
      readingAnchor = undefined;
      if (state.inputGrant) {
        openedProject = null;
        options = Object.fromEntries(state.assets.flatMap((asset) => asset.splitPart
          ? [[assetKey(asset), { splitPart: asset.splitPart, fit: 'gutter' as const }]]
          : []));
      }
      exportResult = null;
      view = 'print';
      fitZoom();
      status = input && assets.length === 0 ? '该目录没有可用的原稿。' : '';
      queueBuild(0);
    });
    if (initial.assets.length) queueBuild(0);
    return () => {
      unmounted = true;
      previewGeneration += 1;
      scanGeneration += 1;
      clearTimeout(buildTimer);
      unsubscribe();
    };
  });

  $effect(() => client?.onEvent((event) => {
    if (!active || event.event !== 'assets.directoryDropped') return;
    const grant = event.payload.grant as DirectoryGrant | undefined;
    if (grant?.purpose === 'input' && !exporting) void scanFolder(grant);
    else if (typeof event.payload.error === 'string') status = event.payload.error;
  }));

  $effect(() => {
    if (!active || view !== 'reading') return;
    for (const page of spread) if (!page.blank) void untrack(() => loadSourceThumb(page.assetPath));
  });

  $effect(() => {
    const strip = filmStrip;
    const index = canvasIndex;
    if (!active || view !== 'print' || !strip) return;
    void tick().then(() => {
      const tile = strip.children.item(index);
      if (!(tile instanceof HTMLElement)) return;
      const clip = strip.getBoundingClientRect();
      const bounds = tile.getBoundingClientRect();
      if (bounds.left < clip.left) strip.scrollLeft += bounds.left - clip.left - 3;
      if (bounds.right > clip.right) strip.scrollLeft += bounds.right - clip.right + 3;
    });
  });

  async function chooseInput() {
    if (!client || dialogPending || exporting) return;
    dialogPending = true;
    let chosen: DirectoryGrant | undefined;
    try { chosen = (await client.pickDirectory('input')).find((grant) => grant.purpose === 'input'); }
    catch (reason) { status = describeError(reason); }
    finally { dialogPending = false; }
    if (chosen) await scanFolder(chosen);
  }

  async function scanFolder(grant: DirectoryGrant) {
    if (!client) return;
    const scan = ++scanGeneration;
    scanning = true;
    status = '正在扫描原稿…';
    try {
      const result = await client.scan(grant.grantId, 'collage', true);
      if (scan === scanGeneration) {
        session.setCollageInput(grant, retainOriginalOrder(session, grant, result.assets), result.skipped);
      }
    } catch (reason) {
      if (scan === scanGeneration) status = describeError(reason);
    } finally {
      if (scan === scanGeneration) scanning = false;
    }
  }

  async function chooseOutput() {
    if (!client || dialogPending || exporting) return;
    dialogPending = true;
    try {
      const grant = (await client.pickDirectory('output')).find((candidate) => candidate.purpose === 'output');
      if (grant) session.setOutputGrant('collage', grant);
    } catch (reason) { status = describeError(reason); }
    finally { dialogPending = false; }
  }

  function onDrag(event: DragEvent) {
    if (!event.dataTransfer?.types.includes('Files') || exporting) return;
    event.preventDefault();
    event.dataTransfer.dropEffect = 'copy';
    dropping = true;
  }

  function onDragLeave(event: DragEvent) {
    const next = event.relatedTarget;
    if (next instanceof Node && (event.currentTarget as HTMLElement).contains(next)) return;
    dropping = false;
  }

  async function onDrop(event: DragEvent) {
    event.preventDefault();
    dropping = false;
    if (exporting) return;
    const bridge = findBridge();
    const items = Array.from(event.dataTransfer?.items ?? []).filter((item) => item.kind === 'file');
    if (items.length !== 1 || !bridge?.postMessageWithAdditionalObjects) {
      status = '请拖入一个原稿文件夹，或点击「导入原稿」。';
      return;
    }
    const item = items[0] as DataTransferItem & { getAsFileSystemHandle?: () => Promise<unknown> };
    const file = item.getAsFile();
    const send = (object: unknown) => bridge.postMessageWithAdditionalObjects!('ccs.directoryDrop', [object]);
    try { if (file) { send(file); return; } } catch { /* Try the filesystem handle. */ }
    try {
      const handle = await item.getAsFileSystemHandle?.();
      if (handle) { send(handle); return; }
    } catch { /* Picker remains available. */ }
    status = '未从拖放取得文件夹，请点击「导入原稿」。';
  }

  function adoptSource() {
    const source = session.getSourceInput();
    if (source) useSequenceInCollage(session, source.grant, source.assets, source.skipped);
  }

  function replaceRecipe(next: CollageRecipe) {
    recipe = next;
    session.setRecipe('collage', { ...recipe });
    queueBuild();
  }

  function updateRecipe(partial: Partial<CollageRecipe>) {
    replaceRecipe({ ...recipe, ...partial });
  }

  function updateSheetCount(input: HTMLInputElement) {
    const minimum = corrected ? 1 : 2;
    const count = input.valueAsNumber;
    if (!Number.isInteger(count) || count < minimum || count > 10000) {
      input.value = String(recipe.sheetsPerGroup);
      return;
    }
    updateRecipe({ sheetsPerGroup: count });
  }

  function changeVersion(version: CollageRecipe['impositionVersion']) {
    updateRecipe({ impositionVersion: version, sheetsPerGroup: Math.max(version === 'legacy' ? 2 : 1, recipe.sheetsPerGroup) });
  }

  function setOption(partial: Omit<PageOption, 'sourceIndex'>) {
    if (!pickedAsset || !editableMark) return;
    const key = assetKey(pickedAsset);
    options = { ...options, [key]: { ...options[key], ...partial } };
    session.bumpEpoch('collage');
    queueBuild();
  }

  function wireOptions(): PageOption[] {
    return assets.flatMap((asset, index) => {
      const option = options[assetKey(asset)];
      return option ? [{ ...option, sourceIndex: index + 1 }] : [];
    });
  }

  function pageLabel(page: CanvasPage) {
    return page.blank ? blankReasons[page.blankReason ?? 'canvas']
      : baseName(page.assetPath) + (page.splitPart ? ' · ' + (page.splitPart === 'left' ? '左半' : '右半') : '');
  }

  function pageSourceIndex(page: CanvasPage) {
    return page.sourceIndex ? page.sourceIndex - 1 : assets.findIndex((asset) => asset.path === page.assetPath);
  }

  function versionName(version: string) {
    return version === 'legacy' ? '旧版兼容' : '修正排页';
  }

  function sideName(side: 'front' | 'back' | null) {
    return side === 'front' ? '正面' : side === 'back' ? '背面' : '单面';
  }

  function comparedPage(page: CanvasPage | null, side: 'front' | 'back' | null) {
    if (!page) return '无此页槽';
    const decorations = page.blank ? [] : [
      page.fit ? fitLabels[page.fit] : '',
      page.fitRegion === 'half_sheet' ? '占用半纸或象限' : '',
      page.chapterStart ? '章首页' : '',
    ];
    return [sideName(side), pageLabel(page), ...decorations].filter(Boolean).join(' · ');
  }

  function currentAnchor() {
    const pages = view === 'reading' ? readGroup : currentCanvas?.pages ?? [];
    if (view === 'reading' && readingAnchor && plan) {
      const index = readingLocation(plan, readingAnchor);
      if (index >= readingIndex && index < readingIndex + pages.length) return readingPages[index];
    }
    return pages.find((page) => !page.blank && pageSourceIndex(page) === sourceIndex) ?? pages.find((page) => !page.blank);
  }

  function readingLocation(result: ImpositionResult, anchor: CanvasPage | undefined) {
    if (!anchor) return -1;
    const pages = result.readingPages ?? [];
    const sameSource = (page: ReadingPage) => !page.blank && (anchor.sourceIndex
      ? page.sourceIndex === anchor.sourceIndex : page.assetPath === anchor.assetPath);
    const sameCrop = pages.findIndex((page) => sameSource(page) && page.splitPart === anchor.splitPart);
    return sameCrop >= 0 ? sameCrop : pages.findIndex(sameSource);
  }

  function canvasLocation(result: ImpositionResult, anchor: CanvasPage | undefined, logical: number) {
    if (!anchor) return -1;
    const locations = result.readingPages?.[logical]?.locations ?? [];
    return locations.find((location) => location.canvasIndex === canvasIndex)?.canvasIndex ??
      locations[0]?.canvasIndex ?? result.canvases.findIndex((canvas) =>
      canvas.pages.some((page) => !page.blank && (anchor.sourceIndex
        ? page.sourceIndex === anchor.sourceIndex : page.assetPath === anchor.assetPath)));
  }

  const constrain = (index: number, count: number) => Math.max(0, Math.min(index, count - 1));
  const readingStart = (index: number) => index <= 0 ? 0 : index - ((index - 1) % 2);

  function queueBuild(delay = 200) {
    clearTimeout(buildTimer);
    previewGeneration += 1;
    error = '';
    dirty = assets.length > 0;
    building = dirty;
    loading = false;
    if (dirty) buildTimer = setTimeout(buildPlan, delay);
  }

  async function buildPlan() {
    if (!client || !assets.length || unmounted) return;
    const generation = ++previewGeneration;
    const epoch = session.state('collage').planEpoch;
    const requestedRecipe = { ...recipe };
    try {
      const result = await client.buildImposition(assets.map((asset) => asset.path), {
        ...recipeParams(requestedRecipe), compareVersions: true,
        pageOptions: requestedRecipe.impositionVersion === 'corrected' ? wireOptions() : [],
      });
      if (generation !== previewGeneration || epoch !== session.state('collage').planEpoch || unmounted) return;
      const anchor = currentAnchor();
      const logical = readingLocation(result, anchor);
      const located = canvasLocation(result, anchor, logical);
      canvasIndex = located >= 0 ? located : constrain(canvasIndex, result.canvasCount);
      readingIndex = readingStart(logical >= 0 ? logical : constrain(readingIndex, result.readingPages?.length ?? 0));
      canvasThumbs = {};
      builtRecipe = requestedRecipe;
      plan = result;
      session.setPlan('collage', result);
      dirty = false;
      building = false;
      await loadPreview();
    } catch (reason) {
      if (generation !== previewGeneration || unmounted) return;
      error = describeError(reason);
      building = false;
    }
  }

  async function loadPreview() {
    if (!client || !plan || dirty || !plan.canvasCount) return;
    const requested = plan;
    const index = canvasIndex;
    const generation = ++previewGeneration;
    loading = true;
    error = '';
    try {
      const result = await client.requestPreview(requested.planId, index, 1400, requested.planVersion, generation);
      if (unmounted || generation !== previewGeneration || plan?.planId !== requested.planId ||
          (result.planId !== undefined && result.planId !== requested.planId) ||
          (result.planVersion !== undefined && result.planVersion !== requested.planVersion) ||
          (result.canvasIndex !== undefined && result.canvasIndex !== index) ||
          (result.requestGeneration !== undefined && result.requestGeneration !== generation)) return;
      const image = new Image();
      image.src = result.previewUrl;
      await image.decode();
      if (unmounted || generation !== previewGeneration) return;
      painted = result;
      paintedDpi = builtRecipe?.dpi ?? null;
      paintedSize = mmText;
    } catch (reason) {
      if (generation === previewGeneration && !unmounted) error = describeError(reason);
    } finally {
      if (generation === previewGeneration && !unmounted) loading = false;
    }
  }

  async function loadCanvasThumb(index: number) {
    const requested = plan;
    if (!client || !requested || canvasThumbs[index] || dirty) return;
    const key = requested.planId + '/' + index;
    if (thumbPending.has(key)) return;
    thumbPending.add(key);
    try {
      const preview = await client.requestPreview(requested.planId, index, 180, requested.planVersion);
      if (!unmounted && plan?.planId === requested.planId) canvasThumbs = { ...canvasThumbs, [index]: preview.previewUrl };
    } catch { /* Retain the canvas number if its thumbnail is unavailable. */ }
    finally { thumbPending.delete(key); }
  }

  async function loadSourceThumb(path: string) {
    if (!client || sourceThumbs[path] || sourcePending.has(path)) return;
    const grant = input?.grantId;
    sourcePending.add(path);
    try {
      const result = await client.requestThumbnail(path, 700, true, assets.find((asset) => asset.path === path)?.fileId);
      if (!unmounted && input?.grantId === grant) sourceThumbs = { ...sourceThumbs, [path]: result.thumbnailUrl };
    } catch { /* Retain the source name if its preview is unavailable. */ }
    finally { sourcePending.delete(path); }
  }

  function observeCanvas(node: HTMLElement, index: number) {
    const observer = new IntersectionObserver((entries) => {
      if (entries.some((entry) => entry.isIntersecting)) {
        observer.disconnect();
        void loadCanvasThumb(index);
      }
    });
    observer.observe(node);
    return { destroy: () => observer.disconnect() };
  }

  function goCanvas(index: number, show = false) {
    if (!plan || index < 0 || index >= plan.canvasCount) return;
    if (show) view = 'print';
    if (index === canvasIndex) return;
    canvasIndex = index;
    void loadPreview();
  }

  function switchView(next: typeof view) {
    if (next === 'reading' && view !== 'reading' && plan) {
      const index = readingLocation(plan, currentAnchor());
      readingAnchor = index >= 0 ? readingPages[index] : undefined;
      if (index >= 0) readingIndex = readingStart(index);
    } else if (next === 'print' && view === 'reading' && plan) {
      const anchor = currentAnchor();
      goCanvas(canvasLocation(plan, anchor, readingLocation(plan, anchor)));
    }
    view = next;
    fitZoom();
  }

  function step(delta: number) {
    if (view !== 'reading') { goCanvas(canvasIndex + delta); return; }
    const jump = (delta < 0 && readingIndex === 1) || (delta > 0 && readingIndex === 0) ? 1 : 2;
    const next = readingIndex + delta * jump;
    if (next >= 0 && next < readingPages.length) {
      readingIndex = next;
      readingAnchor = undefined;
    }
  }

  function chooseSide(side: string) {
    const sheet = currentCanvas?.sheetNumber;
    if (sheet == null) return;
    goCanvas(plan?.canvases.findIndex((canvas) => canvas.sheetNumber === sheet && canvas.side === side) ?? -1);
  }

  function setZoom(next: number) {
    fitted = false;
    zoom = Math.max(.25, Math.min(3, next));
  }

  function fitZoom() {
    fitted = true;
    zoom = 1;
  }

  function onWheel(event: WheelEvent) {
    if (!event.ctrlKey) return;
    event.preventDefault();
    setZoom(zoom + (event.deltaY < 0 ? .1 : -.1));
  }

  function onKeydown(event: KeyboardEvent) {
    if (event.target !== event.currentTarget) return;
    if (event.key === 'ArrowLeft') step(-1);
    else if (event.key === 'ArrowRight') step(1);
    else if (event.key === '+' || event.key === '=') setZoom(zoom + .1);
    else if (event.key === '-') setZoom(zoom - .1);
    else if (event.key === '0') fitZoom();
    else return;
    event.preventDefault();
  }

  function openSource() {
    const anchor = currentAnchor();
    if (anchor) sourceIndex = Math.max(0, pageSourceIndex(anchor));
    sourceDialog.showModal();
  }

  function locateSource(where: 'print' | 'reading') {
    if (!plan || !pickedAsset) return;
    const anchor = { assetPath: pickedAsset.path, blank: false, pageNumber: null, sourceIndex: sourceIndex + 1 };
    const index = readingLocation(plan, anchor);
    if (where === 'reading' && index >= 0) {
      view = 'reading';
      readingIndex = readingStart(index);
      readingAnchor = readingPages[index];
    } else if (where === 'print') {
      const canvas = canvasLocation(plan, anchor, index);
      if (canvas >= 0) goCanvas(canvas, true);
      else status = '当前打印拼版中没有这张原稿。';
    }
    sourceDialog.close();
  }


  async function openExport() {
    if (!canExport) return;
    if (!output) await chooseOutput();
    if (!canExport || !output) return;
    allowLegacyIssue = false;
    exportDialog.showModal();
    await checkOutput();
  }

  async function checkOutput() {
    if (!client || !output || !plan) return;
    const grant = output;
    const checkedPlan = plan.planId;
    checking = true;
    preflight = null;
    try {
      const bytes = assets.reduce((total, asset) => total + asset.sizeBytes, 0);
      const report = await client.preflightOutput(grant.grantId, input?.grantId, bytes);
      if (output?.grantId === grant.grantId && plan?.planId === checkedPlan) preflight = report;
    } catch (reason) {
      preflight = { ok: false, problems: [describeError(reason)], warnings: [], availableBytes: 0 };
    } finally { checking = false; }
  }

  async function exportNow() {
    if (!exportReady || !client || !output || !plan) return;
    const host = client;
    const grant = output;
    const exportedPlan = plan;
    exporting = true;
    exportDialog.close();
    status = '正在导出拼贴…';
    try {
      const job = await host.startJob('exportCollage', {
        outputGrantId: grant.grantId, planId: exportedPlan.planId, planVersion: exportedPlan.planVersion,
      });
      const result = await host.waitForJob(job.jobId);
      if (unmounted) return;
      const paths = result.producedPaths ?? [];
      const message = result.state === 'succeeded' ? '导出完成' : result.state === 'partial' ? '导出部分完成'
        : result.state === 'cancelled' ? '导出已取消' : result.state === 'failed' ? '导出失败' : '任务仍在处理';
      status = message + (result.error ? ' · ' + result.error.message : '');
      if (paths.length) {
        const key = (path: string) => path.replaceAll('\\', '/').toLowerCase();
        const actual = new Set(paths.map(key));
        const pdfPaths = exportedPlan.canvases.flatMap((canvas) => {
          const relative = canvas.groupDir ? canvas.groupDir + '/' + canvas.fileName : canvas.fileName;
          const absolute = grant.path.replace(/[\\/]+$/, '') + '\\' + relative.replaceAll('/', '\\');
          return actual.has(key(relative)) || actual.has(key(absolute)) ? [absolute] : [];
        });
        exportResult = { directory: grant, paths, pdfPaths };
      }
    } catch (reason) { status = describeError(reason); }
    finally { exporting = false; }
  }

  async function openResultFolder() {
    if (!client || !exportResult) return;
    try { await client.openDirectory(exportResult.directory.grantId); }
    catch (reason) { status = describeError(reason); }
  }

  function handoffPdf() {
    if (!exportResult?.pdfPaths.length) return;
    session.setPdfHandoff(exportResult.directory, exportResult.pdfPaths);
    session.navigate('toolbox');
  }

  async function saveProject() {
    if (!client || dialogPending) return;
    dialogPending = true;
    try {
      const chosen = await client.pickFile('project', true);
      if (!chosen.path) return;
      const pathKey = (path: string) => path.replaceAll('/', '\\').toLowerCase();
      if (openedProject && pathKey(chosen.path) === pathKey(openedProject.path)) {
        status = '请选择新的文件名另存，保留已打开的原项目。';
        return;
      }
      const refs = new Map((openedProject?.data.assets ?? []).map((asset) => [asset.assetId, {
        assetId: asset.assetId, path: asset.path, name: asset.displayName, width: asset.width, height: asset.height,
      }]));
      for (const asset of assets) refs.set(assetKey(asset), { ...asset, assetId: assetKey(asset) });
      const currentIds = assets.map(assetKey);
      const currentSet = new Set(currentIds);
      let assigned = 0;
      const order = (openedProject?.order ?? []).map((id) => currentSet.has(id) ? (currentIds[assigned++] ?? id) : id);
      order.push(...currentIds.slice(assigned));
      const savedMarks = new Map<string, Omit<PageOption, 'sourceIndex'>>();
      for (const { sourceIndex, ...mark } of openedProject?.data.recipes.collage.pageOptions ?? []) {
        const id = openedProject?.order[sourceIndex - 1];
        if (id && !currentSet.has(id)) savedMarks.set(id, mark);
      }
      for (const [id, mark] of Object.entries(options)) savedMarks.set(id, mark);
      const marks = order.flatMap((id, index) => {
        const mark = savedMarks.get(id);
        return mark ? [{ ...mark, sourceIndex: index + 1 }] : [];
      });
      const selected = session.state('select').selected;
      const restored = session.getRestoredProject()?.selected ?? [];
      const sameSelection = selected.length === restored.length && selected.every((path, index) => path === restored[index]);
      const selectedIds = openedProject && sameSelection ? openedProject.data.selectedAssetIds
        : selected.map((path) => assets.find((asset) => asset.path === path)).filter((asset) => asset !== undefined).map(assetKey);
      const cover = openedProject?.data.recipes.cover ?? {};
      await client.protocol.request('projects.save', {
        ...cover, coverDpi: cover.dpi,
        path: chosen.path, originalFileId: openedProject?.fileId, projectId: openedProject?.data.projectId,
        title: sourceName, activeWorkspace: 'collage',
        ...recipeParams(recipe), pageOptions: marks,
        assets: [...refs.values()], orderedAssetIds: order, selectedAssetIds: selectedIds,
      }, 30_000);
      status = '已另存项目 · ' + baseName(chosen.path);
    } catch (reason) { status = describeError(reason); }
    finally { dialogPending = false; }
  }

  async function selectFont() {
    if (!client || dialogPending) return;
    dialogPending = true;
    try {
      const chosen = await client.pickFile('any');
      if (chosen.file) updateRecipe({ fontPath: chosen.file.path });
    } catch (reason) {
      status = describeError(reason);
    } finally {
      dialogPending = false;
    }
  }

  async function openProject() {
    if (!client || dialogPending || exporting) return;
    dialogPending = true;
    try {
      const chosen = await client.pickFile('project');
      if (!chosen.file) return;
      const file = chosen.file;
      const result = await client.protocol.request<LoadedProject>('projects.load', { path: file.path, fileId: file.fileId }, 30_000);
      const byId = new Map(result.assets.map((asset) => [asset.assetId, asset]));
      const used = new Set(result.orderedAssetIds);
      const order = [...result.orderedAssetIds, ...result.assets.map((asset) => asset.assetId).filter((id) => !used.has(id))];
      const unavailable: string[] = [];
      const restored = order.flatMap((id): ScannedAsset[] => {
        const asset = byId.get(id);
        if (!asset?.fileId) {
          unavailable.push('无法读取 ' + (asset?.displayName ?? id));
          return [];
        }
        return [{ projectAssetId: id, fileId: asset.fileId, path: asset.path, name: asset.displayName,
          width: asset.width, height: asset.height, landscape: asset.width > asset.height, sizeBytes: asset.sizeBytes }];
      });
      const selected = result.selectedAssetIds.flatMap((id) => {
        const asset = byId.get(id);
        return asset?.fileId ? [asset.path] : [];
      });
      const { pageOptions = [], ...next } = result.recipes.collage;
      scanGeneration += 1;
      scanning = false;
      openedProject = { path: file.path, fileId: file.fileId, data: result, order };
      session.restoreProject({ sourcePath: file.path, title: result.title || baseName(file.path), assets: restored, selected }, unavailable);
      options = Object.fromEntries(pageOptions.flatMap(({ sourceIndex: index, ...mark }) => order[index - 1] ? [[order[index - 1], mark]] : []));
      replaceRecipe(restoreCollageRecipe(next));
      status = ['已打开项目', ...unavailable, ...result.warnings].join(' · ');
    } catch (reason) { status = describeError(reason); }
    finally { dialogPending = false; }
  }
</script>

{#snippet readPage(page: ReadingPage, position: number)}
  {@const asset = assets[pageSourceIndex(page)]}
  {@const thumb = sourceThumbs[page.assetPath]}
  <div class="reading-sheet">
    {#if page.blank}<span class="reading-empty">{pageLabel(page)}</span>
    {:else if thumb && asset && asset.width > 0 && asset.height > 0}
      {@const rule = page.fit === 'fill' ? 'xMidYMid slice' : page.fit === 'gutter' && spread.length === 2 ? (position === 0 ? 'xMaxYMid meet' : 'xMinYMid meet') : 'xMidYMid meet'}
      <svg viewBox={'0 0 ' + asset.width + ' ' + asset.height} preserveAspectRatio={rule} role="img" aria-label={pageLabel(page)}>
        <image href={thumb} width={asset.width} height={asset.height} preserveAspectRatio="none" />
      </svg>
    {:else}<span class="reading-empty">{pageLabel(page)}</span>{/if}
    {#if page.pageNumber !== null}<span class="reading-number">{pad(page.pageNumber)}</span>{/if}
  </div>
{/snippet}

{#snippet sequenceTile(index: number, grid = false)}
  {@const canvas = plan?.canvases[index]}
  {#if canvas}
    <button class="film-item" class:chosen={canvasIndex === index} class:grid-tile={grid}
      use:observeCanvas={index} onclick={() => goCanvas(index, grid)}
      title={canvas.fileName + (canvas.groupDir ? ' · ' + canvas.groupDir : '')}
      aria-label={'查看画布 ' + (index + 1)} aria-current={canvasIndex === index ? 'true' : undefined}>
      <span class="film-image">
        {#if canvasThumbs[index]}<img src={canvasThumbs[index]} alt="" />{:else}<span class="num">{pad(index + 1)}</span>{/if}
      </span>
      <span class="film-number">{pad(index + 1)}{#if grid && canvas.side} · {canvas.side === 'front' ? '正面' : '背面'}{/if}</span>
    </button>
  {/if}
{/snippet}

{#snippet toggleField(label: string, checked: boolean, change: () => void, hint = '')}
  <div class="toggle-field">
    <span>{label}{#if hint}<small>{hint}</small>{/if}</span>
    <button type="button" class="switch" class:on={checked} role="switch"
      aria-label={label} aria-checked={checked} onclick={change}><span></span></button>
  </div>
{/snippet}

<div class="collage">
  <PageHeader index="04" latin="IMPOSITION" title="漫画拼贴" subtitle="确认成书顺序与打印拼版">
    {#snippet actions()}
      <button class="outline" onclick={chooseInput} disabled={!client || dialogPending || exporting}>
        <Icon name="plus" size={16} />{input ? '更换原稿' : '导入原稿'}
      </button>
      <button class="primary" onclick={openExport} disabled={!canExport}>导出拼贴 <Icon name="arrow" size={16} /></button>
    {/snippet}
    {#snippet meta()}
      <span class="signal"></span>
      <span class="path input-name" title={input?.path ?? openedProject?.path ?? ''}>{sourceName}</span>
      {#if input || openedProject}<span>{assets.length} 张图片</span>{/if}
      <span>·</span><span>{recipe.paper} {recipe.orientation === 'landscape' ? '横向' : '纵向'}</span>
      {#if skipped.length}<span class="skipped" title={skipped.join('\n')}>跳过 {skipped.length} 项</span>{/if}
      <button class="ghost mini target" onclick={chooseOutput} disabled={!client || dialogPending || exporting} title={output?.path ?? ''}>
        <Icon name="folder" size={14} />{output ? '输出到 ' + folderName(output.path) : '设置输出目录'}
      </button>
    {/snippet}
  </PageHeader>

  <div class="workspace-layout">
    <section class="workspace-pane stage" aria-label="拼贴画布">
      <div class="toolbar">
        <div class="tabs">
          <button class:chosen={view === 'print'} aria-pressed={view === 'print'} onclick={() => switchView('print')}><Icon name="book" size={15} />打印拼版</button>
          <button class:chosen={view === 'reading'} aria-pressed={view === 'reading'} disabled={!readingPages.length} onclick={() => switchView('reading')}><Icon name="cover" size={15} />成书顺序</button>
          <button class:chosen={view === 'sequence'} aria-pressed={view === 'sequence'} disabled={!plan?.canvasCount} onclick={() => switchView('sequence')}><Icon name="grid" size={14} />画布序列</button>
        </div>
        <div class="tools">
          <button class="ghost mini locate" disabled={!assets.length} onclick={openSource}><Icon name="image" size={14} />定位原稿</button>
          <button class="ghost mini guide" aria-pressed={recipe.showGuides} disabled={view !== 'print'}
            title="参考线仅用于打印拼版预览" onclick={() => updateRecipe({ showGuides: !recipe.showGuides })}><Icon name="eye" size={15} />参考线</button>
          <button class="icon-button" onclick={fitZoom} title="适应窗口（0）" aria-label="适应窗口"><Icon name="fit" size={16} /></button>
        </div>
      </div>

      {#if view === 'sequence' && plan}
        <div class="sequence-grid scroll">
          {#key plan.planId}
            {#each plan.canvases as canvas, index (canvas.index)}{@render sequenceTile(index, true)}{/each}
          {/key}
        </div>
      {:else}
        <!-- svelte-ignore a11y_no_noninteractive_element_interactions -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="canvas" class:dropping role="region" aria-label="拼贴预览与原稿文件夹拖放区" tabindex="0"
          onkeydown={onKeydown} onwheel={onWheel} ondragover={onDrag} ondragleave={onDragLeave} ondrop={onDrop}>
          <div class="canvas-label">
            <span class="eyebrow">
              {#if view === 'reading'}BOOK PREVIEW
              {:else if currentCanvas?.signatureNumber}PRINT PREVIEW / SIGNATURE {pad(currentCanvas.signatureNumber)}
              {:else}PRINT PREVIEW{/if}
            </span>
            {#if view === 'print' && currentCanvas}
              <span class="eyebrow">{currentCanvas.side ? currentCanvas.side === 'front' ? '正面 / FRONT' : '背面 / BACK' : currentCanvas.fileName}</span>
            {/if}
          </div>
          <div class="canvas-scroll scroll" bind:clientWidth={viewportWidth} bind:clientHeight={viewportHeight}>
            {#if dropping}
              <div class="empty drop-message"><Icon name="folder" size={28} /><strong>松开以导入原稿文件夹</strong></div>
            {:else if (view === 'print' && painted) || (view === 'reading' && spread.length)}
              <div class="paper-position">
                <figure class="paper-wrap" style:width={Math.round(fitWidth * zoom) + 'px'}>
                  <div class="ruler" aria-hidden="true"><span>0</span><span>{view === 'print' ? paintedSize : ''}</span></div>
                  {#if view === 'print' && painted}
                    <div class="paper" class:guides={recipe.showGuides}>
                      <img src={painted.previewUrl} alt={'打印画布 ' + ((painted.canvasIndex ?? canvasIndex) + 1)}
                        onerror={() => { if (!loading && !dirty) error = '画布图像加载失败，可重试预览。'; }} />
                    </div>
                  {:else}
                    <div class="reading-spread" class:single={spread.length === 1}>
                      {#each spread as page, index}{@render readPage(page, index)}{/each}
                    </div>
                  {/if}
                  <figcaption>
                    <span>{view === 'reading' ? '成书阅读顺序' : '画布 ' + pad((painted?.canvasIndex ?? canvasIndex) + 1)}</span>
                    {#if view === 'print' && paintedDpi}<span>{paintedSize}{paintedSize ? ' / ' : ''}{paintedDpi} DPI</span>{/if}
                  </figcaption>
                </figure>
              </div>
            {:else}
              <div class="empty canvas-empty">
                <Icon name={input ? 'book' : 'folder'} size={27} />
                <strong>{scanning ? '正在扫描原稿…' : building ? '正在排页…' : loading ? '正在生成预览…' : error ? '预览未完成' : input || openedProject ? '没有可预览的原稿' : '选择或拖入原稿文件夹'}</strong>
                {#if !input && !openedProject && !scanning}
                  <span>导入后自动显示第一张打印画布。</span>
                  <div class="row">
                    <button onclick={chooseInput} disabled={!client || dialogPending}>选择文件夹</button>
                    {#if shared}<button onclick={adoptSource}>使用共享原稿</button>{/if}
                  </div>
                {:else if error}
                  <span>{error}</span>
                  <button onclick={() => dirty || !plan ? queueBuild(0) : void loadPreview()}>重试预览</button>
                {/if}
              </div>
            {/if}
          </div>
          <div class="canvas-note" aria-live="polite">
            <span class:error-text={Boolean(error)} title={currentPages.map(pageLabel).join(' · ')}>{scanning ? '扫描原稿…' : building ? '正在更新排页' : loading ? '正在生成画布' : error || (currentPages.length ? currentPages.map(pageLabel).join(' · ') : recipe.showGuides ? '参考线仅用于预览' : '')}</span>
            {#if error && painted}<button class="ghost mini" onclick={() => dirty ? queueBuild(0) : void loadPreview()}>重试</button>{/if}
            <span class="eyebrow">{fitted ? 'SCALE / FIT' : Math.round(zoom * 100) + '%'}</span>
          </div>
        </div>

        <div class="controls">
          <div class="sides">
            {#if view === 'print' && currentCanvas?.side}
              {#each ['front', 'back'] as side}
                <button class:chosen={currentCanvas.side === side} onclick={() => chooseSide(side)}
                  disabled={!plan?.canvases.some((canvas) => canvas.sheetNumber === currentCanvas?.sheetNumber && canvas.side === side)}>
                  {side === 'front' ? '正面' : '背面'}
                </button>
              {/each}
            {:else if view === 'reading' && plan}<span>{rtl ? '从右向左' : '从左向右'}</span>{/if}
          </div>
          <div class="pager">
            <button class="icon-button flip" aria-label="上一页" title="上一页（←）" onclick={() => step(-1)} disabled={!plan || (view === 'reading' ? readingIndex === 0 : canvasIndex === 0)}><Icon name="chevron" size={14} /></button>
            <strong>{view === 'reading' ? pad(readingIndex + 1) : pad(plan ? canvasIndex + 1 : 0)}</strong>
            <span>/ {pad(view === 'reading' ? readingPages.length : sequenceCount)}</span>
            <button class="icon-button" aria-label="下一页" title="下一页（→）" onclick={() => step(1)} disabled={!plan || (view === 'reading' ? readingIndex + (readingIndex === 0 ? 1 : 2) >= readingPages.length : canvasIndex >= sequenceCount - 1)}><Icon name="chevron" size={14} /></button>
          </div>
          <div class="zoom">
            <button class="icon-button" aria-label="缩小" onclick={() => setZoom(zoom - .1)} disabled={!plan}><Icon name="minus" size={14} /></button>
            <button class="ghost mini" onclick={fitZoom} disabled={!plan} title="恢复适应窗口">{Math.round(zoom * 100)}%</button>
            <button class="icon-button" aria-label="放大" onclick={() => setZoom(zoom + .1)} disabled={!plan}><Icon name="plus" size={14} /></button>
          </div>
        </div>

        {#if plan && view === 'print'}
          <div class="filmstrip">
            <div class="film-label">画布序列 <small>{sequenceCount} 张</small></div>
            <div class="strip scroll" bind:this={filmStrip}>
              {#key plan.planId}
                {#each plan.canvases as canvas, index (canvas.index)}{@render sequenceTile(index)}{/each}
              {/key}
            </div>
            <button class="icon-button film-more" aria-label="查看全部画布" onclick={() => switchView('sequence')}><Icon name="grid" size={15} /><small>全部</small></button>
          </div>
        {/if}
      {/if}

      {#if status || exportResult}
        <div class="result-bar" aria-live="polite">
          <span title={status}>{status}</span>
          {#if exportResult}
            <span class="num">{exportResult.paths.length} 项</span>
            <button class="ghost mini" onclick={openResultFolder}><Icon name="folder" size={13} />打开输出目录</button>
            <button class="ghost mini" onclick={handoffPdf} disabled={!exportResult.pdfPaths.length}>转到 PDF <Icon name="arrow" size={13} /></button>
          {/if}
        </div>
      {/if}
    </section>


    <aside class="inspector-pane" aria-label="排版参数">
      <div class="toolbar inspector-heading"><span>排版参数</span><span class="eyebrow">PARAMETERS</span></div>
      <div class="settings scroll">
        <section>
          <h2><small>01</small>纸张与方向</h2>
          <label class="field"><span class="label">纸张规格</span>
            <select value={recipe.paper} onchange={(event) => updateRecipe({ paper: event.currentTarget.value })}>
              {#each papers as group}
                <optgroup label={group.label}>{#each group.values as paper}<option value={paper}>{paper}</option>{/each}</optgroup>
              {/each}
            </select>
          </label>
          <div class="orient buttons" aria-label="纸张方向">
            <button class:on={recipe.orientation === 'landscape'} aria-pressed={recipe.orientation === 'landscape'} onclick={() => updateRecipe({ orientation: 'landscape' })}><span></span>横向</button>
            <button class:on={recipe.orientation === 'portrait'} aria-pressed={recipe.orientation === 'portrait'} onclick={() => updateRecipe({ orientation: 'portrait' })}><span></span>纵向</button>
          </div>
          <label class="inline-field">输出 DPI <span><input type="number" value={recipe.dpi} min="72" max="1200"
            onchange={(event) => updateRecipe({ dpi: event.currentTarget.valueAsNumber || recipe.dpi })} /> DPI</span></label>
          <p class="note">DPI 仅写入元数据，画布像素按 300 DPI 换算。</p>
        </section>
        <section>
          <h2><small>02</small>装订与顺序</h2>
          <label class="field"><span class="label">装订方式</span>
            <select value={recipe.baseMode} onchange={(event) => updateRecipe({ baseMode: event.currentTarget.value })}>
              {#each modes as mode}<option value={mode}>{mode}</option>{/each}
            </select>
          </label>
          <div class="option-label">阅读方向</div>
          <div class="buttons read-order" aria-label="阅读方向">
            <button class:on={recipe.readingDirection === 'japanese'} aria-pressed={recipe.readingDirection === 'japanese'} onclick={() => updateRecipe({ readingDirection: 'japanese' })}>日漫 <small>←</small></button>
            <button class:on={recipe.readingDirection === 'chinese'} aria-pressed={recipe.readingDirection === 'chinese'} onclick={() => updateRecipe({ readingDirection: 'chinese' })}>国漫 <small>→</small></button>
          </div>
          <label class="inline-field">打印顺序
            <select value={recipe.printOrder} onchange={(event) => updateRecipe({ printOrder: event.currentTarget.value })}>
              {#each printOrders as order}<option value={order}>{order}</option>{/each}
            </select>
          </label>
          {#if corrected && isSaddleStitch}
            <label class="inline-field">每帖纸张数 <span><input type="number" min="1" max="10000" value={recipe.sheetsPerGroup}
              aria-describedby="signature-capacity" onchange={(event) => updateSheetCount(event.currentTarget)} /> 张</span></label>
            <p class="note" id="signature-capacity">每面 {sideSlots} 个页位，{recipe.sheetsPerGroup} 张纸双面共 {recipe.sheetsPerGroup * sideSlots * 2} 个页位。</p>
          {:else if !corrected}
            <label class="inline-field">旧版每组参数 <input type="number" min="2" max="10000" value={recipe.sheetsPerGroup}
              disabled={!isSaddleStitch} aria-describedby="legacy-group-help" onchange={(event) => updateSheetCount(event.currentTarget)} /></label>
            <p class="note" id="legacy-group-help">沿用旧版骑马钉的分组规则。</p>
          {/if}
          {@render toggleField('自动补白', recipe.fillBlank, () => updateRecipe({ fillBlank: !recipe.fillBlank }), '补齐不完整打印分组')}
        </section>
        <section>
          <h2><small>03</small>留白与页码</h2>
          <label class="range-field"><span>页面边距 <output>{recipe.margin} px</output></span>
            <input type="range" min="0" max={Math.max(500, recipe.margin)} value={recipe.margin} oninput={(event) => updateRecipe({ margin: event.currentTarget.valueAsNumber })} />
          </label>
          <label class="range-field"><span>图片间距 <output>{recipe.spacing} px</output></span>
            <input type="range" min="0" max={Math.max(500, recipe.spacing)} value={recipe.spacing} oninput={(event) => updateRecipe({ spacing: event.currentTarget.valueAsNumber })} />
          </label>
          {@render toggleField('显示页码', recipe.showPageNumbers, () => updateRecipe({ showPageNumbers: !recipe.showPageNumbers }))}
          <details>
            <summary>数值、字体与位置</summary>
            {#each advancedFields as [key, label]}
              <label class="inline-field">{label}<input type="number" value={recipe[key]}
                onchange={(event) => { if (Number.isFinite(event.currentTarget.valueAsNumber)) updateRecipe({ [key]: event.currentTarget.valueAsNumber }); }} /></label>
            {/each}
            <div class="inline-field"><span title={recipe.fontPath || ''}>{recipe.fontPath ? baseName(recipe.fontPath) : '默认字体'}</span>
              <button class="ghost mini" onclick={selectFont} disabled={!client || dialogPending}>选择字体文件</button>
            </div>
            {#if recipe.fontPath}<button class="ghost mini" onclick={() => updateRecipe({ fontPath: '' })}>恢复默认字体</button>{/if}
          </details>
        </section>
        <section>
          <h2><small>04</small>排页版本与标记</h2>
          <label class="field"><span class="label">排页版本</span>
            <select aria-label="排页版本" value={recipe.impositionVersion}
              onchange={(event) => changeVersion(event.currentTarget.value as CollageRecipe['impositionVersion'])}>
              <option value="legacy">旧版兼容</option><option value="corrected">修正排页</option>
            </select>
          </label>
          {#if plan?.versionComparison}
            {@const comparison = plan.versionComparison}
            <details>
              <summary>比较另一版本{#if !comparison.alternateError} · {comparison.changedCanvasCount} 张变化{/if}</summary>
              {#if comparison.alternateError}<p class="note">{comparison.alternateError.message}</p>
              {:else}
                <p class="note">另一版本有 {comparison.alternateCanvasCount ?? 0} 张画布。</p>
                {#if comparison.alternateAudit?.ok === false}<p class="warnline">另一版本有 {comparison.alternateAudit.missingSources.length} 张缺页、{comparison.alternateAudit.duplicateSources.length} 张重复。</p>{/if}
                {#if comparison.changedCanvasIndices.length}
                  <div class="row tight diff-list">
                    {#each comparison.changedCanvasIndices as index}
                      <button class="mini" disabled={index >= sequenceCount} onclick={() => goCanvas(index, true)}>{pad(index + 1)}</button>
                    {/each}
                  </div>
                {/if}
                {#if comparison.changes?.length}<button class="ghost mini" onclick={() => compareDialog.showModal()}>查看逐槽差异</button>{/if}
              {/if}
              {#each comparison.notes as note}<p class="note">{note}</p>{/each}
            </details>
          {/if}
          <button class="outline source-open" onclick={openSource} disabled={!assets.length}>定位原稿与逐页标记 <Icon name="arrow" size={15} /></button>
        </section>
        <section>
          <h2><small>05</small>文件名与打印指引</h2>
          <label class="inline-field">文件名位数 <input type="number" min="1" max="6" value={recipe.nameDigits}
            onchange={(event) => updateRecipe({ nameDigits: event.currentTarget.valueAsNumber || recipe.nameDigits })} /></label>
          <label class="inline-field">起始编号 <input type="number" min="1" value={recipe.startNumber}
            onchange={(event) => updateRecipe({ startNumber: event.currentTarget.valueAsNumber || recipe.startNumber })} /></label>
          {#if plan?.printInstructions?.steps.length}
            <ul class="print-steps">{#each plan.printInstructions.steps as instruction}<li>{instruction}</li>{/each}</ul>
          {/if}
          {#if plan?.audit}
            <p class="note">核对 {plan.audit.sourceCount} 张原稿 · {plan.audit.blankCount} 个空白页位</p>
            {#if !plan.audit.ok}<p class="warnline">发现 {plan.audit.missingSources.length} 张缺页、{plan.audit.duplicateSources.length} 张重复。</p>{/if}
          {/if}
          {#each plan?.warnings ?? [] as warning}<p class="warnline">{warning.message}</p>{/each}
        </section>
      </div>
      <div class="settings-footer">
        <button class="ghost" onclick={saveProject} disabled={!client || dialogPending}><Icon name="save" size={15} />另存项目</button>
        <button class="ghost" onclick={openProject} disabled={!client || dialogPending || exporting}><Icon name="folder" size={15} />打开项目</button>
      </div>
    </aside>
  </div>
</div>

<dialog class="studio-dialog compare-dialog" bind:this={compareDialog} aria-label="排页版本逐槽差异">
  <div class="dialog-heading"><h2>排页版本逐槽差异</h2><button class="icon-button" onclick={() => compareDialog.close()} aria-label="关闭"><Icon name="close" /></button></div>
  {#if plan?.versionComparison}
    {@const comparison = plan.versionComparison}
    <table class="flat comparisons">
      <thead><tr><th>画布 / 页槽</th><th>{versionName(comparison.fromVersion)}</th><th>{versionName(comparison.toVersion)}</th></tr></thead>
      <tbody>
        {#each comparison.changes ?? [] as change}
          <tr>
            <td><button class="ghost mini" disabled={change.canvasIndex >= sequenceCount}
              onclick={() => { goCanvas(change.canvasIndex, true); compareDialog.close(); }}>
              {pad(change.canvasIndex + 1)} / {pad(change.visualSlot + 1)}
            </button></td>
            <td>{comparedPage(change.from, change.fromSide)}</td><td>{comparedPage(change.to, change.toSide)}</td>
          </tr>
        {/each}
      </tbody>
    </table>
  {/if}
</dialog>

<dialog class="studio-dialog" bind:this={sourceDialog} aria-label="定位原稿与逐页标记">
  <div class="dialog-heading"><h2>定位原稿与逐页标记</h2><button class="icon-button" onclick={() => sourceDialog.close()} aria-label="关闭"><Icon name="close" /></button></div>
  {#if currentCanvas}
    <div class="source-positions">
      {#each [...currentCanvas.pages].sort((a, b) => (a.visualSlot ?? 0) - (b.visualSlot ?? 0)) as page}
        {#if page.blank}<span>{pageLabel(page)}</span>
        {:else}<button class="mini" onclick={() => { sourceIndex = Math.max(0, pageSourceIndex(page)); }}>{pageLabel(page)}</button>{/if}
      {/each}
    </div>
  {/if}
  <label class="field"><span class="label">原稿</span><select bind:value={sourceIndex}>
    {#each assets as asset, index}<option value={index}>{pad(index + 1)} · {asset.name}</option>{/each}
  </select></label>
  <div class="row source-actions">
    <button onclick={() => locateSource('print')} disabled={!plan}>在打印拼版定位</button>
    <button onclick={() => locateSource('reading')} disabled={!readingPages.length}>在成书顺序定位</button>
  </div>
  <fieldset disabled={!editableMark} class="marks">
    <legend>逐页标记</legend>
    <label class="check"><input type="checkbox" checked={sourceOption?.chapterStart ?? false}
      onchange={(event) => setOption({ chapterStart: event.currentTarget.checked })} />章节起始</label>
    <label class="inline-field">逐页裁切
      <select value={sourceOption?.splitPart ?? 'none'} onchange={(event) => {
        const part = event.currentTarget.value;
        setOption({ splitPart: part === 'left' || part === 'right' ? part : undefined });
      }}>
        <option value="none">整张原稿</option><option value="left">取左半</option><option value="right">取右半</option>
      </select>
    </label>
    <label class="inline-field">适配方式
      <select value={sourceOption?.fit ?? 'fill'} onchange={(event) => setOption({ fit: event.currentTarget.value as PageOption['fit'] })}>
        {#each Object.entries(fitLabels) as [value, label]}<option {value}>{label}</option>{/each}
      </select>
    </label>
  </fieldset>
  {#if !editableMark}<p class="note">选择「修正排页」后可编辑逐页标记。</p>{/if}
</dialog>

<dialog class="studio-dialog" bind:this={exportDialog} aria-label="导出预检">
  <div class="dialog-heading"><h2>导出预检</h2><button class="icon-button" onclick={() => exportDialog.close()} aria-label="关闭"><Icon name="close" /></button></div>
  <dl class="export-summary">
    <div><dt>产物</dt><dd>{sequenceCount} 张 PNG、页序映射{recipe.impositionVersion === 'corrected' ? '、打印方案' : ''}</dd></div>
    <div><dt>画布规格</dt><dd>{mmText || recipe.paper} · {recipe.dpi} DPI 元数据</dd></div>
    {#if plan?.canvasWidthPx && plan.canvasHeightPx}<div><dt>像素尺寸</dt><dd>{plan.canvasWidthPx} × {plan.canvasHeightPx} px</dd></div>{/if}
    <div><dt>排页版本</dt><dd>{recipe.impositionVersion === 'legacy' ? '旧版兼容' : '修正排页'}</dd></div>
    {#if plan?.audit}<div><dt>页序核对</dt><dd>{plan.audit.sourceCount} 张原稿 · {plan.audit.blankCount} 个空白页位</dd></div>{/if}
  </dl>
  <div class="out-location"><Icon name="folder" size={17} /><span class="path" title={output?.path ?? ''}>{output?.path ?? '未选择输出文件夹'}</span>
    <button class="mini" disabled={dialogPending || checking} onclick={async () => { await chooseOutput(); await checkOutput(); }}>更换</button>
  </div>
  {#if checking}<p class="note" role="status">正在检查目标目录…</p>
  {:else if preflight?.ok}<p class="note">目标目录检查通过。可用空间 {(preflight.availableBytes / 1073741824).toFixed(1)} GB。</p>{/if}
  {#each preflight?.problems ?? [] as problem}<p class="dangerline">{problem}</p>{/each}
  {#each preflight?.warnings ?? [] as warning}<p class="warnline">{warning}</p>{/each}
  {#each plan?.warnings ?? [] as warning}<p class="warnline">{warning.message}</p>{/each}
  {#if openedProject && skipped.length}<p class="dangerline">项目有 {skipped.length} 张原稿无法读取，补齐原文件并重新打开项目后可导出。</p>{/if}
  {#if plan?.audit && !plan.audit.ok}
    {#if plan.audit.missingSources.length}<p class="dangerline">缺页原稿号 {plan.audit.missingSources.join('、')}</p>{/if}
    {#if plan.audit.duplicateSources.length}<p class="warnline">重复原稿号 {plan.audit.duplicateSources.join('、')}</p>{/if}
    {#if recipe.impositionVersion === 'legacy'}<label class="check"><input type="checkbox" bind:checked={allowLegacyIssue} />确认按旧版页序导出</label>{/if}
  {/if}
  <div class="dialog-actions"><button onclick={() => exportDialog.close()}>返回检查</button><button class="primary" onclick={exportNow} disabled={!exportReady}>确认导出 <Icon name="arrow" size={15} /></button></div>
</dialog>


<style>
  .collage { display: flex; flex-direction: column; height: 100%; min-height: 0; padding-inline: var(--ccs-main-pad); }
  .input-name { color: var(--ccs-text); font-family: inherit; max-width: 42ch; }
  .target { margin-left: auto; }
  .target, .tools button, .result-bar button { display: inline-flex; align-items: center; gap: 6px; }
  .skipped, .error-text { color: var(--ccs-warning); }
  .outline { background: transparent; }
  .toolbar { height: 45px; flex: 0 0 45px; padding: 0 15px; display: flex; align-items: center; justify-content: space-between; gap: 10px; border-bottom: 1px solid var(--ccs-border); font-size: 11px; }
  .toolbar .eyebrow { font-size: 8px; }
  .tools, .tabs { display: flex; align-items: center; gap: 10px; }
  .tabs { align-self: stretch; gap: 20px; }
  .tabs button { display: inline-flex; align-items: center; gap: 7px; height: 100%; padding: 1px 0 0; color: var(--ccs-muted); background: transparent; border: 0; border-bottom: 2px solid transparent; border-radius: 0; font-size: 11px; }
  .tabs button.chosen { color: var(--ccs-text); border-bottom-color: var(--ccs-text); }
  .tabs button:hover:not(:disabled) { color: var(--ccs-text); background: transparent; }
  .tabs button:disabled { opacity: .6; }
  .tools .guide[aria-pressed='true'] { color: var(--ccs-accent-ink); }
  .tools > .icon-button { border-left: 1px solid var(--ccs-border-soft); border-radius: 0; }
  .canvas { flex: 1; position: relative; display: flex; flex-direction: column; min-height: 0; background: var(--ccs-canvas); }
  .canvas.dropping { outline: 2px dashed var(--ccs-accent); outline-offset: -4px; }
  .canvas-label, .canvas-note { height: 31px; flex: 0 0 31px; display: flex; align-items: center; justify-content: space-between; padding: 0 18px; gap: 10px; }
  .canvas-label .eyebrow, .canvas-note .eyebrow { font-size: 8px; flex-shrink: 0; }
  .canvas-note { font-size: 10px; color: var(--ccs-muted); }
  .canvas-note > :first-child { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; margin-right: auto; }
  .canvas-scroll { flex: 1; min-height: 0; position: relative; }
  .canvas-empty, .drop-message { position: absolute; inset: 50% auto auto 50%; transform: translate(-50%, -50%); width: min(330px, 87%); background: var(--ccs-panel); }
  .canvas-empty > :global(svg), .drop-message > :global(svg) { margin-bottom: 5px; }
  .canvas-empty > .row { justify-content: center; margin-top: 8px; }
  .paper-position { display: flex; inline-size: max-content; min-inline-size: 100%; min-height: 100%; align-items: center; justify-content: center; padding: 12px 18px; }
  .paper-wrap { position: relative; margin: 13px 0 0; min-width: 0; }
  .paper { background: #fff; box-shadow: var(--ccs-shadow); position: relative; }
  .paper img { display: block; width: 100%; height: auto; }
  .paper.guides { outline: 1px solid var(--ccs-border-strong); outline-offset: 4px; }
  .ruler { position: absolute; top: -17px; left: -4px; right: -4px; display: flex; justify-content: space-between; color: var(--ccs-muted); font: 8px var(--ccs-mono); padding-bottom: 5px; background: repeating-linear-gradient(90deg, var(--ccs-border-strong) 0 1px, transparent 1px 8px) left bottom / 100% 3px no-repeat; }
  figcaption { display: flex; align-items: center; justify-content: space-between; gap: 9px; font: 9px var(--ccs-mono); color: var(--ccs-muted); margin-top: 9px; white-space: nowrap; }
  .reading-spread { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); box-shadow: var(--ccs-shadow); }
  .reading-spread.single { grid-template-columns: minmax(0, 1fr); }
  .reading-sheet { aspect-ratio: .707; display: grid; place-items: center; position: relative; min-width: 0; padding: 3.5%; overflow: hidden; background: #fdfbf4; color: #494c40; }
  .reading-spread:not(.single) > :global(.reading-sheet:last-child) { border-left: 1px solid #dcd9cb; }
  .reading-sheet svg { display: block; width: 100%; height: 100%; overflow: hidden; }
  .reading-number { position: absolute; bottom: 1.4%; font: 8px var(--ccs-mono); padding: 0 4px; background: #fdfbf4; }
  .reading-empty { font-size: 10px; text-align: center; overflow-wrap: anywhere; }
  .controls { height: 44px; flex: 0 0 44px; display: grid; grid-template-columns: 1fr auto 1fr; align-items: center; padding: 0 14px; gap: 5px; border-top: 1px solid var(--ccs-border); }
  .sides, .pager, .zoom { display: flex; gap: 5px; align-items: center; white-space: nowrap; }
  .sides { color: var(--ccs-muted); font-size: 10px; }
  .sides button { background: transparent; border: 1px solid transparent; min-height: 23px; color: inherit; padding: 0 8px; font-size: 10px; }
  .sides button.chosen { border-color: var(--ccs-border); color: var(--ccs-text); }
  .pager, .zoom { font: 10px var(--ccs-mono); color: var(--ccs-muted); justify-content: center; }
  .pager strong { color: var(--ccs-text); }
  .flip { transform: rotate(180deg); }
  .zoom { justify-content: flex-end; }
  .filmstrip { display: flex; align-items: center; gap: 12px; border-top: 1px solid var(--ccs-border); height: 108px; flex: 0 0 108px; padding: 10px 14px; }
  .film-label { flex: 0 0 auto; line-height: 1.8; font-size: 10px; }
  .film-label small, .film-more small { display: block; color: var(--ccs-muted); font-size: 9px; }
  .strip { display: flex; align-items: center; gap: 9px; flex: 1; max-height: 100%; padding: 2px; min-width: 0; }
  .film-item { flex: 0 0 91px; display: flex; flex-direction: column; align-items: center; padding: 0; gap: 4px; border: 0; background: transparent; min-width: 0; color: var(--ccs-muted); }
  .film-item:hover:not(:disabled) { background: transparent; color: var(--ccs-text); }
  .film-item.chosen { color: var(--ccs-accent-ink); }
  .film-image { display: grid; place-items: center; width: 100%; height: 62px; padding: 3px; background: var(--ccs-canvas); border: 1px solid var(--ccs-border-soft); }
  .film-image img { width: 100%; height: 100%; object-fit: contain; min-height: 0; }
  .film-item.chosen .film-image { border-color: var(--ccs-accent); outline: 1px solid var(--ccs-accent); }
  .film-number { font: 9px var(--ccs-mono); }
  .film-more { gap: 4px; min-width: 35px; }
  .sequence-grid { flex: 1; display: grid; grid-template-columns: repeat(auto-fill, minmax(126px, 1fr)); gap: 18px 13px; align-content: start; padding: 18px; }
  .grid-tile .film-image { height: 109px; }
  .result-bar { display: flex; align-items: center; gap: 10px; padding: 5px 12px; min-height: 32px; border-top: 1px solid var(--ccs-border); font-size: 11px; color: var(--ccs-muted); }
  .result-bar > :first-child { flex: 1; min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }

  .inspector-heading { padding-inline: 17px; }
  .settings { padding-inline: 17px; flex: 1; }
  .settings > section { padding-block: 17px; border-bottom: 1px solid var(--ccs-border-soft); }
  .settings > section:last-child { border: 0; }
  .settings h2 { font-size: 12px; font-weight: 500; margin: 0 0 13px; display: flex; align-items: center; gap: 9px; }
  .settings h2 small { font: 9px var(--ccs-mono); color: var(--ccs-accent-ink); }
  .settings select, .settings input:not([type='range']), .marks select { border-radius: 0; background: var(--ccs-bg); font-size: 11px; }
  .settings .field > .label, .option-label { color: var(--ccs-text-soft); font-size: 11px; }
  .option-label { margin: 9px 0 5px; }
  .buttons { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 7px; margin-bottom: 5px; }
  .buttons button { background: transparent; border-radius: 0; font-size: 11px; display: flex; align-items: center; justify-content: center; gap: 8px; padding: 0; }
  .orient { margin-top: 8px; }
  .orient span { border: 1px solid currentColor; width: 13px; height: 9px; }
  .orient button:last-child span { width: 9px; height: 13px; }
  .orient button.on { background: var(--ccs-accent-soft); border-color: var(--ccs-accent); }
  .read-order { gap: 0; }
  .read-order button.on { background: var(--ccs-ink); border-color: var(--ccs-ink); color: var(--ccs-bg); }
  .inline-field, .toggle-field { display: flex; align-items: center; justify-content: space-between; gap: 8px; font-size: 11px; margin-top: 8px; }
  .inline-field > span { white-space: nowrap; color: var(--ccs-muted); font: 10px var(--ccs-mono); }
  .inline-field input[type='number'] { width: 60px; min-height: 26px; padding: 0 4px; }
  .inline-field select { min-height: 28px; max-width: 145px; }
  .inline-field + .note { margin-top: 6px; font-size: 10px; }
  .toggle-field small { display: block; color: var(--ccs-muted); font-size: 9px; margin-top: 2px; }
  .switch { width: 28px; min-height: 16px; padding: 2px; display: flex; align-items: center; border-radius: 0; background: var(--ccs-bg); }
  .switch > span { width: 10px; height: 10px; background: var(--ccs-muted); }
  .switch.on { justify-content: flex-end; background: var(--ccs-ink); border-color: var(--ccs-ink); }
  .switch.on > span { background: var(--ccs-bg); }
  .range-field { display: block; margin: 7px 0 0; font-size: 11px; }
  .range-field span { display: flex; justify-content: space-between; }
  .range-field output { font: 10px var(--ccs-mono); color: var(--ccs-muted); }
  .range-field input { appearance: none; width: 100%; margin: 9px 0; height: 11px; }
  .range-field input::-webkit-slider-runnable-track { height: 2px; background: var(--ccs-border-strong); }
  .range-field input::-webkit-slider-thumb { appearance: none; width: 8px; height: 10px; margin-top: -4px; background: var(--ccs-accent); }
  .settings details { margin-top: 10px; }
  .settings summary { color: var(--ccs-muted); font-size: 11px; cursor: pointer; }
  .settings .warnline, .settings details .note { margin-top: 6px; }
  .diff-list { margin-top: 6px; max-height: 80px; overflow: auto; }
  .source-open { display: flex; align-items: center; justify-content: space-between; width: 100%; margin-top: 9px; font-size: 11px; }
  .settings-footer { display: flex; justify-content: space-between; align-items: center; height: 46px; flex: 0 0 46px; padding: 0 14px; border-top: 1px solid var(--ccs-border); }
  .settings-footer .ghost { display: flex; align-items: center; gap: 8px; padding: 0 7px; font-size: 11px; }
  .print-steps { font-size: 11px; color: var(--ccs-muted); padding-left: 17px; }
  .source-positions, .source-actions { display: flex; flex-wrap: wrap; gap: 8px; margin: 12px 0; align-items: center; }
  .source-positions > span { padding: 2px 6px; color: var(--ccs-warning); border: 1px dashed var(--ccs-border); font-size: 10px; }
  .marks { border: 1px solid var(--ccs-border); padding: 10px 12px 12px; margin: 14px 0; min-width: 0; }
  .marks legend { color: var(--ccs-muted); font-size: 11px; }
  .export-summary { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 10px; margin: 0 0 13px; }
  .export-summary dt { color: var(--ccs-muted); font-size: 10px; margin-bottom: 4px; }
  .export-summary dd { margin: 0; }
  .out-location { display: flex; gap: 8px; align-items: center; padding: 9px 0; }
  .out-location .path { flex: 1; }
  .dialog-actions { display: flex; gap: 8px; justify-content: flex-end; padding-top: 16px; flex-wrap: wrap; }
  .dialog-actions button { display: inline-flex; align-items: center; gap: 8px; }
  .compare-dialog { width: min(750px, calc(100vw - 32px)); }
  .comparisons { overflow-wrap: anywhere; }
  @media (max-width: 1030px) { .toolbar { padding-inline: 9px; } .tabs { gap: 11px; } .tools { gap: 3px; } .settings { padding-inline: 12px; } .filmstrip { padding-inline: 8px; } }
  @media (max-width: 800px) { .collage { overflow: auto; } .collage .workspace-layout { display: flex; flex-direction: column; flex: 0 0 auto; } .stage { height: 540px; } .settings { max-height: 520px; } }
  @media (max-height: 760px) { .filmstrip { height: 85px; flex-basis: 85px; } .film-image { height: 49px; } .settings > section { padding-block: 12px; } }
</style>

