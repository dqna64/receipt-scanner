import { api } from '../api';
import { formatMoney, h, messageOf } from '../dom';
import { statusOf } from '../status';
import type { Receipt } from '../types';

// The review queue (spec Review): receipts that need review or whose scan failed, oldest first,
// each opening its review screen. Shows every queued receipt up to the server's page cap of 200.
export function queueView(container: HTMLElement): void {
  const list = h('ul', { class: 'receipts' }, h('li', { class: 'muted' }, 'Loading…'));
  const error = h('p', { class: 'error', role: 'alert' });
  const heading = h('h1', {}, 'Review');
  container.replaceChildren(h('section', { class: 'stack' }, heading, error, list));

  api<Receipt[]>('/receipts', { query: { state: 'review_queue', limit: 200 } }).then((receipts) => {
    heading.textContent = receipts.length ? `Review (${receipts.length})` : 'Review';
    list.replaceChildren(...receipts.map((receipt) =>
      h('li', { class: 'receipt' },
        h('a', { class: 'line title', href: `#/receipts/${receipt.id}` },
          h('strong', {}, receipt.merchant || receipt.store_name_raw || 'Unknown'),
          h('span', { class: 'amount' }, formatMoney(receipt.total_cents, receipt.currency))),
        h('div', { class: 'line muted small' },
          h('span', {}, [receipt.purchase_date, receipt.kind !== 'purchase' && receipt.kind].filter(Boolean).join(' · ')),
          h('span', { class: `badge ${statusOf(receipt).tone}` }, statusOf(receipt).label)))));
    if (!receipts.length) list.replaceChildren(h('li', { class: 'muted' }, 'All caught up. Nothing needs review.'));
  }).catch((e) => (error.textContent = messageOf(e)));
}

// The number of receipts waiting for review, for the nav badge: "200+" past one page.
export async function pendingCount(): Promise<string> {
  const pending = await api<Receipt[]>('/receipts', { query: { state: 'review_queue', limit: 200 } });
  return pending.length >= 200 ? '200+' : pending.length ? String(pending.length) : '';
}

// The oldest receipt still waiting for review, or null when the queue is empty.
export async function nextPending(): Promise<Receipt | null> {
  const [next] = await api<Receipt[]>('/receipts', { query: { state: 'review_queue', limit: 1 } });
  return next ?? null;
}
