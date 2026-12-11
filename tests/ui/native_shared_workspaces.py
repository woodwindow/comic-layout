"""Drive the workspace UI against real Windows decoders and export jobs.

Run Vite, build ccs_fixture_session, then use --bin and a new --out directory.
Only the native pickers are substituted with grants for the disposable fixture.
"""

import argparse
import sys
from pathlib import Path
from urllib.parse import urlsplit

from PIL import Image
from playwright.sync_api import expect, sync_playwright

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_print_workflow import Session, fixture


BRIDGE = """
const listeners = new Set();
Object.defineProperty(window.chrome, 'webview', {value: {
    addEventListener: (_, listener) => listeners.add(listener),
    removeEventListener: (_, listener) => listeners.delete(listener),
    postMessage: async function(request) {
        const reply = await window.callNative(request);
        for (const listener of listeners) listener({data: reply});
    },
}});
"""


class Bridge:
    def __init__(self, native, url):
        self.native = native
        self.url = url.rstrip("/")
        self.selections = []
        self.files = []
        self.steps = []
        self.dialogs = []
        self.resources = {}

    def call(self, request):
        method = request["method"]
        if method.startswith("dialogs."):
            self.dialogs.append((method, request["params"]))
        if method == "dialogs.selectDirectory":
            name = self.selections.pop(0)
            purpose = request["params"]["purpose"]
            grant = self.native.send({"fixtureDirectory": name, "purpose": purpose})
            reply = {"ok": True, "result": {"grant": {**grant, "purpose": purpose}}}
        elif method == "dialogs.selectFiles":
            path = str(self.files.pop(0))
            reply = {"ok": True, "result": {"file": {"fileId": path, "path": path, "purpose": "image"}}}
        else:
            reply = self.native.send(request)
        reply |= {"kind": "response", "requestId": request["requestId"]}
        self.steps.append((request, reply))
        result = reply.get("result")
        if isinstance(result, dict):
            rewritten = dict(result)
            for key in ("previewUrl", "thumbnailUrl"):
                if key in rewritten:
                    resource = self.native.send({"previewResource": rewritten[key]})
                    path = urlsplit(rewritten[key]).path
                    self.resources[path] = (resource["mime"], bytes.fromhex(resource["hex"]))
                    rewritten[key] = self.url + path
            reply = {**reply, "result": rewritten}
        return reply

    def preview(self, route):
        mime, data = self.resources[urlsplit(route.request.url).path]
        route.fulfill(status=200, content_type=mime, body=data)

    def latest(self, method):
        return [pair for pair in self.steps if pair[0]["method"] == method][-1]


def loaded(image):
    expect(image).to_be_visible(timeout=20000)
    expect(image).to_have_js_property("complete", True)
    assert image.evaluate("(el) => el.naturalWidth") > 0


