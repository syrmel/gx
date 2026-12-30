# G for VS Code

Highlighting for `.gx` files (C blocks are highlighted as C), and through
the G language server (`tools/gx lsp`): errors as you type, formatting
(Format Document, or `editor.formatOnSave`), hover types and signatures, go
to definition (into imported modules too), the outline and completion.
Names that can be written through are underlined: `mut` ones, and a
second name of something writable (`ys := xs` of a `mut xs`), wherever
they are used; hover says `(writable)` or `(read-only)` for the others, and
`scratch` for a parameter of a copied type (its own copy, not underlined).
To style them otherwise, a rule for `*.mutable` in
`editor.semanticTokenColorCustomizations`; to turn it off,
`"*.mutable": {"underline": false}` there.

Pure functions (no I/O, C, waits or writes a caller sees; what `gxc -e`
reports) have their names, at the declaration and each call, in teal. Change
the colour with a `function.pure` rule in the same setting.

## Install

You need Node.js (for npm) once, to package the extension:

    cd editors/vscode
    npm install
    npx @vscode/vsce package          # writes gx-0.1.0.vsix

Then in VS Code: Extensions → `...` → Install from VSIX, and pick the file.
(Or `code --install-extension gx-0.1.0.vsix`.)

The server needs a built gxc: run `make` in the G checkout first.

## Settings

- `gx.serverPath`: the gx to run as `gx lsp`. Default: `tools/gx lsp` of the
  first workspace folder that has one (open the G checkout, or a
  project inside it), else `gx lsp` on your PATH.
- `gx.compilerPath`: the gxc the server runs. Default: `gxc` next to
  the server's `tools/` directory, else on PATH.

G source is indented with tabs; the extension sets that for `.gx` files.

## Status

The language server's features are tested in `make test` (`tests/lsp.sh`
speaks LSP to it). This extension's client and grammar are not tested
automatically; if something is off, run VS Code's "Developer: Inspect
Editor Tokens and Scopes", or start the server by hand: `tools/gx lsp -v`
logs every message on stderr. To capture a session from VS Code, set
`gx.serverPath` to a script that runs `exec tools/gx lsp -v 2>/tmp/gx-lsp.log`
(VS Code passes it the argument `lsp`, which the script ignores).
