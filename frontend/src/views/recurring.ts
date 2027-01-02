import { api } from '../api';
import { centsText, formatMoney, h, messageOf, parseCents, todayInSydney } from '../dom';
import { loadRefData, type RefData } from '../refdata';
import type { Kind, Receipt, Recurring } from '../types';
import { dropGuard, formSnapshot, guardChanges } from '../unsaved';

type Unit = Recurring['interval_unit'];
type Ending = 'never' | 'date' | 'count';

const UNITS: Unit[] = ['day', 'week', 'month', 'year'];
const KINDS: [Kind, string][] = [['purchase', 'Purchase'], ['income', 'Income'], ['transfer', 'Transfer']];

function every(n: number, unit: Unit): string {
  return n === 1 ? `every ${unit}` : `every ${n} ${unit}s`;
}

// The dates from `first` up to today in Sydney, as the server counts them (RecurrenceSchedule.cpp):
// each from `first`, and on a month's last day where the month is too short. Dates are YYYY-MM-DD.
function datesDue(first: string, n: number, unit: Unit, endDate: string | null, total: number | null): string[] {
  const start = new Date(`${first}T00:00:00Z`);
  if (Number.isNaN(start.getTime()) || !Number.isInteger(n) || n < 1) return [];
  const today = todayInSydney();
  const last = endDate && endDate < today ? endDate : today;
  const dates: string[] = [];
  for (let k = 0; total === null || k < total; k++) {
    const date = new Date(start);
    if (unit === 'day' || unit === 'week') {
      date.setUTCDate(date.getUTCDate() + k * n * (unit === 'week' ? 7 : 1));
    } else {
      date.setUTCMonth(date.getUTCMonth() + k * n * (unit === 'year' ? 12 : 1));
      if (date.getUTCDate() !== start.getUTCDate()) date.setUTCDate(0); // spilled over: back to the month's end
    }
    const text = date.toISOString().slice(0, 10);
    if (text > last) break;
    dates.push(text);
  }
  return dates;
}

// Recurring transactions (spec Recurring): the list, with pause and resume. Adding and editing have
// their own screen, recurringFormView. When one comes due, the server puts a receipt in the review
// queue.
export function recurringView(container: HTMLElement): void {
  const error = h('p', { class: 'error', role: 'alert' });
  const list = h('ul', { class: 'receipts' }, h('li', { class: 'muted' }, 'Loading…'));
  const add = h('button', { class: 'primary', onclick: () => (location.hash = '/recurring/new') }, 'Add');
  container.replaceChildren(h('section', { class: 'stack' },
    h('div', { class: 'line' }, h('h1', {}, 'Recurring'), add), error, list));

  const show = (e: unknown): void => { error.textContent = messageOf(e); };

  async function load(): Promise<void> {
    const all = await api<Recurring[]>('/recurring');
    error.textContent = '';
    list.replaceChildren(...all.map(row));
    if (!all.length) {
      list.replaceChildren(h('li', { class: 'muted' },
        'Nothing yet. Add a subscription, a bill, an instalment plan or your salary.'));
    }
  }

  function row(r: Recurring): HTMLLIElement {
    const [label, tone] = r.finished ? ['Finished', ''] : r.active ? ['Active', 'ok'] : ['Paused', 'todo'];
    const setActive = (active: boolean): void => {
      api(`/recurring/${r.id}`, { method: 'PATCH', json: { active } }).then(load).catch(show);
    };
    return h('li', { class: 'receipt' },
      h('div', { class: 'line' }, h('strong', {}, r.name),
        h('span', { class: 'amount' }, formatMoney(r.expected_amount_cents, r.currency))),
      h('div', { class: 'line muted small' },
        h('span', {}, [
          every(r.interval_n, r.interval_unit),
          r.active && r.next_expected_date && `next ${r.next_expected_date}`,
          r.occurrences_total && `${r.occurrences_generated} of ${r.occurrences_total} so far`,
          r.end_date && `until ${r.end_date}`,
        ].filter(Boolean).join(' · ')),
        h('span', { class: `badge ${tone}` }, label)),
      h('div', { class: 'line' },
        r.purchase_receipt_id !== null
          ? h('a', { class: 'small', href: `#/receipts/${r.purchase_receipt_id}` }, 'What it pays off') : h('span', {}),
        h('span', {},
          !r.finished && h('button', { class: 'link', onclick: () => setActive(!r.active) }, r.active ? 'Pause' : 'Resume'),
          h('button', { class: 'link', onclick: () => (location.hash = `/recurring/${r.id}`) }, 'Edit'))));
  }

  load().catch(show);
}

