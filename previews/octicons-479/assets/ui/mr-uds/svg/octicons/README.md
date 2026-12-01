# Primer Octicons — MR UDS

Upstream: https://github.com/primer/octicons/tree/35b70b19ae02abf88ae6d91af1e523ac44b9d9eb
Pinned commit: `35b70b19ae02abf88ae6d91af1e523ac44b9d9eb`. Original, unmodified SVGs, MIT license (see LICENSE). The lock lists 733 eligible 16/24 px files. Excluded are GitHub, Copilot, Codespaces, Dependabot, Hubot, Gist, VS Code, Markdown, MCP, Node, Ruby and Android marks, Octocat (squirrel), and variants containing the Copilot agent mark. The 38 excluded upstream icon files are identifiable by these names; test fixtures are outside the icons directory.

To finish the import from the repository root:
`python assets/ui/mr-uds/import_octicons.py --import-all`
Alternatively pass `--archive path/to/pinned-upstream.zip`.
Validation: `python assets/ui/mr-uds/import_octicons.py --require-complete`.
The importer checks upstream Git blob hashes, SVG XML safety, dimensions, manifest IDs and license. It preserves all non-Octicons entries.

Manifest IDs: `icons/octicons/<name>-<size>`. Browse in `tools/design-lab/icons.html` over HTTP; copy repo-relative paths. No automatic native runtime replacement or Track Header layout export: existing native resolver is left unchanged. Preserve license in distributions using these assets. Refs #479.
