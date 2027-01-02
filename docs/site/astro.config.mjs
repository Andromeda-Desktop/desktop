import { defineConfig } from 'astro/config';
import starlight from '@astrojs/starlight';

const repo = 'https://github.com/Andromeda-Desktop/desktop';

export default defineConfig({
  site: 'https://docs.andromeda-desktop.org',
  trailingSlash: 'always',
  integrations: [
    starlight({
      title: 'Andromeda Desktop',
      description: 'How to install, use and build Andromeda Desktop.',
      favicon: '/favicon.png',
      editLink: { baseUrl: `${repo}/edit/main/docs/site/` },
      lastUpdated: true,
      credits: false,
      customCss: ['@fontsource-variable/inter', '@fontsource-variable/fira-code', './src/styles/site.css'],
      routeMiddleware: './src/sides.ts',
      components: Object.fromEntries(['ContentPanel', 'Footer', 'Head', 'Header', 'PageFrame', 'PageSidebar', 'PageTitle', 'Sidebar', 'ThemeProvider', 'TwoColumnContent'].map((name) => [name, `./src/layout/${name}.astro`])),
      expressiveCode: { defaultProps: { overridesByLang: { sh: { frame: 'none' } } }, themes: ['github-dark-default', 'github-light-default'], styleOverrides: { borderRadius: 'var(--r12)', borderColor: 'var(--stroke)', codeBackground: 'var(--code)', codeFontFamily: 'var(--sl-font-mono)', codeFontSize: '0.875rem', codeLineHeight: '1.65', codePaddingInline: '1rem', codePaddingBlock: '0.875rem', frames: { frameBoxShadowCssValue: 'none', editorBackground: 'var(--code)', terminalBackground: 'var(--code)', terminalTitlebarBackground: 'var(--code)', editorTabBarBackground: 'var(--code)', editorActiveTabBackground: 'var(--code)' } } },
      // Two sides. src/sides.ts shows a page only the groups of its own side.
      sidebar: [
        { label: 'Start', items: [{ label: 'Welcome', link: '/' }, 'install', 'first-steps', 'keys'] },
        { label: 'Every day', items: ['search', 'make-it-yours', 'phone'] },
        { label: 'Apps', items: ['apps/files', 'apps/photos', 'apps/player', 'apps/viewer', 'apps/notes', 'apps/time', 'apps/terminal'] },
        { label: 'Help', items: ['problems', 'questions'] },
        { label: 'Start', items: [{ label: 'Welcome', link: '/developers/' }, 'developers/build', 'developers/first-change', 'developers/parts'] },
        { label: 'Make', items: ['developers/app', 'developers/plugins'] },
        { label: 'Take part', items: ['developers/test', 'developers/contribute'] },
      ],
    }),
  ],
});