// The screen that changes recurring transaction `id`, or adds one, filled in from receipt `from` if
// that is given.
export function recurringFormView(container: HTMLElement, { id, from, onDone }: {
  id?: number | undefined;
  from?: number | undefined;
  onDone: () => void;
}): () => void {
  let stopped = false;
  const slot = h('div', {}, h('p', { class: 'muted' }, 'Loading…'));
  container.replaceChildren(h('section', { class: 'stack' },
    h('a', { href: '#/recurring', class: 'small' }, 'Back to recurring'), slot));

  async function open(): Promise<void> {
    const [ref, all, receipt] = await Promise.all([
      loadRefData(),
      id === undefined ? [] : api<Recurring[]>('/recurring'),
      from === undefined ? null : api<Receipt>(`/receipts/${from}`),
    ]);
    if (stopped) return;
    const recurring = all.find((r) => r.id === id) ?? null;
    if (id !== undefined && !recurring) throw new Error('This recurring transaction doesn’t exist. It may have been deleted.');
    const form = recurringForm({ recurring, receipt, ref, onClose: onDone, onSaved: () => {
      if (stopped) return;
      dropGuard();
      onDone();
    } });
    slot.replaceChildren(form);
    const before = formSnapshot(form);
    guardChanges(() => formSnapshot(form) !== before);
    form.querySelector('input')?.focus();
  }

  open().catch((e) => {
    if (!stopped) slot.replaceChildren(h('p', { class: 'error', role: 'alert' }, messageOf(e)));
  });
  return () => { stopped = true; };
}

