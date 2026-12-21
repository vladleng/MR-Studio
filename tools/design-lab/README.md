# MR Design Lab — Track Header + component inventory

Serve the repository root over HTTP (`python -m http.server 8000`) or GitHub Pages. No JUCE build is required for browser editing.

The Track Header editor reads the same approved `assets/ui/mr-uds/layouts/mr-track-panel-layout-v1.json` used by the native bundled loader. There is no separate handwritten default. Local drafts are isolated by baseline identity; older drafts are preserved and can be explicitly recovered. Reset reloads the approved layout; export retains schema v1 and required semantic roles. Browser rendering is an approximation, not JUCE pixel parity. Native code currently maps only existing roles and selected track icons; arbitrary decorative SVG and label/style changes are not guaranteed native behavior. The full catalog is available for browser design; no new native binding or DSP behavior is implied.

`components.html` lists inspected native blocks with source references pinned to the inventory revision; only Track Header is editable today. Further adapters belong to #247, Browser Bridge to #246, publication and browser QA to #248. MR Live editor remains independent of this slice.

Run `node --test tools/design-lab/layout-model.test.mjs` for focused model checks. Real HTTP browser and Windows visual parity remain separate acceptance checks.

## Pages deployment (#248)

`design-lab-pages.yml` validates the browser contract on PRs and builds a static allowlisted artifact from main after merge. The artifact includes the current editor and MR UDS, preserves the existing root, SVG gallery, preview routes and legacy icons from `gh-pages`, and records the published commit in `tools/design-lab/revision.json`. No application C++ or SDK content is copied. The workflow deploys only on main. Before enabling automatic publication, a repository administrator must explicitly select **Settings → Pages → Build and deployment → Source → GitHub Actions**. The previous branch-based deployment remains unchanged until that setting is switched. Do not merge or switch publication before acceptance. A manual workflow dispatch on main can republish.

For PR acceptance, download the **design-lab-preview** artifact from the Pages workflow, unpack it into an empty folder, then run `python -m http.server 8000` from that folder and open `http://localhost:8000/tools/design-lab/`. This preview does not publish to the production site or overwrite browser drafts from GitHub Pages (different origin).

### Track Header — первый срез #247

Канонический v1 layout дополнен ролями freeze/frozen/color; прежние v1 exports поддерживаются (в native — fallback, в браузере — additive migration). Gain skin — опциональный resolved `faderVisual`, библиотека horizontal presets лежит в `assets/ui/mr-uds/layouts/mr-track-header-fader-skins.json`. Изменение skin не меняет `style` существующего Handle, жесты, dB mapping или Undo. Presets — параметрический дизайн, а не произвольные SVG-скины. Native default сохраняет прежнюю отрисовку. Preview состояния не подключены к DAW. Save Design использует явный браузерный directory picker: выберите корень локального checkout. Сохранение блокируется, если канонический файл не совпадает с базой или последней сохранённой версией. Далее commit/PR по AGENTS.md. Для переноса между браузерами используй полный экспорт JSON. Прямой GitHub save, полноценный Bridge и миграция остальных ролей остаются следующими срезами.


### Варианты Track Header

Переключатель «Тип трека» открывает Audio, Instrument, Bus, Folder, Folder + Bus и FX в трёх профилях высоты. Число Gain в dB в предпросмотре является примером. Положение и видимость его слоя сохраняются в JSON. Вариант Folder показывает папку без связанного Bus: есть сворачивание и меню, канальные регуляторы показаны приглушёнными. У Bus и FX отсутствуют вход, Monitor, Record и Freeze. Folder + Bus объединяет меню и сворачивание папки с активными регуляторами Bus. Instrument добавляет кнопку открытия инструмента и MIDI-вход в Medium/Expanded, сохраняя Record, Monitor, Freeze и индикацию Frozen. Выбор инструмента в секции Mixer, Inserts и Sends не относятся к Track Header.

Экспорт сохраняет прежние `profiles` для совместимости и отдельные варианты в `trackTypes`. В существующих EXE эти варианты не подключены. Новый адаптер JUCE должен применить варианты по типу дорожки и показать фактическое значение Gain. Удаление прежних надписей AUDIO и INSTRUMENT относится к изменению нативного приложения.


### Group Track Header preview (browser only)

Switch **Один трек / Группа треков** above the canvas. The group uses the current editable six-type layout and registered SVGs. Select a folder or choose a parent in the add toolbar, add Audio/Instrument/Bus/Folder/Folder + Bus/FX, collapse/expand nested folders, remove fixture rows, or return to edit the selected type's current height profile. Global height (40–360 Arrangement px) and Ctrl+wheel switch responsive profiles at Strip height boundaries 84/124; the indent slider experiments with a reduced child panel width and right-anchored controls. The portable export preserves the group preview hierarchy, collapse state, selection, row height and indentation separately from native geometry. This is a browser design proposal, not native indentation or folder behavior parity; no application integration, C++ change, version bump or Windows build is required.

### Color editor (browser-only, #247)
Colors / Theme exposes a versioned snapshot of the native Slate and ConceptSkin roles and the 32 ObjectPalette colors. Theme colors are used by both previews; individual role/state overrides are keyed by track type/profile/role. Original multicolor SVGs remain unchanged unless an explicit monochrome tint is selected. Object palette order, names and HEX can be edited (8–32 slots); sample colors are not project RGB values. Color drafts are stored in browser localStorage. The main layout export includes them; standalone color import/export is also available. The first eight slots preview tags; all slots preview track/clip choices. The snapshot is source-derived, not an assertion of pixel-perfect native parity; record/monitor state styling and meter levels are illustrative. No native consumer, canonical asset change or release build in this stage. The native Save Design path still saves only geometry; browser color settings are not applied by JUCE. GitHub persistence of custom colors is not implemented.

#### Shared channel backgrounds (browser only)
Colors / Theme → Channel Backgrounds edits one shared background for Track Header and Mixer samples. Audio + Instrument use the existing theme.channel role. Folder + Folder Bus share optional channelBackgrounds.folder; FX Return uses fx; Bus uses bus. FX and Bus are independent categories. Send controls are out of scope. The native Strip::paint currently uses the same base channel color for all types, so unset roles inherit the existing channel value (including older v1 user drafts). Reset a role to inherit. Explicit overrides survive browser storage and color JSON import/export; project object RGB and geometry are untouched. Mixer swatches illustrate shared color only, not a complete Mixer adapter or native parity.


## Portable layout export

**Экспорт макета** downloads one `mr-design-lab-layout-v1.json`: the v1 Track Header geometry for all track types and height profiles (including resolved fader visuals), theme and object palette, per-role/state colors, Group Tracks preview settings, and SVG source for just the icons referenced by the design. Icons are embedded under their stable MR UDS IDs and rendered as images, not inserted as HTML. Missing SVGs abort export rather than silently dropping an icon.

**Импорт JSON** opens the complete document in Design Lab, restores the browser preview, and still accepts earlier geometry-only v1 files without resetting colors. The package is limited to 8 MiB. **Save Design** is unchanged and writes the native geometry file only. The portable package isn't a new JUCE layout loader or a replacement for the canonical asset catalog; the native v1 geometry is in the package's `layout` field.
