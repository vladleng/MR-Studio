---
name: mr-unified-gui
description: "Use when adding any MR-owned GUI control or menu, or designing, improving, redesigning or checking MR Studio, MR Live and MR-owned native plugin GUIs: JUCE screens, layout, controls, themes, icons/SVG, usability and visual validation. Not for DSP-only tasks."
---

# MR Unified GUI — flexible design, safe implementation

## Scope and design freedom

The current user request and, when available, the linked GitHub Issue define **what may change**. Do not treat historical approvals, screenshots, UI tokens, exact dimensions or the current `ui::Theme` as permanent design restrictions. They describe the existing implementation or a useful reference, **not a prohibition on explicitly requested changes**.

Choose the approach from the intent of the request (no special mode command required):

- **Fix** — correct the stated defect; otherwise preserve the current visual design.
- **Improve** — change the affected layout, hierarchy, sizing, controls or presentation as needed to solve the UX problem; do not limit the result to cosmetic tweaks.
- **Redesign** — allow substantial changes to the requested screen/component, including layout, geometry, visual language and relevant shared tokens. Retain only the functional contracts and the boundaries of the requested scope. Do not silently redesign unrelated screens.

If the user asks for a visible redesign, the implementation must produce a **meaningful visible difference**, not merely new color constants or a refactor of unused UI code. A previously accepted design remains the default only until the user requests a change. MR UDS is the shared component library; for migrated roles, the accepted versioned MR Design Lab contract is the authoritative visual definition, not an immutable palette or prohibition on requested redesign. For broad cross-product changes, establish the intended scope before changing shared assets/tokens.

## MR Design Lab — component-first development and staged migration

Apply this workflow whenever adding a functional GUI element, including a single button, menu item, selector, fader, knob, meter, dialog or progress bar.

