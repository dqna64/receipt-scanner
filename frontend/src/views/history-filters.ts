import { api } from '../api';
import { h, messageOf } from '../dom';
import { loadRefData } from '../refdata';
import type { RecentMerchant } from '../types';

export type Filters = Record<string, string>; // GET /receipts parameters, plus q for a search

const NAMES = ['q', 'state', 'from', 'to', 'merchant', 'kind', 'direction', 'source', 'category_id', 'tag_id',
  'payment_method_id', 'tax_deductible', 'counted', 'currency'] as const;
type Name = typeof NAMES[number];

// Money in Insights that has no category. Only a list opened from there can ask for it.
const UNNAMED: [string, string][] = [['none', 'Uncategorized'], ['reimbursement', 'Unattributed reimbursements']];

// "?kind=income&q=pay" -> the filters it names, ignoring anything else.
export function filtersFrom(query: string): Filters {
  const params = new URLSearchParams(query);
  return Object.fromEntries(NAMES.flatMap((name) => {
    const value = params.get(name);
    return value ? [[name, value]] : [];
  }));
}

// The search box and the filter fields. onChange gets the whole set after each change; typing is
// passed on once it pauses.
export function historyFilters(initial: Filters, onChange: (filters: Filters) => void): HTMLElement {
  // What a link from Insights adds. These have no field: a note above the filters says what they do.
  let linked: Filters = Object.fromEntries((['counted', 'currency'] as const).flatMap((name) =>
    (initial[name] ? [[name, initial[name]]] : [])));
  const fields = new Map<Name, HTMLInputElement | HTMLSelectElement>();
  const summary = h('summary', {}, 'Filters');
  const clear = h('button', { type: 'button', class: 'link', onclick: () => {
    for (const field of fields.values()) field.value = '';
    unlink();
  } }, 'Clear');
  const error = h('p', { class: 'error', role: 'alert' });
  const note = h('p', { class: 'muted small', hidden: Object.keys(linked).length === 0 },
    linked.counted
      ? `What Insights counts as ${linked.counted}${linked.currency ? ` in ${linked.currency}` : ''}. The dates and the category are ` +
        'the ones it counts under, so a repayment is listed with its purchase. Amounts are whole transactions. '
      : `Only transactions in ${linked.currency}. `,
    h('button', { type: 'button', class: 'link', onclick: () => unlink() }, 'Use normal filters'));
  const grid = h('div', { class: 'filters' });
  let timer: ReturnType<typeof setTimeout> | undefined;

  const current = (): Filters =>
    ({ ...linked, ...Object.fromEntries([...fields].flatMap(([name, field]) => (field.value.trim() ? [[name, field.value.trim()]] : []))) });
  function describe(filters: Filters): void {
    const count = Object.keys(filters).filter((name) => name !== 'q' && !(name in linked)).length;
    summary.textContent = count ? `Filters (${count})` : 'Filters';
    clear.hidden = Object.keys(filters).length === 0;
  }
  function changed(): void {
    clearTimeout(timer);
    const filters = current();
    describe(filters);
    onChange(filters);
  }

  // Back to the transactions' own dates and categories.
  function unlink(): void {
    linked = {};
    note.hidden = true;
    const category = fields.get('category_id');
    if (category && UNNAMED.some(([value]) => value === category.value)) category.value = '';
    for (const [value] of UNNAMED) category?.querySelector(`option[value="${value}"]`)?.remove();
    changed();
  }

  function field<T extends HTMLInputElement | HTMLSelectElement>(name: Name, element: T): T {
    fields.set(name, element);
    element.addEventListener('change', changed);
    element.addEventListener('input', () => {
      clearTimeout(timer);
      timer = setTimeout(changed, 300);
    });
    return element;
  }
  const text = (name: Name, props: Record<string, unknown> = {}): HTMLInputElement =>
    field(name, h('input', { value: initial[name] ?? '', ...props }));
  const choice = (name: Name, choices: [string | number, string][]): HTMLSelectElement =>
    field(name, h('select', {}, [['', 'Any'] as [string, string], ...choices].map(([value, label]) =>
      h('option', { value, selected: String(value) === (initial[name] ?? '') }, label))));
  const label = (name: string, element: HTMLElement): HTMLLabelElement => h('label', {}, name, element);

  const search = text('q', { type: 'search', placeholder: 'Search merchants, items and notes', 'aria-label': 'Search' });
  describe(initial);

  Promise.all([loadRefData(), api<RecentMerchant[]>('/merchants')]).then(([ref, merchants]) => {
    const named = (all: { id: number; name: string }[]): [number, string][] =>
      [...all].sort((a, b) => a.name.localeCompare(b.name)).map(({ id, name }) => [id, name]);
    grid.replaceChildren(
      label('Status', choice('state', [['processing', 'Being scanned'], ['needs_review', 'Pending review'],
        ['scan_failed', 'Scan failed'], ['reviewed', 'Reviewed']])),
      label('From', text('from', { type: 'date' })),
      label('To', text('to', { type: 'date' })),
      label('Merchant', text('merchant', { list: 'filter-merchants', autocomplete: 'off' })),
      h('datalist', { id: 'filter-merchants' }, merchants.map((m) => h('option', { value: m.name }))),
      label('Item category', choice('category_id', [...(linked.counted ? UNNAMED : []), ...named(ref.categories)])),
      label('Item tag', choice('tag_id', named(ref.tags))),
      label('Paid with', choice('payment_method_id', named(ref.paymentMethods))),
      label('Kind', choice('kind', ref.kinds.map((k): [string, string] => [k.name, k.name]))),
      label('Direction', choice('direction', [['outflow', 'Money out'], ['inflow', 'Money in']])),
      label('Source', choice('source', [['scanned', 'Scanned'], ['manual', 'Typed in'], ['recurring', 'Recurring']])),
      label('Tax deductible', choice('tax_deductible', [['true', 'Yes'], ['false', 'No']])));
  }).catch((e) => (error.textContent = messageOf(e)));

  return h('div', { class: 'stack' },
    h('div', { class: 'line' }, search, clear),
    note,
    h('details', { open: Object.keys(initial).some((name) => name !== 'q') }, summary, grid),
    error);
}
