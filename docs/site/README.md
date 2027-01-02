# The guide

The documentation site of Andromeda Desktop, for users and for developers. It is built with [Starlight](https://starlight.astro.build).

```sh
cd docs/site
npm ci
npm run dev
```

Needs Node 22.23 or newer.

- Pages are in `src/content/docs/`. A new page also needs a line in `sidebar` in `astro.config.mjs`.
- Shortcuts, supported systems and lines of code are read from the repository (`src/facts.mjs`). When one changes, the build stops and names the page to correct.
- Colors and corners come from `andromeda-ui/protocols/design-tokens.toml`.
- Do every step on the current release before you write it down, and take pictures of the real desktop. They are in `src/assets/shots/`.
