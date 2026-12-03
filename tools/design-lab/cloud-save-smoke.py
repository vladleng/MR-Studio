"""Exercise the published editor against a mock cloud save API in Chromium."""
import functools
import http.server
import json
import shutil
import sys
import threading
from pathlib import Path
from playwright.sync_api import sync_playwright

root = Path(sys.argv[1]).resolve()
layout = json.loads((root / "assets/ui/mr-uds/layouts/mr-track-panel-layout-v1.json").read_text())
handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=root)
with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        with sync_playwright() as playwright:
            executable = next((path for name in ("chromium", "google-chrome", "chromium-browser")
                               if (path := shutil.which(name))), None)
            browser = playwright.chromium.launch(executable_path=executable)
            page = browser.new_page(viewport={"width": 1600, "height": 900})
            page.route("**/cloud-config.json", lambda route: route.fulfill(json={"url": "https://design-save.test"}))
            page.on("pageerror", lambda error: print(error, flush=True))
            saves = []

            def cloud(route):
                request = route.request
                path = request.url.removeprefix("https://design-save.test")
                headers = {"Access-Control-Allow-Origin": "*", "Access-Control-Allow-Headers": "authorization, content-type",
                           "Access-Control-Allow-Methods": "GET, POST, OPTIONS"}
                def reply(**kwargs):
                    route.fulfill(headers=headers, **kwargs)
                if request.method == "OPTIONS":
                    reply(status=204)
                elif path == "/auth/start":
                    reply(json={"id": "test-session", "userCode": "TEST-123", "interval": 0.1, "expiresIn": 30})
                elif path == "/auth/poll":
                    reply(json={"authorized": True})
                elif path == "/layout" and request.method == "GET":
                    reply(json={"layout": layout, "draft": False})
                else:
                    saves.append(request.post_data_json)
                    assert request.headers["authorization"] == "Bearer test-session"
                    if len(saves) == 1:
                        reply(json={"digest": "a" * 64, "commit": "test",
                                            "pullRequest": "https://github.com/vladleng/MR-Studio/pull/42"})
                    else:
                        reply(status=409, json={"error": "Макет в GitHub изменился"})

            page.route("https://design-save.test/**", cloud)
            page.goto(f"http://127.0.0.1:{server.server_port}/tools/design-lab/")
            page.wait_for_selector("#track-stage > *")
            save = page.get_by_role("button", name="Сохранить в GitHub")
            save.click()
            page.wait_for_selector("#cloud-auth[open]")
            assert page.locator("#cloud-auth code").text_content() == "TEST-123"
            page.wait_for_selector("#cloud-pr:not([hidden])")
            assert page.locator("#cloud-pr").get_attribute("href").endswith("/42")
            assert len(saves[0]["expected"]) == 64
            assert saves[0]["layout"]["schemaVersion"] == 1
            save.click()
            page.wait_for_function("document.querySelector('#cloud-save-result').textContent.includes('изменился')")
            assert saves[1]["expected"] == "a" * 64
            assert page.locator("#export-btn").is_enabled()
            browser.close()
    finally:
        server.shutdown()
print("PASS: Chromium cloud sign-in, save, PR link and conflict recovery")
