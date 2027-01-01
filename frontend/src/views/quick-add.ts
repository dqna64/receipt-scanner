import { api } from '../api';
import { formatMoney, h, messageOf, parseCents, todayInSydney } from '../dom';
import { loadRefData, type RefData } from '../refdata';
import type { Kind, RecentMerchant } from '../types';

// Records a transaction that has no receipt (spec Capture): amount, merchant and category, with
// everything else defaulted under "More". It counts at once, since the user typed it. The form
// stays open for the next one.
export function quickAddView(container: HTMLElement): void {
  const slot = h('div', {}, h('p', { class: 'muted' }, 'Loading…'));
  const status = h('p', { role: 'status', hidden: true });
  container.replaceChildren(h('section', { class: 'stack' }, h('h1', {}, 'Quick add'), status, slot));

  async function open(): Promise<void> {
    const [ref, merchants] = await Promise.all([loadRefData(), api<RecentMerchant[]>('/merchants')]);
    const form = quickAddForm(ref, merchants, async (id, text) => {
      status.replaceChildren(text, ' ', h('a', { href: `#/receipts/${id}` }, 'Edit'));
      status.hidden = false;
      await open(); // a fresh form, which knows the merchant just used
    });
    slot.replaceChildren(form);
    form.querySelector('input')?.focus();
  }

  open().catch((e) => slot.replaceChildren(h('p', { class: 'error', role: 'alert' }, messageOf(e))));
}

function quickAddForm(ref: RefData, merchants: RecentMerchant[], onAdded: (id: number, text: string) => Promise<void>):
    HTMLFormElement {
  const label = (text: string, field: HTMLElement): HTMLLabelElement => h('label', {}, text, field);
  const options = (choices: [string | number, string][], chosen: string | number): HTMLOptionElement[] =>
    choices.map(([value, text]) => h('option', { value, selected: value === chosen }, text));

  const amount = h('input', { required: true, inputmode: 'decimal', autocomplete: 'off', placeholder: '0.00', class: 'money' });
  const merchant = h('input', { required: true, autocomplete: 'off', list: 'recent-merchants' });
  const category = h('select', {});
  const kind = h('select', {}, options(ref.kinds.map((k) => [k.name, k.name]), 'purchase'));
  const direction = h('select', {}, options([['outflow', 'Money out'], ['inflow', 'Money in']], 'outflow'));
  const date = h('input', { type: 'date', required: true, value: todayInSydney() });
  const currency = h('input', { required: true, maxlength: 3, autocapitalize: 'characters', class: 'currency', value: 'AUD' });
  const card = ref.paymentMethods.find((m) => m.name.toLowerCase() === 'card')?.id ?? 0;
  const payment = h('select', {},
    options([[0, 'Not set'], ...ref.paymentMethods.map((m): [number, string] => [m.id, m.name])], card));
  const tax = h('input', { type: 'checkbox' });
  const note = h('textarea', { rows: 2 });
  const error = h('p', { class: 'error', role: 'alert' });
  const save = h('button', { type: 'submit', class: 'primary' }, 'Add');
  const directionLabel = label('Direction', direction);
  const taxLabel = h('label', { class: 'check' }, tax, 'Tax deductible');
  const rules = () => ref.kinds.find((k) => k.name === kind.value);

  function onKind(): void {
    const income = rules()?.uses_income_categories ?? false;
    const fitting = ref.categories.filter((c) => c.is_income === income).sort((a, b) => a.name.localeCompare(b.name));
    category.replaceChildren(...options([[0, 'Uncategorized'], ...fitting.map((c): [number, string] => [c.id, c.name])], 0));
    directionLabel.hidden = rules()?.canonical_direction !== null;
    taxLabel.hidden = !rules()?.allows_tax_deductible;
    onMerchant();
  }

  // A merchant bought from before brings its last category and payment method, unless the user
  // has already picked one.
  const picked = new Set<HTMLSelectElement>();
  for (const select of [category, payment]) select.addEventListener('change', () => picked.add(select));
  function onMerchant(): void {
    const name = merchant.value.trim().toLowerCase();
    const known = kind.value === 'purchase' ? merchants.find((m) => m.name.toLowerCase() === name) : undefined;
    const suggest = (select: HTMLSelectElement, id: number | null | undefined, otherwise: number): void => {
      if (picked.has(select)) return;
      select.value = String(id ?? otherwise);
      if (select.selectedIndex < 0) select.value = String(otherwise);
    };
    suggest(category, known?.suggested_category_id, 0);
    suggest(payment, known?.suggested_payment_method_id, kind.value === 'purchase' ? card : 0);
  }
  kind.addEventListener('change', () => { picked.delete(category); onKind(); });
  merchant.addEventListener('input', onMerchant);
  onKind();

  async function submit(event: SubmitEvent): Promise<void> {
    event.preventDefault();
    error.textContent = '';
    const cents = parseCents(amount.value);
    if (cents === null || cents <= 0) {
      error.textContent = `The amount is not an amount: “${amount.value}”.`;
      return;
    }
    save.disabled = true;
    try {
      const { id } = await api<{ id: number }>('/receipts/manual', { method: 'POST', json: {
        kind: kind.value as Kind,
        ...(directionLabel.hidden ? {} : { direction: direction.value }),
        total_cents: cents,
        currency: currency.value,
        merchant: merchant.value.trim(),
        purchase_date: date.value,
        payment_method_id: Number(payment.value) || null,
        category_id: Number(category.value) || null,
        tax_deductible: !taxLabel.hidden && tax.checked,
        note: note.value.trim() || null,
      } });
      await onAdded(id, `Added ${formatMoney(cents, currency.value.toUpperCase())}, ${merchant.value.trim()}.`);
    } catch (e) {
      error.textContent = messageOf(e);
      save.disabled = false;
    }
  }

  return h('form', { class: 'card stack', onsubmit: submit },
    h('div', { class: 'row' }, label('Amount', amount), label('Merchant or payer', merchant)),
    h('datalist', { id: 'recent-merchants' }, merchants.map((m) => h('option', { value: m.name }))),
    label('Category', category),
    h('details', {},
      h('summary', {}, 'More: date, payment, kind, note'),
      h('div', { class: 'stack' },
        h('div', { class: 'row' }, label('Date', date), label('Paid with', payment), label('Currency', currency)),
        h('div', { class: 'row' }, label('Kind', kind), directionLabel),
        taxLabel,
        label('Note', note))),
    error,
    save);
}
