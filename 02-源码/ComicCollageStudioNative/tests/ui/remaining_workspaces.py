"""Browser checks for the Svelte workspaces using a deterministic WebView message bridge.

Start Vite before running. Native file writes are verified by ccs_acceptance_probe and CTest.
"""

import argparse
import sys

from playwright.sync_api import expect, sync_playwright


BRIDGE = r"""
const handlers = new Set();
const jobs = new Map();
const pendingGrants = [];
window.workspaceRequests = [];
window.workspaceDirectories = pendingGrants;
const asset = (dir, name, width = 80, height = 112) => ({
    name, path: dir + '/' + name, width, height, landscape: width > height, sizeBytes: 100,
});
const long = Array.from({length: 225}, (_, i) =>
    asset('D:/fixtures/long', 'p' + String(i + 1).padStart(3, '0') + '.png'));
const split = [asset('D:/fixtures/spreads', 'p001.png'),
               asset('D:/fixtures/spreads', 'p002.png', 201, 100)];
const splitOutput = ['p001.png', 'p002_01.png', 'p002_02.png'];
const splitScan = ['unrelated.png', 'p002_02.png', 'p001.png', 'p002_01.png']
    .map(name => asset('D:/fixtures/split-out', name));
const pdfScan = ['010.png', '002.png', '001.png']
    .map(name => asset('D:/fixtures/pdf-pages', name));
const img = 'data:image/svg+xml,' + encodeURIComponent(
    '<svg xmlns="http://www.w3.org/2000/svg" width="80" height="112"><rect width="80" height="112" fill="#a9ab93"/></svg>');
const sample = {
    canvasCount: 1, logicalPageCount: 2, sheetCount: 1, signatureCount: 1, warnings: [],
    canvases: [{index: 0, fileName: '001.png', groupDir: '', pages: [
        {assetPath: long[0].path, pageNumber: 1, blank: false, visualSlot: 0},
        {assetPath: long[1].path, pageNumber: 2, blank: false, visualSlot: 1},
    ]}], readingPages: [], paperWidthMm: 297, paperHeightMm: 210,
    audit: {ok: true, sourceCount: 2, duplicateSources: [], missingSources: [], blankCount: 0},
};
const books = ['测试书甲', '测试书乙'].map(name => ({
    name, path: 'D:/fixtures/books/' + name, imageCount: 8, printStatus: 'ready', printPlan: sample,
}));
const candidate = name => ({
    candidateId: name, name, path: 'D:/fixtures/tidy/' + name,
    totalBytes: 500, fileCount: 2, directoryCount: 1,
});
const candidates = ['a temp', 'b temp'].map(candidate);
const rect = (x, width) => ({x, y: 0, width, height: 100});
let batchRuns = 0;
let organizePlan;
const mock = (method, p) => {
    switch (method) {
        case 'app.initialize': return {appVersion: 'test', capabilities: {}};
        case 'grants.list': return {grants: []};
        case 'jobs.list': return {jobs: []};
        case 'projects.load': return {
            projectId: 'legacy', title: '旧版样本', activeWorkspace: 'collage', warnings: [],
            recipes: {collage: {impositionVersion: 'legacy'}, cover: {}},
            assets: ['old-a.png', 'old-b.png', 'old-c.png'].map((name, i) => ({
                assetId: 'id-' + i, fileId: 'asset-file-' + i, displayName: name,
                path: 'D:/fixtures/legacy/' + name, width: 80, height: 112, sizeBytes: 100,
            })), orderedAssetIds: ['id-2', 'id-1', 'id-0'], selectedAssetIds: ['id-1'],
        };
        case 'dialogs.selectDirectory':
            const grantId = pendingGrants.shift();
            if (!grantId) throw new Error('Unexpected directory dialog');
            return {grant: {grantId, path: 'D:/fixtures/' + grantId, purpose: p.purpose}};
        case 'dialogs.selectFiles':
            return {file: {fileId: 'fixture-file', path: 'D:/fixtures/picked.' + (p.purpose === 'pdf' ? 'pdf' : 'png'), purpose: p.purpose}};
        case 'assets.scan': return {
            assets: ({long, spreads: split, 'split-out': splitScan, 'pdf-pages': pdfScan})[p.directoryGrantId] ?? [],
            skipped: [], policy: p.workspace,
        };
        case 'previews.thumbnail':
            return {thumbnailUrl: img, thumbnailId: p.assetId, assetId: p.assetId,
                    width: 80, height: 112, mimeType: 'image/svg+xml'};
        case 'plans.buildImposition': return {
            ...sample, planId: 'plan', planVersion: 1, serialMapping: '{}', canvasCount: 2,
            canvases: [{...sample.canvases[0], groupDir: 'a组', fileName: '012.png'},
                       {...sample.canvases[0], index: 1, groupDir: 'b组', fileName: '003.png'}],
        };
        case 'plans.buildCanvas': return {width: 120, height: 90, placements: []};
        case 'previews.request': return {
            previewUrl: img, requestGeneration: p.requestGeneration, planId: p.planId,
            planVersion: p.planVersion, canvasIndex: p.canvasIndex, width: 80, height: 112, warnings: [],
        };
        case 'outputs.preflight': return {ok: true, problems: [], warnings: [], availableBytes: 50_000_000};
        case 'batch.preflight': {
            const matched = p.bookPaths ? books.filter(book => p.bookPaths.includes(book.path)) : books;
            return {
                root: 'D:/fixtures/books', books: matched, bookCount: matched.length, booksWithoutImages: [],
                steps: p.steps.map((step, index) => ({
                    index, operation: step.operation, outputs: [String(index).padStart(2, '0')],
                })), pipelineValid: p.steps.length > 0, problems: [], batchCompatibleDefault: false,
            };
        }
        case 'covers.preview': return {
            previewUrl: img, previewId: 'cover', width: 230, height: 100, scale: 1,
            pageCount: p.puzzleMode && p.doubleExport ? 2 : 1, unfoldExceedsCanvas: true,
            cropMarksInPreview: false, sizesText: '示例尺寸',
            geometry: {totalWidthMm: 250, totalHeightMm: 110, canvasWidthMm: 180, canvasHeightMm: 110},
            unfoldLayout: {width: 230, height: 100, regions: [
                {region: 'leftFlap', ...rect(0, 35)}, {region: 'leftCover', ...rect(35, 75)},
                {region: 'spine', ...rect(110, 10)}, {region: 'rightCover', ...rect(120, 75)},
                {region: 'rightFlap', ...rect(195, 35)},
            ], pageWindows: [[rect(26, 178)], [rect(120, 90)]]},
        };
        case 'organize.scan': return {candidates};
        case 'organize.plan': {
            const operations = p.items.map((item, index) => {
                const skipped = index === 0 && !p.backupExisting;
                return {
                    source: item.path, destination: 'D:/fixtures/' + (item.keep ? 'tidy-target/' : 'tidy-quarantine/') + candidates[index].name,
                    action: item.keep ? 'keep' : 'isolate', state: skipped ? 'skipped' : 'notAttempted',
                    backupPath: '', reason: skipped ? '同名冲突' : '',
                };
            });
            organizePlan = {
                planId: 'organize-1', planVersion: 1, kept: Number(p.backupExisting), isolated: 1,
                skipped: Number(!p.backupExisting), operations, warnings: [], executable: true,
            };
            return organizePlan;
        }
        case 'jobs.start': {
            const jobId = 'job-' + jobs.size;
            const operation = p.operation;
            const job = {jobId, operation, state: 'succeeded', phase: '', completed: 1, total: 1, producedPaths: []};
            if (operation === 'exportSelection') job.producedPaths = p.items.map(i => i.name.replace(/\.png$/, i.selected ? '_00.png' : '.png'));
            if (operation === 'exportOrder') job.producedPaths = p.orderedSources.map((_, i) => (i + 1) + '.png');
            if (operation === 'splitImages') job.producedPaths = splitOutput;
            if (operation === 'pdfToImages') job.producedPaths = ['001.png', '002.png'];
            if (operation === 'imagesToPdf') job.producedPaths = [p.fileName];
            if (operation === 'exportCollage') job.producedPaths = ['b组/003.png', 'serial_number.json', 'a组/012.png'];
            if (operation.startsWith('exportCover')) job.producedPaths = ['封面.png'];
            if (operation === 'runBatch') {
                const chosen = books.filter(book => !p.bookPaths || p.bookPaths.includes(book.path));
                job.items = chosen.map((book, index) => ({
                    source: book.name, destination: book.path, state: batchRuns === 0 && index === 1 ? 'failed' : 'done',
                }));
                job.state = batchRuns === 0 ? 'partial' : 'succeeded';
                batchRuns += 1;
            }
            if (operation === 'organizeOutput') {
                job.items = organizePlan.operations.map(item => ({...item, state: 'done', message: '移动'}));
                job.producedPaths = job.items.map(item => item.destination);
            }
            jobs.set(jobId, job);
            return {jobId};
        }
        case 'jobs.get': return jobs.get(p.jobId);
        default: return {};
    }
};
Object.defineProperty(window.chrome, 'webview', {value: {
    addEventListener: (_, handler) => handlers.add(handler),
    removeEventListener: (_, handler) => handlers.delete(handler),
    postMessage: (req) => {
        window.workspaceRequests.push(req);
        queueMicrotask(() => {
            try {
                const result = mock(req.method, req.params);
                for (const handler of handlers) handler({data: {
                    kind: 'response', requestId: req.requestId, ok: true, result,
                }});
            } catch (error) {
                for (const handler of handlers) handler({data: {
                    kind: 'response', requestId: req.requestId, ok: false,
                    error: {code: 'INTERNAL_ERROR', message: error.message},
                }});
            }
        });
    },
}});
"""


