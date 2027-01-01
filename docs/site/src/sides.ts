// The site has two sides, the guide and the one for developers. A page's sidebar holds the groups of its own side.
import { defineRouteMiddleware } from '@astrojs/starlight/route-data';

type Entry = { type: string; href?: string; entries?: Entry[] };
const isDeveloper = (path: string) => path.startsWith('/developers/');
const first = (entry: Entry): string => entry.href ?? (entry.entries?.[0] ? first(entry.entries[0]) : '');

export const onRequest = defineRouteMiddleware((context) => {
  const route = context.locals.starlightRoute;
  const side = isDeveloper(context.url.pathname);
  route.sidebar = route.sidebar.filter((group) => isDeveloper(first(group as Entry)) === side);
  // The last page of one side does not lead into the other.
  for (const way of ['prev', 'next'] as const) {
    const link = route.pagination[way];
    if (link && isDeveloper(link.href) !== side) route.pagination[way] = undefined;
  }
});
