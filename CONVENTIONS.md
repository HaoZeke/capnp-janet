# Conventions

Public headers live in `include/capnp-janet/` and use the `capnp_` prefix.
`docs/orgmode/contributing.org` is the contributor guide. It covers layout and the
continuous-integration commands. It covers fixture regeneration and the version bump.

`VERSION.txt` is the version. `cog bump --auto` on `main` updates that
file and `towncrier.toml`. It also updates `docs/source/conf.py` and the status lines in
`README.md` and `docs/orgmode/index.org`, then runs `towncrier build`.
The tag `v<version>` runs `.github/workflows/release.yml`.

Changelog fragments live in `docs/newsfragments/`. Name them
`<issue>.<type>.md` or `+slug.<type>.md`. A documentation-only change
uses type `dev`. `docs/newsfragments/README.md` lists the types.
