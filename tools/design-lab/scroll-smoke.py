"""Browser regression for Track Header scrolling (existing Playwright test stack)."""
import functools
import http.server
import json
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
        revision_file = root / "tools/design-lab/revision.json"
        if revision_file.is_file():
            revision = json.loads(revision_file.read_text(encoding="utf-8"))["commit"]
            resources = page.evaluate("performance.getEntriesByType('resource').map(e => e.name)")
            for filename in ("app.js", "layout-model.mjs", "layout-package.mjs", "styles.css"):
                assert f"{url}{filename}?v={revision}" in resources, f"{filename} must use the current Pages revision"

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
        assert not page.locator('[data-role="frozen"]').is_visible(), "approved medium Frozen badge is hidden"
        page.locator('[data-mode="expanded"]').click()
        assert page.locator('[data-role="frozen"]').is_visible(), "approved expanded Frozen badge is visible"
        page.locator('[data-mode="medium"]').click()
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
        page.locator('#track-type').select_option('bus')
        assert page.locator('[data-role="gain-value"]').is_visible()
        assert page.locator('[data-role="record"]').count() == 0
        page.locator('#layer-list .layer-select[title="medium-gain-value"]').click()
        page.locator('#prop-visible').uncheck()
        page.locator('#track-type').select_option('folder')
        assert page.locator('[data-role="folder-toggle"]').is_visible()
        assert page.locator('[data-role="folder-menu"]').is_visible()
        page.locator('#track-type').select_option('fx')
        assert page.locator('[data-role="gain-value"]').is_visible()
        assert page.locator('[data-role="input"]').count() == 0
        with page.expect_download() as downloaded:
            page.locator('#export-btn').click()
        payload = Path(downloaded.value.path()).read_bytes()
        layouts = json.loads(payload)['layout']['trackTypes']
        def gain_visible(track):
            return next(e['visible'] for e in layouts[track]['medium']['elements'] if e['id'] == 'medium-gain-value')
        assert not gain_visible('bus') and gain_visible('fx')
        page.locator('#import-file').set_input_files({'name': 'types.json', 'mimeType': 'application/json', 'buffer': payload})
        page.wait_for_function("document.getElementById('toast').textContent.includes('Полный макет импортирован')")
        page.locator('#track-type').select_option('bus')
        assert page.locator('[data-role="gain-value"]').count() == 0
        page.locator('#track-type').select_option('folder-bus')
        assert page.locator('[data-role="folder-toggle"]').is_visible()
        assert page.locator('[data-role="gain"]').evaluate("(el) => getComputedStyle(el).opacity") == "1"
        assert not page.locator('[data-role="record"]').count()
        page.locator('#track-type').select_option('instrument')
        for mode in ('compact', 'medium', 'expanded'):
            page.locator(f'[data-mode="{mode}"]').click()
            assert page.locator('[data-role="instrument-editor"] img').is_visible()
            assert page.locator('[data-role="record"]').is_visible()
            assert page.locator('[data-role="monitor"]').is_visible()
            if mode != 'compact':
                assert page.locator('[data-role="input"]').inner_text() == "MIDI: off"
        page.locator('#layer-list .layer-select[title="expanded-instrument-editor"]').click()
        assert page.locator('#prop-asset').is_visible()
        # Group preview state lives in its own section and does not change native layout.
        with page.expect_download() as downloaded:
            page.locator('#export-btn').click()
        before_group = json.loads(Path(downloaded.value.path()).read_bytes())
        page.locator('#preview-group').click()
        rows = page.locator('#group-stack .group-row')
        assert rows.count() == 7
        assert page.locator('[data-track-id="t5"]').get_attribute('data-depth') == '2'
        page.locator('[data-track-id="t1"] [data-role="folder-toggle"]').click()
        assert rows.count() == 3
        page.locator('[data-track-id="t1"] [data-role="folder-toggle"]').click()
        assert rows.count() == 7
        page.locator('#group-parent').select_option('t4')
        page.locator('#group-add-type').select_option('instrument')
        page.locator('#group-add').click()
        assert rows.count() == 8
        assert page.locator('[data-track-id="t8"]').get_attribute('data-depth') == '2'
        for height, mode in ((64,'COMPACT'),(112,'MEDIUM'),(160,'EXPANDED')):
            page.locator(f'[data-group-height="{height}"]').click()
            assert page.locator('#group-profile-label').inner_text() == mode
            assert rows.first.evaluate('(e)=>e.offsetHeight') == height
            assert page.locator('[data-track-id="t8"] .group-track-stage').evaluate('(e)=>e.offsetHeight') == height-2
        page.locator('#group-edit').click()
        assert page.locator('#track-type').input_value() == 'instrument'
        assert page.locator('#single-preview-panel').is_visible()
        page.locator('#preview-group').click()
        assert rows.count() == 8
        page.locator('#group-remove').click()
        assert rows.count() == 7
        page.locator('#preview-single').click()
        with page.expect_download() as downloaded:
            page.locator('#export-btn').click()
        assert json.loads(Path(downloaded.value.path()).read_bytes())['layout'] == before_group['layout']
        # Color draft is independent from layout and survives reload.
        page.locator('#colors-panel summary').click()
        page.locator('#theme-channel').fill('#123456')
        page.locator('#theme-channel').press('Tab')
        assert page.locator('#track-stage').evaluate("(e)=>getComputedStyle(e).backgroundColor") == 'rgb(18, 52, 86)'
        page.locator('#swatch-hex').fill('#ABCDEF')
        page.locator('#swatch-hex').press('Tab')
        assert page.locator('#track-stage [data-role="color"]').evaluate("(e)=>getComputedStyle(e).backgroundColor") == 'rgb(171, 205, 239)'
        # Distinct channel roles update both linked previews with a single HEX.
        for role, value, types, rgb in (
            ('folder','#456789',('folder','folder-bus'),'rgb(69, 103, 137)'),
            ('fx','#56789A',('fx',),'rgb(86, 120, 154)'),
            ('bus','#6789AB',('bus',),'rgb(103, 137, 171)')):
            page.locator('#channel-bg-'+role).fill(value)
            page.locator('#channel-bg-'+role).press('Tab')
            for channel_type in types:
                samples=page.locator('[data-channel-sample="'+channel_type+'"]')
                assert samples.count()==2
                for sample in samples.all():
                    assert sample.evaluate("(e)=>getComputedStyle(e).backgroundColor")==rgb
                page.locator('#track-type').select_option(channel_type)
                assert page.locator('#track-stage').evaluate("(e)=>getComputedStyle(e).backgroundColor")==rgb
        page.locator('#colors-panel summary').click()
        page.locator('#track-type').select_option('audio')
        page.locator('[data-mode="medium"]').click()
        page.locator('#layer-list .layer-select[title="medium-mute"]').click()
        page.locator('#appearance-edit-state').select_option('active')
        page.locator('#appearance-background').fill('#AABBCC')
        page.locator('#appearance-background').press('Tab')
        assert page.locator('#track-stage [data-role="mute"]').evaluate("(e)=>getComputedStyle(e).backgroundColor") == 'rgb(170, 187, 204)'
        page.locator('#appearance-edit-state').select_option('normal')
        page.locator('#preview-group').click()
        assert page.locator('#group-stack .group-track-stage').first.evaluate("(e)=>getComputedStyle(e).backgroundColor") == 'rgb(69, 103, 137)'
        for channel_type, rgb in (('audio','rgb(18, 52, 86)'),('instrument','rgb(18, 52, 86)'),('folder-bus','rgb(69, 103, 137)'),('bus','rgb(103, 137, 171)'),('fx','rgb(86, 120, 154)')):
            assert page.locator('#group-stack [data-track-type="'+channel_type+'"]').first.evaluate("(e)=>getComputedStyle(e).backgroundColor")==rgb
        page.locator('#preview-single').click()
        page.reload()
        page.wait_for_selector('#track-stage [data-role="color"]')
        assert page.locator('#track-stage').evaluate("(e)=>getComputedStyle(e).backgroundColor") == 'rgb(18, 52, 86)'
        assert page.locator('#track-stage [data-role="color"]').evaluate("(e)=>getComputedStyle(e).backgroundColor") == 'rgb(171, 205, 239)'
        with page.expect_download() as downloaded:
            page.locator('#colors-panel summary').click()
            page.locator('#colors-export').click()
        color_payload=json.loads(Path(downloaded.value.path()).read_bytes())
        assert color_payload['theme']['channel']=='#123456'
        assert color_payload['channelBackgrounds']=={'folder':'#456789','fx':'#56789A','bus':'#6789AB'}
        page.locator('#track-type').select_option('folder-bus')
        assert page.locator('#track-stage').evaluate("(e)=>getComputedStyle(e).backgroundColor")=='rgb(69, 103, 137)'
        page.locator('#channel-bg-folder').locator('..').get_by_role('button').click()
        assert page.locator('#track-stage').evaluate("(e)=>getComputedStyle(e).backgroundColor")=='rgb(18, 52, 86)'
        with page.expect_download() as downloaded:
            page.locator('#export-btn').click()
        portable = Path(downloaded.value.path()).read_bytes()
        package = json.loads(portable)
        assert package['layout'] == before_group['layout']
        assert package['colors']['theme']['channel'] == '#123456'
        assert package['colors']['palette'][8]['hex'] == '#ABCDEF'
        assert package['group']['height'] == 160
        assert package['icons'] and all('<svg' in icon['svg'] for icon in package['icons'])
        fresh = browser.new_page()
        fresh.on('pageerror', lambda e: errors.append(str(e)))
        fresh.route('**/assets/ui/mr-uds/svg/**', lambda route: route.abort())
        fresh.goto(url)
        fresh.wait_for_selector('#asset-grid .asset-card')
        fresh.locator('#import-file').set_input_files({'name':'portable.json','mimeType':'application/json','buffer':portable})
        fresh.wait_for_function("document.getElementById('toast').textContent.includes('Полный макет импортирован')")
        fresh.wait_for_function("""[...document.querySelectorAll('#track-stage img')].some(i=>i.complete&&i.naturalWidth&&i.src.startsWith('data:image/svg+xml'))""")
        fresh.locator('#preview-group').click()
        assert fresh.locator('#group-height').input_value() == '160'
        fresh.locator('#preview-single').click()
        legacy = json.dumps(package['layout']).encode('utf-8')
        fresh.locator('#import-file').set_input_files({'name':'legacy.json','mimeType':'application/json','buffer':legacy})
        fresh.wait_for_function("document.getElementById('toast').textContent.includes('Макеты Track Header импортированы')")
        assert fresh.locator('#theme-channel').input_value() == '#123456'
        fresh.close()
        assert color_payload['palette'][8]['hex']=='#ABCDEF'
        assert color_payload['overrides']['audio/medium/medium-mute']['active']['background']=='#AABBCC'
        assert not errors, errors
        browser.close()
finally:
    server.shutdown()
print("PASS: real Chromium page/asset scrolling and inspector reachability at 1280x600, 1600x900, 800x600")
