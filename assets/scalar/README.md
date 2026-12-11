# Scalar API Reference

The browser page behind the remote control's `/v1/docs`: the renderer Cog uses
for the same page, vendored rather than loaded from a CDN so that the player
serves a working page with no internet at all — which is the ordinary case for
something bound to loopback. It replaced Swagger UI when the API took Cog's
routes.

`MANIFEST` records the version, the licence and the hashes; see it before
changing anything here. `LICENSE` is Scalar's (MIT) and `THIRD_PARTY_NOTICES`
covers what its bundle carries.

## What this costs

It is 1.4 MB of minified JavaScript in the binary that nobody reviews, and a
standing obligation to update it when a CVE lands against it. That is a real
maintenance cost and it is named here rather than discovered later. The
mitigations are the ones available: an exact pinned version, hashes in
`MANIFEST`, and `tests/core/test_remote_assets.cpp` asserting the embedded
bytes still match, so a replacement is loud.

The bundle is self-contained — no chunks, web fonts, `eval` or workers. Its
source map is not included; the last line still names it, so a browser's
developer tools ask for it and get a 404.

What limits the damage if it were ever compromised is the page's own
constraints. `/v1/docs` is served with Cog's Content-Security-Policy:
`default-src 'none'` plus `'self'` for scripts and fetches, so the page can
reach nothing but this server. `api-docs.js` also turns off what would reach
Scalar's servers — telemetry, the AI agent, the MCP button — so nothing is
attempted and then blocked. There are no CORS headers anywhere, so no other
origin can reach the API.

## The page itself

`index.html` and `api-docs.js` are ours, after Cog's. A browser cannot attach
`Authorization: Bearer` to a top-level navigation, so the page, its two scripts
and the document it renders are served without a token. Everything the page can
actually *do* still needs one: it goes into Scalar's authentication panel.

**The configuration is a separate file because of the policy above.**
`script-src 'self'` blocks inline execution outright, so an inline `<script>`
here is not a matter of taste -- it is a page that loads and then does nothing
at all. That shipped once, with the page this one replaced. There is a test
that every `<script>` tag carries a `src`.

Its strings are English only. Nothing in this project translates HTML, and core
— where the server lives — has no catalogue and never will; the JSON keys and
error codes it serves are protocol rather than interface text. See
`uicore/locale/README.md` for what else is deliberately left untranslated.
