import { api } from '../api';
import { formatMoney, h, messageOf } from '../dom';
import type { Item, LinkedItem, Receipt } from '../types';

const PAGE = 100;

export function describeTarget(target: LinkedItem): string {
  const from = [target.merchant, target.purchase_date].filter(Boolean).join(', ');
  return `${target.name || 'Unnamed'} (${from || 'another receipt'})`;
}

const nameOf = (receipt: Receipt): string => receipt.merchant || receipt.store_name_raw || 'Unknown';

// Picks items on the user's other reviewed receipts (spec Item attribution), e.g. the dish a
// friend paid back. Receipts list by date, newest first, except that those from `merchant` lead, since a
// refund usually comes from the shop that sold the item. Only receipts in `currency` are listed, since
// the server refuses a link between two currencies. chosen() returns the current picks.
export function otherReceiptsPicker(
  { receiptId, merchant, currency, initial }:
    { receiptId: number; merchant: string; currency: string; initial: LinkedItem[] },
): { element: HTMLElement; chosen: () => LinkedItem[] } {
  const picked = new Map(initial.map((target) => [target.id, target]));
  const boxes = new Map<number, HTMLInputElement>();
  const entries: { receipt: Receipt; el: HTMLElement }[] = [];
  let offset = 0;
  const pickedList = h('ul', { class: 'picked' });
  const list = h('div', { class: 'pick-list' });
  const error = h('p', { class: 'error', role: 'alert' });
  const empty = h('p', { class: 'muted small' }, 'No receipt matches.');
  const more = h('button', { type: 'button', class: 'link', onclick: () => void load() }, 'Load older receipts');
  const filter = h('input', { type: 'search', placeholder: 'Filter by merchant, date or total',
                              'aria-label': 'Filter receipts' });
  filter.addEventListener('input', applyFilter);

  function renderPicked(): void {
    pickedList.replaceChildren(...[...picked.values()].map((target) => h('li', { class: 'line small' },
      `${describeTarget(target)}, ${formatMoney(target.amount_cents, target.currency)}`,
      h('button', { type: 'button', class: 'link danger', 'aria-label': `Remove ${target.name || 'item'}`,
                    onclick: () => { set(target, false); } }, 'Remove'))));
  }

  function set(target: LinkedItem, on: boolean): void {
    if (on) picked.set(target.id, target);
    else picked.delete(target.id);
    const box = boxes.get(target.id);
    if (box) box.checked = on;
    renderPicked();
  }

  function applyFilter(): void {
    const words = filter.value.toLowerCase().split(/\s+/).filter(Boolean);
    let shown = 0;
    for (const { receipt, el } of entries) {
      const text = [receipt.merchant, receipt.store_name_raw, receipt.purchase_date,
                    formatMoney(receipt.total_cents, receipt.currency)].join(' ').toLowerCase();
      el.hidden = !words.every((word) => text.includes(word));
      if (!el.hidden) shown++;
    }
    empty.hidden = shown > 0;
  }

  // The items load when the receipt is opened. A target needs a positive amount and no targets of
  // its own; the server checks both again.
  function entry(receipt: Receipt): HTMLElement {
    const items = h('div', { class: 'stack' });
    const el = h('details', {},
      h('summary', {}, [nameOf(receipt), receipt.purchase_date, formatMoney(receipt.total_cents, receipt.currency),
                        receipt.kind !== 'purchase' && receipt.kind].filter(Boolean).join(' · ')),
      items);
    let loaded = false;
    el.addEventListener('toggle', async () => {
      if (!el.open || loaded) return;
      loaded = true;
      items.replaceChildren(h('p', { class: 'muted small' }, 'Loading…'));
      try {
        const targets = (await api<Item[]>(`/receipts/${receipt.id}/items`))
          .filter((item) => item.amount_cents > 0 && !item.targets.length)
          .map((item): LinkedItem => ({
            id: item.id, receipt_id: receipt.id, name: item.name, amount_cents: item.amount_cents,
            category_id: item.category_id, merchant: receipt.merchant ?? receipt.store_name_raw,
            purchase_date: receipt.purchase_date, currency: receipt.currency, kind: receipt.kind,
          }));
        items.replaceChildren(
          ...targets.map((target) => {
            const box = h('input', { type: 'checkbox', checked: picked.has(target.id) });
            box.addEventListener('change', () => set(target, box.checked));
            boxes.set(target.id, box);
            return h('label', { class: 'check' }, box,
              `${target.name || 'Unnamed'} (${formatMoney(target.amount_cents, target.currency)})`);
          }),
          targets.length > 1
            ? h('button', { type: 'button', class: 'link', onclick: () => targets.forEach((t) => set(t, true)) },
                'Select all')
            : '',
          targets.length ? '' : h('p', { class: 'muted small' }, 'No item on this receipt can be picked.'));
      } catch (e) {
        loaded = false;
        items.replaceChildren(h('p', { class: 'error' }, messageOf(e)));
      }
    });
    return el;
  }

  async function load(): Promise<void> {
    more.disabled = true;
    try {
      const page = await api<Receipt[]>('/receipts', { query: { state: 'reviewed', limit: PAGE, offset } });
      offset += page.length;
      for (const receipt of page) {
        if (receipt.id !== receiptId && receipt.currency === currency) entries.push({ receipt, el: entry(receipt) });
      }
      const wanted = merchant.trim().toLowerCase();
      const leads = (receipt: Receipt): number => Number(wanted !== '' && nameOf(receipt).toLowerCase() === wanted);
      const date = (receipt: Receipt): string => receipt.purchase_date ?? '';
      entries.sort((a, b) => leads(b.receipt) - leads(a.receipt) || date(b.receipt).localeCompare(date(a.receipt)));
      list.replaceChildren(...entries.map(({ el }) => el));
      more.hidden = page.length < PAGE;
      error.textContent = '';
      applyFilter();
    } catch (e) {
      error.textContent = messageOf(e);
    }
    more.disabled = false;
  }

  renderPicked();
  empty.hidden = true;
  void load();
  return {
    element: h('div', { class: 'stack' }, pickedList,
      h('p', { class: 'muted small' }, `Only receipts in ${currency} are listed, because this one is in ${currency}.`), filter, list, empty, error, more),
    chosen: () => [...picked.values()],
  };
}