1. Locate the active native control and its containing block; check `tools/design-lab/components.json`, the current canonical layout and actual native/browser adapters. Distinguish unmigrated, partially migrated and fully design-managed roles by implemented support, not by a proposed status or an Issue.
2. **Reuse first.** Find a compatible existing MR UDS component/variant by semantic type, orientation, state and interaction requirements. Use it as the initial appearance. If none fits, derive a registered variant; create a new reusable component only when necessary. Register new assets/variants with stable IDs in the existing MR UDS catalog; no duplicate library, decorative lookalike or embedded one-off SVG as a substitute for an available compatible component.
3. **Separate function from design.** C++ owns callbacks, host bindings, ranges, value mapping, gestures, conditional visibility/enabled state, focus, accessibility and safe behavior. The versioned design contract owns editable visual properties (bounds/responsive rules, compatible component ID, supported parts, typography, tokens and visual state mappings). Replacing a visual component or part must never replace its semantic role or functional binding. Runtime renders real values and states; editor fixtures must be clearly identified as previews.
4. **Register and connect in the same change.** In a migrated block, each new functional role must have a stable semantic ID, compatible default component, applicable states and supported editable properties, a native adapter and an editor representation. The user must be able to select it in MR Design Lab and replace its supported visual component or customize its supported parts without editing C++. Do not add a C++-only control to an already migrated block or leave an HTML-only mock in place of a native adapter. Use the same versioned definition on both sides; keep only necessary algorithmic responsive logic and validated legacy/last-known-good fallback in native code.
5. **Preserve user design.** Extend the current accepted contract additively, retaining existing component choices, overrides and geometry wherever possible. Do not regenerate or reset accepted layouts/tokens/skins when adding a role. A functional addition is not authorization to redesign neighboring controls. Scope shared-component edits separately from instance overrides; inspect consumers before changing a shared definition.
6. **Save and release.** The versioned assets in `assets/ui/mr-uds/` are the release source, not localStorage, screenshots or an uncommitted preview. Use the existing supported Save Design/export/import path; validate, review and integrate accepted changes through AGENTS.md. Ensure packaged resources and browser publication consume the same accepted design revision. Do not claim automatic Git persistence or live preview until the actual transport exists; never bypass user acceptance or Git permissions.
7. For legacy or partially migrated blocks, reuse compatible MR UDS components and preserve the working native implementation for unmigrated roles. Migrate only the scope authorized in the current Issue (#247); do not introduce a second permanent visual source for migrated roles. Record remaining unsupported properties/roles rather than marking the entire block migrated prematurely.

### Role and design consistency checks

For changed design-managed roles, verify native-to-editor coverage, unique role IDs, compatible registered component/part references, supported state mapping, JSON validation and round-trip retention of existing user overrides. Check actual native consumption, not just asset presence. Where an applicable parity/regression gate exists, it must pass; add a targeted regression when extending the contract. Preserve bindings, hit targets, keyboard/focus and Undo/Redo as applicable. Reject invalid or missing resources safely and keep the last-known-good design. Scale checks to risk; do not trigger heavy full builds just for instructions or unrelated GUI edits. If a necessary adapter or automated check is absent, report the gap and do not claim parity or release readiness.

## Read only what the task requires

1. Follow the global and project `AGENTS.md`, the linked GitHub Issue if there is one, and the current local checkout. Before editing, check current branch, HEAD and working diff.
2. Locate the **active** JUCE component, layout code, LookAndFeel/theme and affected binding; verify that the edited component is used by the actual target. Do not mistake a design document, old issue, Gallery concept or unused control for the running UI.
3. Read **only relevant sections** of `docs/MR_UNIFIED_DESIGN_SYSTEM.md` when shared visual roles or assets matter. It is a reference for design choices, not a mandatory full-document read or a fixed target during redesign.
4. Use `mr-studio-ui-design-system` only when its detailed JUCE implementation guidance is necessary (geometry, focus, DPI, window behavior). Use `mr-studio-build-test` only for applicable build/test procedures. Do not automatically chain other Skills.
5. Open product-specific docs only for the component or behavior being changed: e.g. `docs/MR_RIG_GUI.md`, `docs/MR_REVERB.md`, `docs/MR_FADER_SYSTEM.md`, `docs/MR_SVG_RUNTIME.md`, or MR UI Kit documents for actual shared catalog/LookAndFeel/Gallery work. Do not open these by default.

## Functional constraints — always preserve unless explicitly in scope

- Keep real audio/MIDI/parameter bindings, units, range/default values, automation, gestures, Undo/Redo, persistence, routing, transport and existing project compatibility intact. A visual change must not silently change DSP, graph, PDC or audio-thread behavior.
- Respect JUCE component/editor lifetime, threading, focus, keyboard operation, pointer hit areas and accessibility. Do not perform UI work in the audio callback. Verify changes to window ownership, resizing and editor reopening when affected.
- Preserve meaningful state feedback (normal, hover, pressed, selected, disabled, focus, error, recording/cue as relevant); do not rely solely on color. Provide legibility and adequate hit targets. Live-performance controls deserve particular attention to clarity and accidental activation.
- Prefer existing shared components and a consistent design source **when they fit the new design**. It is permitted to modify/refactor them within the agreed scope; do not create a competing global Theme, duplicated host binding or parallel UI framework just to realize a new look.
- UI must represent genuine functionality and live data; no fake working meters, controls or plugin capabilities. Do not restyle vendor-owned VST3 editors. Respect third-party rights for artwork/branding.

## MR Popup and Studio dialog contract (#481)

For new or modified MR Studio-owned UI, reuse the active helpers and tokens in `apps/studio-juce/src/Controls.h`, rather than introducing a second palette or LookAndFeel. These are Studio defaults, not automatic changes to standalone MR Live or vendor/plugin/OS windows. A later explicit redesign request may revise the defaults centrally.

- A control-triggered popup opens from the actual control bounds (including keyboard activation). A contextual popup opens at the screen coordinate captured from the initiating event; drag-and-drop uses the actual release position. Use `studioPopupOptions` and retain JUCE submenu/monitor placement. For deferred work, capture the initiating coordinate before the async operation; never use the entire desktop as a substitute anchor. Check screen edges, mixed DPI and focus restoration. Independent document/dialog windows may be centred or remember their positions according to their purpose.
- Keep menu density, typography, radius and opacity governed by the existing Theme; default Studio rows are 28 logical units, the accepted menu font is Segoe UI 11 pt. Preserve readable hit targets, meaningful custom rows and keyboard behavior.
- For compact dialogs, use `studioDialogBackground`, `studioDialogSection`, `configureStudioDialogLabel` (body 11 pt, secondary 10 pt, heading 14 pt) and opt in with `configureStudioDialogPanel`, `configureStudioDialogPrimary` and `drawStudioDialogSection` for consistent controls, primary actions and grouped surfaces. Avoid unnecessary gaps; size by content, do not reserve empty diagnostic space when folded, and verify text, focus, scrollable content, diagnostic details and minimum layout. Check actual opened-window geometry and a real UI snapshot rather than only resizing a test component. Retain the native title bar/ownership where applicable.
- For operation progress, use `configureStudioProgressBar` / shared Studio progress colours (Slate blue fill, dark track); do not recolour audio meters or semantic error/warning indicators. Preserve true progress, cancellation, elapsed time/chunks and worker lifetime. Use a scoped Theme for detached alerts/progress windows; never change the global JUCE default merely to style a dialog.
- Audit active call sites before declaring migration complete; static diff or GUI compile alone is not proof of actual positioning/appearance. Keep the remaining inventory and exceptions in the related PR, and verify on Windows with the candidate.

## SVG and shared assets — when relevant

- The local MR UDS asset root is `assets/ui/mr-uds/`; inspect `manifest.json` and existing `svg/`, `tokens/` and `previews/` **only if assets are involved**. Keep repository-relative paths and manifest references consistent; do not flatten the SVG tree or move the transport icon library without a separate task.
- Reuse compatible existing assets first, following the component-first workflow above; create or revise assets only where the requested design needs them. Icons should remain legible, scalable and original; SVGs need a valid `viewBox`, transparent background when appropriate, no embedded scripts/remote resources, and provenance/license notes. Exact sizes, line weights and frame treatment depend on the requested design, not a universal fixed prescription.
- Inspect generator output paths and overwritten files before running `build_kit.py` or concept-pack scripts. Do not regenerate the entire kit for one icon.
- Fader families (`MR Micro`, `MR Slide`, `MR Precision`) and `docs/MR_FADER_SYSTEM.md` are prior design references, **not immutable geometry**. When changing a fader, preserve gain/automation bindings, gestures, scale and meter semantics; use vector/Gallery previews if genuinely useful and available, not as an automatic gate for every adjustment.

## Execution and proportionate verification

1. **Identify intent and scope.** For an improvement/redesign, state briefly what should look or work differently. Inspect the current UI and relevant code before implementing; use a screenshot/reference when available, without making its absence a blocker for code work.
2. **Implement in the running path.** Confirm that the changed component and theme are actually instantiated and no other LookAndFeel, resource or cached/old executable overrides the change. Keep edits restricted to the agreed screen and any necessary shared dependencies.
3. **Check according to risk:**
   - **Cosmetic only** (color, tint, stroke/background with no geometry, hit-area, layout, bindings, behavior or build-system change): inspect diff and asset/source correctness. No mandatory build, screenshots, GUI smoke or DPI matrix. Build only when an updated executable is requested or technically needed.
   - **Layout or interaction**: build/test the affected local target and changed behavior; check meaningful states, keyboard/pointer/focus, sizing and relevant DPI cases, using available tools. Avoid automatic full CTest, cross-product rebuilds or packaging.
   - **Substantial redesign**: where GUI execution or screenshots are available, compare **before and after on the same target/build/scale** and assess whether the requested change is actually visible and usable. Run only the relevant functional regressions. Do not require a full DPI matrix, vector mockup or Gallery preview unless justified by scope or explicitly requested.
4. **Report accurately.** Distinguish code changed, build/test PASS, appearance visually verified, and user acceptance. If the actual GUI cannot be run or inspected, mark visual verification **NOT TESTED** and give concise manual acceptance steps; never claim that a code diff proves the new interface looks correct. Record significant results and blockers in the linked GitHub Issue when authorized.

Do not initiate unrelated redesigns, new tasks, Git push/merge or releases from this Skill. Follow project `AGENTS.md` for authorization and acceptance.