def run(page, url, bridge, root):
    errors = []
    page.on("pageerror", lambda error: errors.append(str(error)))
    page.expose_function("callNative", bridge.call)
    page.add_init_script(BRIDGE)
    page.route("**/preview/**", bridge.preview)
    page.goto(url)
    active = page.locator(".pane.active")

    def nav(name):
        page.get_by_role("navigation").get_by_role("button", name=name, exact=False).click()
        expect(active.get_by_role("heading", name=name, exact=True)).to_be_visible()

    def choose(button, fixture_name):
        bridge.selections.append(fixture_name)
        active.get_by_role("button", name=button, exact=True).click()

    nav("漫画拼贴")
    choose("导入原稿", "原稿")
    expect(active.get_by_text("205 张图片", exact=True)).to_be_visible(timeout=20000)
    nav("排序命名")
    rows = active.locator(".list-row")
    expect(rows).to_have_count(205)
    loaded(rows.first.locator("img"))
    assert not any(p["params"].get("assetId", "").endswith("folio-205.jpg") for p, _ in bridge.steps)
    rows.last.scroll_into_view_if_needed()
    loaded(rows.last.locator("img"))
    active.locator("select").filter(has=page.get_by_role("option", name="倒序", exact=True)).select_option("desc")
    expect(rows.first).to_contain_text("folio-205.jpg")

    nav("图片选取")
    tiles = active.locator(".tile")
    expect(tiles).to_have_count(205)
    expect(tiles.first).to_contain_text("folio-205.jpg")
    loaded(tiles.first.locator("img"))
    tiles.last.scroll_into_view_if_needed()
    loaded(tiles.last.locator("img"))
    tiles.last.click()
    expect(tiles.last).to_have_attribute("aria-pressed", "true")
    nav("排序命名")
    expect(rows.first).to_contain_text("folio-205.jpg")
    nav("图片选取")
    expect(tiles.last).to_have_attribute("aria-pressed", "true")
    nav("自动分割")
    expect(active.locator(".list-row")).to_have_count(205)
    expect(active.locator(".list-row").first).to_contain_text("folio-205.jpg")
    expect(active.locator(".preview-info")).to_contain_text("folio-201.jpg")
    loaded(active.locator("figure img"))
    assert len(bridge.dialogs) == 1, bridge.dialogs
    print("205 originals: one picker, shared reverse order, real last thumbnails, selection retained", flush=True)

    active.get_by_label("命名方向").select_option("chinese")
    expect(active.locator(".parts div").first).to_contain_text("folio-201_02.jpg")
    choose("选择输出目录", "分割")
    active.get_by_role("button", name="开始分割", exact=True).click()
    active.get_by_role("button", name="用本次输出做漫画拼贴").click(timeout=30000)
    expect(page.locator(".pane.active").get_by_text("207 张图片", exact=True)).to_be_visible(timeout=30000)
    expect(active.locator(".paper img")).to_be_visible(timeout=30000)
    _, built = bridge.latest("plans.buildImposition")
    reading = built["result"]["readingPages"]
    pages = [entry for entry in reading if "folio-201_" in entry["assetPath"]]
    assert [(Path(page["assetPath"]).name, page["splitPart"], page["fit"]) for page in pages] == [
        ("folio-201_01.jpg", "right", "gutter"),
        ("folio-201_02.jpg", "left", "gutter"),
    ]
    assert all(entry.get("splitPart") is None for entry in reading if "folio-205.jpg" in entry["assetPath"])
    nav("排序命名")
    expect(rows).to_have_count(205)
    expect(rows.first).to_contain_text("folio-205.jpg")
    nav("图片选取")
    expect(tiles.last).to_have_attribute("aria-pressed", "true")
    print("split: 207 real files, right-left page order, gutter fit, shared originals retained", flush=True)

    nav("封面生成")
    loaded(active.locator(".sheet img"))
    regions = {
        "leftFlap": ("左勒口", (142, 22, 73)), "leftCover": ("封底", (46, 197, 63)),
        "spine": ("书脊", (119, 72, 186)), "rightCover": ("封面", (36, 119, 210)),
        "rightFlap": ("右勒口", (230, 157, 26)),
    }
    cover_images = root / "封面素材"
    cover_images.mkdir()
    bridge.native.send({"fixtureDirectory": cover_images.name, "purpose": "input"})
    for key, (name, color) in regions.items():
        path = cover_images / f"{key}.png"
        Image.new("RGB", (100, 140), color).save(path)
        bridge.files.append(path)
        button = active.get_by_role("button", name=f"更换{name}图片", exact=True)
        button.click()
        expect(button).to_have_attribute("title", f"{name} · {path.name}", timeout=15000)
    _, latest = bridge.latest("covers.preview")
    layout = latest["result"]["unfoldLayout"]
    assert [r["region"] for r in layout["regions"]] == list(regions)
    choose("选择输出目录", "印张")
    active.get_by_role("button", name="导出完整展开图", exact=True).click()
    expect(active.get_by_role("status")).to_contain_text("已生成", timeout=20000)
    with Image.open(root / "印张" / "封面_展开图.png") as exported:
        assert exported.size == (layout["width"], layout["height"])
        for region in layout["regions"]:
            pixel = exported.convert("RGB").getpixel((region["x"] + region["width"] // 2,
                                                       region["y"] + region["height"] // 2))
            assert pixel == regions[region["region"]][1], (region["region"], pixel)
    assert not errors, errors
    print("cover: all five native region keys matched labels and produced the assigned pixels", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--url", default="http://127.0.0.1:5188/")
    args = parser.parse_args()
    path = args.out.resolve()
    fixture(path)
    native = Session(args.bin.resolve() / "ccs_fixture_session.exe", path)
    try:
        with sync_playwright() as playwright:
            browser = playwright.chromium.launch(channel="msedge", headless=True)
            page = browser.new_page(viewport={"width": 1440, "height": 900})
            page.set_default_timeout(10000)
            run(page, args.url, Bridge(native, args.url), path)
            browser.close()
    finally:
        native.close()


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
