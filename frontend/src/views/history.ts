import { api } from '../api';
import { formatMoney, h, messageOf } from '../dom';
import { isBusy, statusOf, TRACE } from '../status';
import type { LinkedReceipt, Receipt, ReceiptMatch } from '../types';
import { historyFilters, type Filters } from './history-filters';
import { uploadAsOne } from '../upload-flow';

const PAGE = 50;
const POLL_MS = 2500;

// The transactions that match the search and filters, last added first, with the live status trace. Polls while any shown receipt is
// still uploaded/scanning, and once a scan lands says whether it may be a duplicate. `highlight`
// holds ids just uploaded. Returns a cleanup function that
// stops polling when the view is left.
export function historyView(container: HTMLElement,
  { highlight = [], filters = {} }: { highlight?: number[]; filters?: Filters } = {}): () => void {
  let loads = 0; // numbers the requests, so that a slow answer can't replace a later one
  let receipts: Receipt[] = [];
  let exhausted = false;
  const matched = new Set<number>(); // receipts whose scan landed here and that match another one
  let timer: ReturnType<typeof setTimeout> | undefined;
  let stopped = false;
  const list = h('ul', { class: 'receipts' });
  const more = h('button', { onclick: () => load(receipts.length) }, 'Load more');
  const error = h('p', { class: 'error', role: 'alert' });

  async function load(offset: number): Promise<void> {
    const request = ++loads;
    try {
      const page = await api<Receipt[]>(filters.q ? '/search' : '/receipts', { query: { ...filters, limit: PAGE, offset } });
      if (request !== loads || stopped) return;
      receipts = offset === 0 ? page : receipts.concat(page);
      exhausted = page.length < PAGE;
      error.textContent = '';
      render();
    } catch (e) {
      if (request !== loads) return;
      error.textContent = messageOf(e);
    }
    schedule();
  }

  function applyFilters(next: Filters): void {
    filters = next;
    const query = new URLSearchParams(next).toString();
    history.replaceState(history.state, '', `#/history${query ? `?${query}` : ''}`); // no hashchange, so the view stays
    void load(0);
  }

  // Re-fetches only the busy rows, so polling costs one small request per scanning receipt.
  async function refreshBusy(): Promise<void> {
    const busy = receipts.filter(isBusy);
    const fresh = await Promise.all(busy.map((r) => api<Receipt>(`/receipts/${r.id}`).catch(() => r)));
    const byId = new Map(fresh.map((r) => [r.id, r]));
    receipts = receipts.map((r) => byId.get(r.id) ?? r);
    render();
    schedule();
    await Promise.all(fresh.filter((r) => !isBusy(r) && r.needs_review).map(checkMatches));
  }

  // A failed check shows nothing here: the review screen checks again and reports the error.
  async function checkMatches(receipt: Receipt): Promise<void> {
    const matches = await api<ReceiptMatch[]>(`/receipts/${receipt.id}/matches`).catch(() => []);
    if (!matches.length || stopped) return;
    matched.add(receipt.id);
    render();
  }

  function schedule(): void {
    clearTimeout(timer);
    if (!stopped && receipts.some(isBusy)) {
      timer = setTimeout(refreshBusy, POLL_MS);
    }
  }

  async function addPhotos(receipt: Receipt, input: HTMLInputElement, note: HTMLElement): Promise<void> {
    const files = [...(input.files ?? [])];
    input.value = '';
    if (!files.length) return;
    try {
      await uploadAsOne(files, { receiptId: receipt.id, onProgress: (t) => (note.textContent = t) });
      note.textContent = '';
      await load(0);
    } catch (e) {
      note.textContent = messageOf(e);
    }
  }

  async function retry(receipt: Receipt): Promise<void> {
    try {
      const updated = await api<Receipt>(`/receipts/${receipt.id}/retry-scan`, { method: 'POST' });
      receipts = receipts.map((r) => (r.id === updated.id ? updated : r));
      render();
      schedule();
    } catch (e) {
      error.textContent = messageOf(e);
    }
  }

  // "For: Pho 75 · 2026-07-24 · A$57.90" on a repayment, and "Reimbursement: Alex ..." on the dinner.
  function linkedLine(other: LinkedReceipt): HTMLElement {
    const relation = other.is_target ? 'For' : other.kind.charAt(0).toUpperCase() + other.kind.slice(1);
    return h('li', {}, `${relation}: `,
      h('a', { href: `#/receipts/${other.id}` }, other.merchant || 'Unknown'),
      ['', other.purchase_date ?? 'no date', formatMoney(other.total_cents, other.currency)].join(' · '));
  }

  function row(receipt: Receipt): HTMLLIElement {
    const status = statusOf(receipt);
    const note = h('span', { class: 'muted small', role: 'status' });
    const picker = h('input', { type: 'file', accept: 'image/*,.heic,.heif', multiple: true, hidden: true });
    picker.addEventListener('change', () => addPhotos(receipt, picker, note));
    const title = receipt.merchant || receipt.store_name_raw || (isBusy(receipt) ? 'Reading receipt…' : 'Unknown');
    return h('li', { class: `receipt ${highlight.includes(receipt.id) ? 'new' : ''}` },
      h('div', { class: 'line' },
        h('a', { class: 'title', href: `#/receipts/${receipt.id}` }, h('strong', {}, title)),
        h('span', { class: 'amount' }, receipt.total_cents || !isBusy(receipt)
          ? formatMoney(receipt.total_cents, receipt.currency) : '')),
      h('div', { class: 'line muted small' },
        h('span', {}, [receipt.purchase_date, receipt.kind !== 'purchase' && receipt.kind].filter(Boolean).join(' · ')),
        h('span', { class: `badge ${status.tone}` }, status.label)),
      receipt.linked_receipts.length > 0 &&
        h('ul', { class: 'linked muted small' }, receipt.linked_receipts.map(linkedLine)),
      status.step >= 0 && h('ol', { class: 'trace' },
        TRACE.map((label, i) => h('li', { class: i < status.step ? 'done' : i === status.step ? 'now' : '' }, label))),
      matched.has(receipt.id) && receipt.needs_review &&
        h('a', { class: 'warn small', href: `#/receipts/${receipt.id}` }, '⚠ Possible match found'),
      h('div', { class: 'line' },
        note,
        h('span', {},
          receipt.scan_state === 'scan_failed' && h('button', { class: 'link', onclick: () => retry(receipt) }, 'Retry scan'),
          h('button', { class: 'link', onclick: () => picker.click() }, 'Add photo'),
          picker)));
  }

  function render(): void {
    list.replaceChildren(...receipts.map(row));
    more.hidden = exhausted;
    if (!receipts.length) list.replaceChildren(h('li', { class: 'muted' },
      Object.keys(filters).length ? 'Nothing matches.' : 'Nothing yet. Upload a receipt to start.'));
  }

  container.replaceChildren(h('section', { class: 'stack' }, h('h1', {}, 'History'),
    historyFilters(filters, applyFilters), error, list, more));
  void load(0);
  return () => {
    stopped = true;
    clearTimeout(timer);
  };
}
