import { api, events } from './api';
import { historyView } from './views/history';
import { filtersFrom } from './views/history-filters';
import { insightsView } from './views/insights';
import { loginView } from './views/login';
import { nextPending, pendingCount, queueView } from './views/queue';
import { quickAddView } from './views/quick-add';
import { recurringView } from './views/recurring';
import { reviewView } from './views/review';
import { settingsView } from './views/settings';
import { uploadView } from './views/upload';

// Hash router: #/upload, #/add, #/history[?<filters>], #/review, #/receipts/:id[?suggest=:id], #/recurring[?from=:id], #/insights[?<choices>], #/settings, #/login. Each view
// renders into #app and may return a cleanup function (views that poll stop).
type Cleanup = () => void;

function byId<T extends HTMLElement>(id: string): T {
  const el = document.getElementById(id);
  if (!el) throw new Error(`#${id} is missing from index.html`);
  return el as T;
}

const app = byId('app');
const topbar = byId('topbar');
const reviewBadge = byId('review-count');
let cleanup: Cleanup | null = null;
let justUploaded: number[] = [];

type View = () => Cleanup | void;
const upload: View = () => uploadView(app, { onUploaded: (ids) => { justUploaded = ids; go('/history'); } });
// A Map rather than an object, so that a hash like #constructor or #__proto__ can't match an
// Object.prototype member.
const routes = new Map<string, View>([
  ['/login', () => loginView(app, { onDone: () => go('/upload') })],
  ['/upload', upload],
  ['/add', () => quickAddView(app)],
  ['/review', () => queueView(app)],
  ['/settings', () => settingsView(app)],
]);

// After "mark reviewed": straight on to the oldest receipt still waiting, or back to the queue.
async function reviewNext(): Promise<void> {
  const next = await nextPending().catch(() => null);
  go(next ? `/receipts/${next.id}` : '/review');
}

function receiptRoute(path: string): (() => Cleanup) | null {
  const match = /^\/receipts\/(\d+)(?:\?suggest=(\d+))?$/.exec(path);
  if (!match) return null;
  const id = Number(match[1]);
  const suggest = match[2] === undefined ? undefined : Number(match[2]);
  return () => reviewView(app, {
    id, suggest, onReviewed: reviewNext, onDeleted: () => go('/review'), onMerged: (left) => go(`/receipts/${left}`),
  });
}

// ?from=:id starts a new recurring transaction from that receipt.
function recurringRoute(path: string): View | null {
  const match = /^\/recurring(?:\?from=(\d+))?$/.exec(path);
  if (!match) return null;
  return () => recurringView(app, match[1] === undefined ? {} : { from: Number(match[1]) });
}

// The filters are in the address, so that Back from a receipt returns to the same list.
function historyRoute(path: string): View | null {
  const match = /^\/history(?:\?(.*))?$/.exec(path);
  if (!match) return null;
  return () => {
    const highlight = justUploaded;
    justUploaded = [];
    return historyView(app, { highlight, filters: filtersFrom(match[1] ?? '') });
  };
}

function insightsRoute(path: string): View | null {
  const match = /^\/insights(?:\?(.*))?$/.exec(path);
  return match && (() => insightsView(app, match[1] ?? ''));
}

function go(path: string): void {
  if (location.hash === `#${path}`) route();
  else location.hash = path;
}

function route(): void {
  cleanup?.();
  const path = location.hash.slice(1) || '/upload';
  const view = receiptRoute(path) ?? recurringRoute(path) ?? historyRoute(path) ?? insightsRoute(path) ?? routes.get(path) ?? upload;
  topbar.hidden = path === '/login';
  app.classList.toggle('wide', path.startsWith('/receipts/'));
  for (const link of topbar.querySelectorAll('a')) {
    link.classList.toggle('active', link.getAttribute('href') === `#${path.split('?')[0]}`);
  }
  cleanup = view() || null;
  if (path !== '/login') {
    pendingCount().then((count) => (reviewBadge.textContent = count)).catch(() => {});
  }
}

events.addEventListener('unauthorized', () => {
  if (location.hash !== '#/login') go('/login');
});

byId('logout').addEventListener('click', async () => {
  await api('/auth/logout', { method: 'POST' }).catch(() => {});
  go('/login');
});

window.addEventListener('hashchange', route);
route();