// The form for one definition: `recurring` to change it, or a new one, filled in from `receipt` if
// that is given.
function recurringForm({ recurring, receipt, ref, onClose, onSaved }: {
  recurring: Recurring | null;
  receipt: Receipt | null;
  ref: RefData;
  onClose: () => void;
  onSaved: () => void;
}): HTMLFormElement {
  const locked = recurring?.has_receipts ?? false;
  const receiptKind = KINDS.some(([kind]) => kind === receipt?.kind) ? receipt?.kind : undefined;
  const shop = receipt?.merchant ?? receipt?.store_name_raw ?? '';

  const text = (value: string, props: Record<string, unknown> = {}): HTMLInputElement => h('input', { value, ...props });
  const options = <T extends string | number>(choices: [T, string][], chosen: T | undefined): HTMLSelectElement =>
    h('select', {}, choices.map(([value, label]) => h('option', { value, selected: value === chosen }, label)));

  const name = text(recurring?.name ?? shop, { required: true, autocomplete: 'off' });
  const merchant = text(recurring?.merchant ?? shop, { autocomplete: 'off', placeholder: 'Same as the name' });
  const kind = options(KINDS, recurring?.kind ?? receiptKind ?? 'purchase');
  const direction = options([['outflow', 'Money out'], ['inflow', 'Money in']],
    recurring?.direction ?? receipt?.direction ?? 'outflow');
  const startAmount = recurring?.expected_amount_cents ?? receipt?.total_cents;
  const amount = text(startAmount === undefined ? '' : centsText(startAmount),
    { required: true, inputmode: 'decimal', class: 'money' });
  const currency = text(recurring?.currency ?? receipt?.currency ?? 'AUD',
    { required: true, maxlength: 3, autocapitalize: 'characters', class: 'currency' });
  const intervalN = text(String(recurring?.interval_n ?? 1), { type: 'number', min: 1, max: 1000, disabled: locked });
  const unit = options(UNITS.map((u): [Unit, string] => [u, `${u}(s)`]), recurring?.interval_unit ?? 'month');
  unit.disabled = locked;
  const first = text(recurring?.anchor_date ?? '', { type: 'date', required: true, disabled: locked });
  const ending = options<Ending>([['never', 'Never'], ['date', 'On a date'], ['count', 'After a number of payments']],
    recurring?.occurrences_total ? 'count' : recurring?.end_date ? 'date' : 'never');
  const endDate = text(recurring?.end_date ?? '', { type: 'date' });
  const total = text(recurring?.occurrences_total?.toString() ?? '', { type: 'number', min: 1, max: 10000 });
  const payment = options([[0, 'Not set'], ...ref.paymentMethods.map((m): [number, string] => [m.id, m.name])],
    recurring?.default_payment_method_id ?? receipt?.payment_method_id ?? 0);
  const category = h('select', {});
  const tax = h('input', { type: 'checkbox', checked: recurring?.default_tax_deductible ?? receipt?.tax_deductible ?? false });
  // What the plan pays off: kept from the definition, or offered when starting from a purchase.
  const purchaseId = recurring?.purchase_receipt_id ?? (receipt?.kind === 'purchase' ? receipt.id : null);
  const paysOff = h('input', { type: 'checkbox', checked: recurring?.purchase_receipt_id != null });
  const missing = h('p', { class: 'warn small', role: 'status', hidden: true });
  const error = h('p', { class: 'error', role: 'alert' });
  const save = h('button', { type: 'submit', class: 'primary' }, 'Save');

  const directionLabel = h('label', {}, 'Direction', direction);
  const taxLabel = h('label', { class: 'check' }, tax, 'Tax deductible');
  const endDateLabel = h('label', {}, 'Last date', endDate);
  const totalLabel = h('label', {}, 'Number of payments', total);
  const rules = () => ref.kinds.find((k) => k.name === kind.value);

  function renderCategories(chosen: number): void {
    const income = rules()?.uses_income_categories ?? false;
    const fitting = ref.categories.filter((c) => c.is_income === income).sort((a, b) => a.name.localeCompare(b.name));
    category.replaceChildren(
      ...[{ id: 0, name: 'Uncategorized' }, ...fitting].map((c) =>
        h('option', { value: c.id, selected: c.id === chosen }, c.name)));
  }
  function sync(): void {
    directionLabel.hidden = rules()?.canonical_direction !== null;
    taxLabel.hidden = !rules()?.allows_tax_deductible;
    endDateLabel.hidden = ending.value !== 'date';
    totalLabel.hidden = ending.value !== 'count';
    endDate.required = ending.value === 'date';
    total.required = ending.value === 'count';
    renderMissing();
  }
  // Says which past payments get no receipt: all but the latest, or all of them while paused.
  function renderMissing(): void {
    const due = locked ? [] : datesDue(first.value, Number(intervalN.value), unit.value as Unit,
      ending.value === 'date' ? endDate.value : null, ending.value === 'count' ? Number(total.value) || null : null);
    const paused = recurring !== null && !recurring.active && !recurring.finished;
    const latest = paused ? undefined : due.pop();
    missing.hidden = due.length === 0;
    const range = due.length > 1 ? `${due.length} past payments (${due[0]} to ${due.at(-1)})` : `The past payment on ${due[0]}`;
    missing.textContent = due.length === 0 ? ''
      : `${range} won’t be added.${latest ? ` Only the latest one, ${latest}, goes to review.` : ''}`;
  }
  kind.addEventListener('change', () => { renderCategories(0); sync(); });
  ending.addEventListener('change', sync);
  for (const input of [first, intervalN, unit, endDate, total]) input.addEventListener('input', renderMissing);
  renderCategories(recurring?.default_category_id ?? 0);
  sync();

  function body(): Record<string, unknown> {
    const cents = parseCents(amount.value);
    if (cents === null || cents < 0) throw new Error(`The amount is not an amount: “${amount.value}”.`);
    return {
      name: name.value,
      merchant: merchant.value.trim() || null,
      kind: kind.value,
      ...(directionLabel.hidden ? {} : { direction: direction.value }),
      expected_amount_cents: cents,
      currency: currency.value,
      ...(locked ? {} : { interval_n: Number(intervalN.value), interval_unit: unit.value, anchor_date: first.value }),
      end_date: ending.value === 'date' ? endDate.value : null,
      occurrences_total: ending.value === 'count' ? Number(total.value) : null,
      purchase_receipt_id: paysOff.checked ? purchaseId : null,
      default_payment_method_id: Number(payment.value) || null,
      default_category_id: Number(category.value) || null,
      default_tax_deductible: !taxLabel.hidden && tax.checked,
    };
  }

  async function submit(event: SubmitEvent): Promise<void> {
    event.preventDefault();
    save.disabled = true;
    try {
      await api(recurring ? `/recurring/${recurring.id}` : '/recurring',
        { method: recurring ? 'PATCH' : 'POST', json: body() });
      onSaved();
    } catch (e) {
      error.textContent = messageOf(e);
      save.disabled = false;
    }
  }

  async function remove(): Promise<void> {
    if (!recurring || !confirm(`Delete “${recurring.name}”? The receipts it already created stay.`)) return;
    try {
      await api(`/recurring/${recurring.id}`, { method: 'DELETE' });
      onSaved();
    } catch (e) {
      error.textContent = messageOf(e);
    }
  }

  return h('form', { class: 'card stack', onsubmit: submit },
    h('h1', {}, recurring ? 'Change recurring transaction' : 'New recurring transaction'),
    h('div', { class: 'row' }, h('label', {}, 'Name', name), h('label', {}, 'Merchant or payer', merchant)),
    h('div', { class: 'row' }, h('label', {}, 'Kind', kind), directionLabel),
    h('div', { class: 'row' }, h('label', {}, 'Expected amount', amount), h('label', {}, 'Currency', currency)),
    h('div', { class: 'row' }, h('label', {}, 'Every', intervalN), h('label', {}, 'Unit', unit),
      h('label', {}, 'First date', first)),
    locked && h('p', { class: 'muted small' },
      'To change the first date or interval, first delete the receipts this has created. To keep them, pause this and add a new one.'),
    missing,
    h('div', { class: 'row' }, h('label', {}, 'Ends', ending), endDateLabel, totalLabel),
    h('div', { class: 'row' }, h('label', {}, 'Paid with', payment), h('label', {}, 'Category', category)),
    taxLabel,
    purchaseId !== null && h('label', { class: 'check' }, paysOff,
      recurring ? 'Linked to the purchase it pays off' : 'These are instalments that pay off this purchase'),
    error,
    h('div', { class: 'actions' },
      recurring && h('button', { type: 'button', class: 'link danger', onclick: remove }, 'Delete'),
      h('button', { type: 'button', onclick: onClose }, 'Cancel'),
      save));
}
