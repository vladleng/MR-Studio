"""Browser regression for Track Header scrolling (existing Playwright test stack)."""
import functools
import http.server
import shutil
import sys
import threading
from pathlib import Path
from playwright.sync_api import sync_playwright

root = Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=root)
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
url = f"http://127.0.0.1:{server.server_port}/tools/design-lab/"
try:
    with sync_playwright() as p:
        executable = next((shutil.which(n) for n in ("chromium", "google-chrome", "chromium-browser") if shutil.which(n)), None)
        browser = p.chromium.launch(executable_path=executable, args=["--no-sandbox"])
        page = browser.new_page(viewport={"width": 1280, "height": 600})
        errors = []
        page.on("pageerror", lambda e: errors.append(str(e)))
        page.goto(url)
        page.wait_for_selector("#track-stage > *")
        page.wait_for_selector("#asset-grid .asset-card")
        assert page.evaluate("getComputedStyle(document.body).overflowY") == "auto"
        assert page.evaluate("document.scrollingElement.scrollHeight > innerHeight"), "short desktop document must scroll"
        page.locator(".app-header").hover()
        page.mouse.wheel(0, 1000)
        page.wait_for_function("window.scrollY > 0")
        page.evaluate("window.scrollTo(0,0)")
        grid = page.locator("#asset-grid")
        assert grid.evaluate("(e) => e.scrollHeight > e.clientHeight"), "asset grid must be bounded"
        grid.hover()
        page.mouse.wheel(0, 500)
        page.wait_for_function("document.getElementById('asset-grid').scrollTop > 0")
        page.locator("#layer-list .layer-select").first.click()
        page.wait_for_selector("#properties-form")
        page.locator("#prop-y").scroll_into_view_if_needed()
        assert page.locator("#prop-y").is_visible()
        page.locator("#restore-all-btn").scroll_into_view_if_needed()
        assert page.locator("#restore-all-btn").evaluate("(e) => {const r=e.getBoundingClientRect();return r.top>=0&&r.bottom<=innerHeight}")
        for size in ({"width": 1600, "height": 900}, {"width": 800, "height": 600}):
            page.set_viewport_size(size)
            page.evaluate("window.scrollTo(0,0)")
            assert grid.evaluate("(e) => e.scrollHeight > e.clientHeight")
            if size["width"] < 931:
                assert page.evaluate("document.scrollingElement.scrollHeight > innerHeight")
            page.locator("#restore-all-btn").scroll_into_view_if_needed()
            assert page.locator("#restore-all-btn").evaluate("(e) => {const r=e.getBoundingClientRect();return r.top>=0&&r.bottom<=innerHeight}")
        page.set_viewport_size({"width":1600,"height":900})
        page.locator('[data-mode="medium"]').click()
        page.locator('#preview-state').select_option('frozen')
        assert page.locator('[data-role="frozen"]').is_visible()
        assert page.locator('[data-role="freeze"]').is_visible()
        assert page.locator('[data-role="color"]').is_visible()
        page.locator('#layer-list .layer-select[title="medium-gain"]').click()
        page.locator('[data-preset="precision"]').click()
        assert page.locator('[data-role="gain"].resolved-fader').count()==1
        page.locator('#skin-thumbWidth').fill('11')
        page.locator('#skin-thumbWidth').press('Tab')
        page.wait_for_function("document.querySelector('[data-role=gain]').style.getPropertyValue('--thumb-width')==='11px'")
        page.wait_for_function("document.getElementById('save-status').textContent==='Сохранено в браузере'")
        page.reload()
        page.wait_for_selector('[data-role="gain"].resolved-fader')
        assert page.locator('[data-role="gain"]').evaluate("(e)=>e.style.getPropertyValue('--thumb-width')")=='11px'
        assert not errors, errors
        browser.close()
finally:
    server.shutdown()
print("PASS: real Chromium page/asset scrolling and inspector reachability at 1280x600, 1600x900, 800x600")
