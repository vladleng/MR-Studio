# MR Design Lab — Track Header + component inventory

Serve the repository root over HTTP (`python -m http.server 8000`) or GitHub Pages. No JUCE build is required for browser editing.

The Track Header editor reads the same approved `assets/ui/mr-uds/layouts/mr-track-panel-layout-v1.json` used by the native bundled loader. There is no separate handwritten default. Local drafts are isolated by baseline identity; older drafts are preserved and can be explicitly recovered. Reset reloads the approved layout; export retains schema v1 and required semantic roles. Browser rendering is an approximation, not JUCE pixel parity. Native code currently maps only existing roles and selected track icons; arbitrary decorative SVG and label/style changes are not guaranteed native behavior. The full catalog is available for browser design; no new native binding or DSP behavior is implied.

`components.html` lists inspected native blocks with source references pinned to the inventory revision; only Track Header is editable today. Further adapters belong to #247, Browser Bridge to #246, publication and browser QA to #248. MR Live editor remains independent of this slice.

Run `node --test tools/design-lab/layout-model.test.mjs` for focused model checks. Real HTTP browser and Windows visual parity remain separate acceptance checks.

## Pages deployment (#248)

`design-lab-pages.yml` validates the browser contract on PRs and builds a static allowlisted artifact from main after merge. The artifact includes the current editor and MR UDS, preserves the existing root, SVG gallery, preview routes and legacy icons from `gh-pages`, and records the published commit in `tools/design-lab/revision.json`. No application C++ or SDK content is copied. The workflow deploys only on main. Before enabling automatic publication, a repository administrator must explicitly select **Settings → Pages → Build and deployment → Source → GitHub Actions**. The previous branch-based deployment remains unchanged until that setting is switched. Do not merge or switch publication before acceptance. A manual workflow dispatch on main can republish.

For PR acceptance, download the **design-lab-preview-SHA** artifact from the Pages workflow, unpack it into an empty folder, then run `python -m http.server 8000` from that folder and open `http://localhost:8000/tools/design-lab/`. This preview does not publish to the production site or overwrite browser drafts from GitHub Pages (different origin).

### Track Header — первый срез #247

Канонический v1 layout дополнен ролями freeze/frozen/color; прежние v1 exports поддерживаются (в native — fallback, в браузере — additive migration). Gain skin — опциональный resolved `faderVisual`, библиотека horizontal presets лежит в `assets/ui/mr-uds/layouts/mr-track-header-fader-skins.json`. Изменение skin не меняет `style` существующего Handle, жесты, dB mapping или Undo. Presets — параметрический дизайн, а не произвольные SVG-скины. Native default сохраняет прежнюю отрисовку. Preview состояния не подключены к DAW. Save Design использует явный браузерный directory picker: выберите корень локального checkout. Сохранение блокируется, если канонический файл не совпадает с базой или последней сохранённой версией. Далее commit/PR по AGENTS.md. Экспорт JSON остаётся fallback. Прямой GitHub save, полноценный Bridge и миграция остальных ролей остаются следующими срезами.


## Independent design checks (#247 / #248)

The existing Pages workflow is the Design Assets loop: JSON/SVG registry validation,
layout/component compatibility, model tests and a real Chromium editor smoke
(scrolling, inspector, skin changes, persistence, export/import and invalid JSON).
It never configures or compiles the audio engine. A PR or manual dispatch on a
working branch produces `design-lab-preview-SHA`; serve the unpacked artifact as
above. Its `revision.json` identifies the exact head commit. Only main deploys.

`tools/ci/design_scope.py` compares the complete merge-base diff, including deleted
paths. Unknown files, renames, schema/role/binding changes and mixed functional
changes retain normal checks. Design-only assets/editor changes skip the automatic
Windows compile/host jobs. The narrow Design UI source allowance covers only colour
literal substitutions in ConceptSkin/DesignTokens; native code changes beyond that
(including Desktop and layout adapters) use normal checks. This is intentionally
conservative until those adapters are separated from functional code.

For a separate diagnostic EXE, opt in to the existing **Windows JUCE GUI compile**
workflow with `design_ui_exe=true` on a design-only working branch. A same-repository
PR can use a `[design-ui]` title prefix at creation or on the next push. This opts in
to linking the real Studio target using the existing public GUI configuration
(ASIO/ARA OFF, Studio only). The `studio-ui` test list is shared with Release:
Track Header Layout, Asset Design and existing MIDI/UI tests. No transcription,
Separation, DSP or full Core suites are selected by the diagnostic job. Functional
PR diffs still run their ordinary independent checks; a manual design-only request
on a functional/unknown diff is rejected.

Only after successful source/configured/PE version checks and UI tests does the job
upload `design-ui-exe-SHA`. It contains the EXE, scanner/crash helpers, notices,
SHA256 provenance and explicit diagnostic identity; no SDKs, fixtures, private
assets or production runtime workers. `design-ui-tests-SHA` retains UI results and
Asset Design snapshots. This is a checking executable without ASIO/ARA, not a Release
acceptance package; it does not supply Core/Release acceptance evidence.

For an actual Windows acceptance package, the existing `studio-ui` candidate
profile retains same-SHA Core evidence and every Packaging Preflight/final package
verifier. The same targeted UI tests are mandatory there too. A functional or
unknown diff automatically promotes that UI candidate request to the normal
`profile` before dependency planning. Integration and other Release profiles remain
unchanged. A Pages preview is separate from both executable artifacts.

### Reuse a compatible Windows EXE

For the implemented Track Header v1 roles, export JSON from the branch preview,
then use **Options → Load Track Header JSON…** in an already built Studio. Enable
**Options → Hot Reload Track Header JSON** explicitly and save subsequent exports
over the selected file. Save Design can write the same file in a local checkout.
The watcher waits for stable file metadata, retains the last valid layout after an
invalid/temporarily missing file, and defers changes during recording/name edits/
gestures. Restore Default returns to that EXE's embedded layout; Hot Reload starts OFF.

Compatibility is determined by the compiled parser/adapters, not the application
version alone. Existing geometry/visibility and resolved Gain `faderVisual` values
can update without rebuilding. New roles/schema/adapters, SVG replacement and
catalog/token changes are not automatically loaded by this watcher. Use an EXE
built after the relevant adapters landed; an older EXE can ignore optional fields.
The existing `--track-layout-smoke <JSON>` entry checks native parsing, profile
boundaries and import/fallback/toggle contracts with an offline Desktop fixture.
It does not prove file-watcher timing or visual/hardware acceptance. For example,
from the unpacked Windows candidate in PowerShell:

```powershell
& '.\Moon River Studio JUCE.exe' --track-layout-smoke 'C:\design\mr-track-panel-layout-v1.json'
```

Keep this preview file separate from user projects. Check actual controls, skin,
invalid-file recovery and restoration on the selected EXE before accepting a design.
