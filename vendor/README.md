# Vendored third-party sources

Third-party files that DriveLink pins and ships directly live under
`vendor/<name>/`, copied **unmodified** from upstream (D-50).

## Rules

- **Untouched upstream files only.** Never patch or reformat files inside
  `vendor/<name>/`. `.gitattributes` sets `* -text` so Git preserves exact
  line endings across Windows and Linux.
- **No `aux` path component.** Windows reserves `aux` (with or without an
  extension).
- **Recorded in `vendor/MANIFEST`.** Every entry pins its upstream repository,
  `ref`, 40-hex `commit` SHA, `license`, `license_file`, `raw_url_template`,
  and each file's `src`, `dst`, and `sha256`.
- **Notices.** Any vendored source compiled into or shipped with a firmware or
  host binary must also appear in that deliverable's `notices/notices.json`
  (and regenerated `THIRD_PARTY_NOTICES.txt`).

## Commands

```bash
python tools/vendor.py --check                   # offline SHA-256 + manifest check (runs in `gen`)
python tools/vendor.py fetch <name>              # download pinned files and verify SHA-256
python tools/vendor.py verify-upstream <name>    # re-fetch upstream and verify byte-for-byte
```