def run(page, url) -> None:
    failures = []
    page.on("pageerror", lambda error: failures.append(str(error)))
    page.add_init_script(BRIDGE)
    page.goto(url)
    active = page.locator(".pane.active")

    def nav(name):
        page.get_by_role("navigation").get_by_role("button", name=name, exact=False).click()
        expect(active.get_by_role("heading", name=name, exact=True)).to_be_visible()
        if name != "漫画拼贴":
            expect(active.get_by_text("排版参数", exact=True)).to_have_count(0)

    def choose(name, grant):
        page.evaluate("(id) => window.workspaceDirectories.push(id)", grant)
        active.get_by_role("button", name=name, exact=True).click()

    def requests(method):
        return page.evaluate("(method) => workspaceRequests.filter(r => r.method === method).map(r => r.params)", method)

    def job(operation):
        return [r for r in requests("jobs.start") if r["operation"] == operation][-1]

    def await_plan(first):
        for _ in range(100):
            plans = requests("plans.buildImposition")
            if plans and first in plans[-1]["assets"][0]:
                return plans[-1]["assets"]
            page.wait_for_timeout(30)
        raise AssertionError(f"No collage plan started with {first}")

    nav("排序命名")
    choose("选择原稿目录", "long")
    rows = active.locator(".list-row")
    expect(rows).to_have_count(225)
    expect(rows.first.locator("img")).to_be_visible()
    assert not any(p["assetId"].endswith("/p225.png") for p in requests("previews.thumbnail"))
    rows.last.scroll_into_view_if_needed()
    expect(rows.last.locator("img")).to_be_visible()
    rows.nth(224).get_by_role("checkbox").check()
    rows.nth(223).get_by_role("checkbox").check()
    active.get_by_role("button", name="上移已选").click()
    expect(rows.nth(222)).to_contain_text("p224.png")
    active.get_by_role("button", name="撤销调整").click()
    expect(rows.last).to_contain_text("p225.png")
    active.get_by_role("button", name="清空勾选").click()
    # Drag near the list start. The first target receives the row above, before its midpoint.
    rows.first.scroll_into_view_if_needed()
    rows.nth(2).drag_to(rows.first, target_position={"x": 120, "y": 4})
    expect(rows.first).to_contain_text("p003.png")
    choose("选择输出目录", "sort-out")
    active.get_by_role("button", name="导出编号副本").click()
    expect(active.get_by_role("status")).to_contain_text("225 个编号文件")
    assert job("exportOrder")["orderedSources"][0].endswith("p003.png")
    active.get_by_role("button", name="用于漫画拼贴").click()
    assert len(await_plan("p003.png")) == 225
    print("sort: visible last thumbnail, multi-row move, undo, drag, 225 copies and ordered collage handoff")

    nav("图片选取")
    choose("选择原稿目录", "long")
    tiles = active.locator(".tile")
    expect(tiles).to_have_count(225)
    expect(tiles.first.locator("img")).to_be_visible()
    assert not any(p["targetLongEdge"] == 320 and p["assetId"].endswith("/p225.png")
                   for p in requests("previews.thumbnail"))
    tiles.last.scroll_into_view_if_needed()
    expect(tiles.last.locator("img")).to_be_visible()
    tiles.nth(222).click()
    tiles.nth(224).click(modifiers=["Shift"])
    active.get_by_role("button", name="只看已选").click()
    expect(tiles).to_have_count(3)
    for index, tile in enumerate(tiles.all(), 1):
        expect(tile.locator(".checkmark")).to_have_text(str(index))
    tiles.last.press("Space")
    expect(page.get_by_role("dialog")).to_be_visible()
    expect(page.get_by_role("dialog").get_by_role("img")).to_be_visible()
    page.keyboard.press("Escape")
    expect(page.get_by_role("dialog")).to_have_count(0)
    choose("选择输出目录", "select-out")
    active.get_by_role("button", name="导出结果").click()
    expect(active.get_by_role("status")).to_contain_text("225 张")
    selection = job("exportSelection")["items"]
    assert [entry["name"] for entry in selection if entry["selected"]] == ["p223.png", "p224.png", "p225.png"]
    nav("工具箱")
    nav("图片选取")
    expect(tiles).to_have_count(3)
    print("selection: visible last thumbnail, range badges, filter, Space, all 225 copies and state retained")

    nav("自动分割")
    choose("选择原稿目录", "spreads")
    expect(active.locator("figure img")).to_be_visible()
    expect(active.locator(".parts div").first).to_contain_text("p002_01.png")
    active.get_by_label("命名方向").select_option("chinese")
    expect(active.locator(".parts div").first).to_contain_text("p002_02.png")
    choose("选择输出目录", "split-out")
    active.get_by_role("button", name="开始分割", exact=True).click()
    active.get_by_role("button", name="用本次输出做漫画拼贴").click()
    assert [p.rsplit("/", 1)[-1] for p in await_plan("p001.png")] == ["p001.png", "p002_01.png", "p002_02.png"]
    print("split: first landscape preview, left/right direction and exact output-order handoff")

    nav("工具箱")
    active.get_by_role("button", name="选择 PDF 文件").click()
    expect(active.get_by_role("complementary", name="转档设置")).to_be_visible()
    choose("选择图片输出目录", "pdf-pages")
    active.get_by_role("button", name="导出图片", exact=True).click()
    active.get_by_role("button", name="用于漫画拼贴").click()
    assert [p.rsplit("/", 1)[-1] for p in await_plan("pdf-pages/001.png")] == ["001.png", "002.png"]
    choose("设置输出目录", "collage-out")
    active.get_by_role("button", name="导出拼贴").click()
    page.get_by_role("dialog").get_by_role("button", name="确认导出").click()
    active.get_by_role("button", name="转到 PDF").click()
    expect(active.get_by_text("拼贴导出顺序", exact=False)).to_be_visible()
    choose("选择 PDF 输出目录", "pdf-out")
    active.get_by_role("button", name="生成 PDF", exact=True).click()
    expect(active.get_by_role("status")).to_contain_text("PDF 生成完成")
    assert [path.replace("\\", "/").rsplit("/", 2)[-2:] for path in job("imagesToPdf")["images"]] == [
        ["a组", "012.png"], ["b组", "003.png"],
    ]
    print("toolbox: PDF pages use PDF order, collage groups export in plan order; unrelated files excluded")

    nav("封面生成")
    expect(active.locator(".sheet img")).to_be_visible()
    expect(active.locator(".crop")).to_have_count(1)
    active.get_by_role("button", name="更换封面图片", exact=True).click()
    expect(active.get_by_role("button", name="更换封面图片", exact=True)).to_have_attribute("title", "封面 · picked.png")
    choose("选择输出目录", "cover-out")
    for exact, operation in [
        ("导出画布封面 →", "exportCoverCanvas"), ("导出完整展开图", "exportCoverUnfold"), ("导出尺寸信息", "exportCoverSizes")
    ]:
        active.get_by_role("button", name=exact, exact=True).click()
        expect(active.get_by_role("status")).to_contain_text("已生成")
        assert job(operation)["images"]["rightCover"] == "fixture-file"
    print("cover: actual window metadata overlay, region assignment, three export operations")

    nav("批量处理")
    expect(active.get_by_label("输出 DPI（仅元数据）")).to_be_visible()
    expect(active.get_by_label("每帖纸张数")).to_have_count(0)
    active.get_by_label("装订").select_option("骑马钉")
    sheets = active.get_by_label("每帖纸张数")
    expect(sheets).to_be_enabled()
    sheets.fill("1")
    sheets.press("Tab")
    active.get_by_label("排页版本").select_option("legacy")
    group = active.get_by_label("旧版每组参数")
    expect(group).to_have_value("2")
    active.get_by_label("装订").select_option("自然顺序")
    expect(group).to_be_disabled()
    active.get_by_label("排页版本").select_option("corrected")
    choose("选择批处理根目录", "books")
    active.get_by_label("试排书目").select_option("D:/fixtures/books/测试书甲")
    active.get_by_role("button", name="试排一本", exact=True).click()
    expect(active.locator(".trial")).to_contain_text("001.png")
    assert requests("batch.preflight")[-1]["bookPaths"] == ["D:/fixtures/books/测试书甲"]
    active.get_by_role("button", name="运行整批").click()
    expect(active.get_by_role("status")).to_contain_text("成功 1 本，失败 1 本")
    active.get_by_role("button", name="仅重跑失败的 1 本").click()
    expect(active.get_by_role("status")).to_contain_text("成功 1 本，失败 0 本")
    assert job("runBatch")["bookPaths"] == ["D:/fixtures/books/测试书乙"]
    assert job("runBatch")["recipe"]["impositionVersion"] == "corrected"
    assert not job("runBatch")["batchCompatible"]
    print("batch: one-book print preview, partial result and retry of failed title only")

    nav("最终整理")
    choose("选择根目录并扫描", "tidy")
    active.get_by_role("button", name="隔离", exact=True).first.click()
    choose("选择目标目录", "tidy-target")
    choose("选择隔离目录", "tidy-quarantine")
    active.get_by_role("button", name="生成整理预览").click()
    expect(active.get_by_text("同名冲突", exact=True)).to_be_visible()
    active.get_by_label("同名目录先备份").check()
    active.get_by_role("button", name="生成整理预览").click()
    expect(active.get_by_text("可执行 2")).to_be_visible()
    active.get_by_role("button", name="确认执行", exact=True).click()
    expect(active.get_by_role("heading", name="逐项结果")).to_be_visible()
    expect(active.get_by_text("D:/fixtures/tidy-target/a temp", exact=True).last).to_be_visible()
    assert job("organizeOutput") == {"operation": "organizeOutput", "planId": "organize-1", "planVersion": 1}
    print("organize: sources and destinations, conflict preview, exact plan confirmation and actual result")

    nav("漫画拼贴")
    active.get_by_role("button", name="打开项目").click()
    await_plan("old-c.png")
    nav("排序命名")
    expect(rows.first).to_contain_text("old-c.png")
    expect(rows.first.locator("img")).to_be_visible()
    assert any(p.get("fileId") == "asset-file-2" for p in requests("previews.thumbnail"))
    nav("图片选取")
    expect(active.get_by_role("button", name="old-b.png", exact=True)).to_have_attribute("aria-pressed", "true")
    expect(active.get_by_role("button", name="old-a.png", exact=True)).to_have_attribute("aria-pressed", "false")
    print("projects: restored assets, saved sort order, file-granted previews and selected tile")
    assert not failures, failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="http://127.0.0.1:5188/")
    parser.add_argument("--browser", default="msedge")
    args = parser.parse_args()
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel=args.browser, headless=True)
        page = browser.new_page(viewport={"width": 1440, "height": 900})
        page.set_default_timeout(4500)
        page.route("**/favicon.ico", lambda route: route.fulfill(status=204, body=""))
        # Install the bridge before the application imports. Subsequent navigation is in-page.
        run(page, args.url)
        browser.close()


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
