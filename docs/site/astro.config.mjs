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
      logo: { src: './src/assets/andromeda.png', alt: '' },
      favicon: '/favicon.png',
      social: [{ icon: 'github', label: 'GitHub', href: repo }],
      editLink: { baseUrl: `${repo}/edit/main/docs/site/` },
      lastUpdated: true,
      credits: false,
      customCss: ['@fontsource-variable/inter', '@fontsource-variable/fira-code', './src/styles/site.css'],
      routeMiddleware: './src/sides.ts',
      components: { SiteTitle: './src/components/SiteTitle.astro', Footer: './src/components/Footer.astro' },
      expressiveCode: { themes: ['github-dark-default', 'github-light-default'], styleOverrides: { borderRadius: '12px', frames: { shadowColor: 'transparent' } } },
      // Two sides. src/sides.ts shows a page only the groups of its own side.
      sidebar: [
        { label: 'Start', items: [{ label: 'Welcome', link: '/' }, 'install', 'first-steps', 'keys'] },
        { label: 'Every day', items: ['search', 'make-it-yours', 'phone'] },
        { label: 'Apps', items: ['apps/files', 'apps/photos', 'apps/player', 'apps/viewer', 'apps/notes', 'apps/time', 'apps/terminal'] },
        { label: 'Help', items: ['problems', 'questions'] },
        { label: 'Start', items: [{ label: 'Welcome', link: '/developers/' }, 'developers/first-change', 'developers/parts'] },
        { label: 'Take part', items: ['developers/contribute', 'developers/plugins'] },
      ],
    }),
  ],
});
