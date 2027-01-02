import { api } from '../api';
import { barList, monthChart, type Bar } from '../charts';
import { formatMoney, h, messageOf } from '../dom';
import { currentFinancialYear, monthsToDraw, PRESETS, type Period } from '../periods';
import { loadRefData, type RefData } from '../refdata';
import type { CategoryTotal, MonthTotals, PaymentMethodTotal, RecentMerchant, TaxYear } from '../types';

// Where the money went (spec Insights). Only reviewed transactions count, and one currency is shown
// at a time; the option for all of them converts at the rates the user typed in, for the totals only.
const ALL_IN_AUD = 'all';

interface Choices {
  period: string; // a preset's id, or 'custom'
  from: string;
  to: string;
  currency: string; // '' until chosen: AUD if there is any, else whatever there is
}

// The choices are in the address, so that Back from a list of transactions returns to them.
function choicesFrom(query: string): Choices {
  const params = new URLSearchParams(query);
  const period = params.get('period') ?? 'fy';
  return {
    period: period === 'custom' || PRESETS.some((p) => p.id === period) ? period : 'fy',
    from: params.get('from') ?? '',
    to: params.get('to') ?? '',
    currency: params.get('currency') ?? '',
  };
}

const limits = ({ from, to }: Period): Record<string, string> => ({ ...(from && { from }), ...(to && { to }) });
const exportLink = (what: 'receipts' | 'items', period: Period): HTMLElement =>
  h('a', { href: `/api/v1/export/${what}.csv?${new URLSearchParams(limits(period))}`, download: true }, `${what}.csv`);
const byName = (a: { name: string }, b: { name: string }): number => a.name.localeCompare(b.name);

export function insightsView(container: HTMLElement, query: string): void {
  const choices = choicesFrom(query);
  const error = h('p', { class: 'error', role: 'alert' });
  const filters = h('div', { class: 'row' });
  const results = h('div', { class: 'stack results' });
  const tax = h('section', { class: 'card stack' });
  let loads = 0; // numbers the requests, so that a slow answer can't replace a later one

  const period = (): Period =>
    PRESETS.find((p) => p.id === choices.period)?.period() ?? { from: choices.from, to: choices.to };

  function choose(change: Partial<Choices>): void {
    Object.assign(choices, change);
    const params = Object.entries(choices).filter(([name, value]) =>
      value && (choices.period === 'custom' || (name !== 'from' && name !== 'to')));
    history.replaceState(history.state, '', `#/insights?${new URLSearchParams(params)}`); // no hashchange, so the view stays
    void load();
  }

  async function load(): Promise<void> {
    const request = ++loads;
    error.textContent = '';
    results.classList.add('loading');
    const shown = period();
    const range = limits(shown);
    try {
      const [monthly, combined, categories, methods, ref, merchants] = await Promise.all([
        api<{ months: MonthTotals[]; undated_receipt_ids: number[] }>('/stats/monthly', { query: range }),
        api<{ months: MonthTotals[]; receipts_without_rate: number }>('/stats/combined', { query: range }),
        api<CategoryTotal[]>('/stats/categories', { query: range }),
        api<PaymentMethodTotal[]>('/stats/payment-methods', { query: range }),
        loadRefData(),
        api<RecentMerchant[]>('/merchants'),
      ]);
      if (request !== loads) return;

      const found = [...new Set([...monthly.months, ...methods].map((row) => row.currency))].sort();
      const currency = choices.currency || (found.includes('AUD') ? 'AUD' : found[0]) || 'AUD';
      const inAud = currency === ALL_IN_AUD;
      const money = inAud ? 'AUD' : currency;
      const months = inAud ? combined.months : monthly.months.filter((m) => m.currency === currency);
      renderFilters([...new Set([...found, money])].sort(), currency);

      const undated = monthly.undated_receipt_ids;
      results.replaceChildren(
        undated.length > 0 && h('p', { class: 'warn' },
          `${undated.length} reviewed transaction${undated.length > 1 ? 's have' : ' has'} no date, so nothing here counts ` +
          `${undated.length > 1 ? 'them or what is' : 'it or anything'} linked to ${undated.length > 1 ? 'them' : 'it'}: `,
          undated.slice(0, 5).map((id) => [h('a', { href: `#/receipts/${id}` }, `add a date to #${id}`), ' '])) || '',
        totals(months, money),
        overTime(months, shown, money),
        inAud
          ? h('p', { class: 'muted small' },
            'These totals are approximate: they use the exchange rate you typed in on each foreign transaction. ' +
            (combined.receipts_without_rate > 0
              ? `${combined.receipts_without_rate} foreign transaction${combined.receipts_without_rate > 1 ? 's' : ''} without a rate ${combined.receipts_without_rate > 1 ? 'are' : 'is'} left out. ` : '') +
            'Choose one currency to see categories and payment methods.')
          : h('div', { class: 'stack' },
            byCategory(categories.filter((c) => c.currency === currency), ref, shown, currency),
            trendCard(ref, merchants, shown, currency),
            byPaymentMethod(methods.filter((m) => m.currency === currency), ref, shown, currency)),
        h('section', { class: 'card stack' },
          h('h2', {}, 'Export'),
          h('p', { class: 'muted small' }, 'Every reviewed transaction of this period, in every currency. ' +
            'The items name their transaction in the receipt_id column.'),
          h('p', {}, exportLink('receipts', shown), ' · ', exportLink('items', shown))));
    } catch (e) {
      if (request === loads) error.textContent = messageOf(e);
    } finally {
      if (request === loads) results.classList.remove('loading');
    }
  }

  function renderFilters(currencies: string[], currency: string): void {
    const date = (name: 'from' | 'to', label: string): HTMLElement =>
      h('label', {}, label, h('input', { type: 'date', value: choices[name],
        onchange: (e: Event) => choose({ [name]: (e.target as HTMLInputElement).value }) }));
    const select = (label: string, options: [string, string][], chosen: string, onPick: (value: string) => void): HTMLElement =>
      h('label', {}, label, h('select', { onchange: (e: Event) => onPick((e.target as HTMLSelectElement).value) },
        options.map(([value, text]) => h('option', { value, selected: value === chosen }, text))));
    filters.replaceChildren(
      select('Period', [...PRESETS.map((p): [string, string] => [p.id, p.label]), ['custom', 'Custom dates']], choices.period,
        (value) => choose(value === 'custom' ? { period: value, ...period() } : { period: value })),
      choices.period === 'custom' ? date('from', 'From') : '',
      choices.period === 'custom' ? date('to', 'To') : '',
      currencies.length > 1 || currency === ALL_IN_AUD
        ? select('Currency', [...currencies.map((c): [string, string] => [c, c]), [ALL_IN_AUD, 'All currencies, converted to AUD']],
          currency, (value) => choose({ currency: value }))
        : '');
  }

  function totals(months: MonthTotals[], currency: string): HTMLElement {
    const income = months.reduce((sum, m) => sum + m.income_cents, 0);
    const spend = months.reduce((sum, m) => sum + m.spend_cents, 0);
    const tile = (label: string, cents: number): HTMLElement =>
      h('div', { class: 'card tile' }, h('span', { class: 'muted small' }, label), h('strong', {}, formatMoney(cents, currency)));
    return h('div', { class: 'tiles' }, tile('Income', income), tile('Spend', spend), tile('Left over', income - spend));
  }

  function overTime(months: MonthTotals[], shown: Period, currency: string): HTMLElement {
    const axis = monthsToDraw(shown, months.map((m) => m.month));
    const of = (month: string): MonthTotals | undefined => months.find((m) => m.month === month);
    return h('section', { class: 'card stack' }, h('h2', {}, 'Income and spend by month'),
      monthChart(axis, [
        { name: 'Income', tone: 'income', values: axis.map((m) => of(m)?.income_cents ?? 0) },
        { name: 'Spend', tone: 'spend', values: axis.map((m) => of(m)?.spend_cents ?? 0) },
      ], currency));
  }

  function byCategory(rows: CategoryTotal[], ref: RefData, shown: Period, currency: string): HTMLElement {
    const names = new Map(ref.categories.map((c) => [c.id, c.name]));
    const bars = (side: CategoryTotal['side']): Bar[] => rows.filter((r) => r.side === side && r.amount_cents !== 0).map((r) => {
      const unnamed = r.is_reimbursement ? 'reimbursement' : 'none';
      const list = new URLSearchParams({ counted: side, category_id: String(r.category_id ?? unnamed), currency, ...limits(shown) });
      const label = r.category_id !== null ? names.get(r.category_id) ?? 'Deleted category'
        : r.is_reimbursement ? 'Unattributed reimbursements' : 'Uncategorized';
      return { label, href: `#/history?${list}`, cents: r.amount_cents };
    });
    const spend = bars('spend');
    const income = bars('income');
    return h('section', { class: 'card stack' },
      h('h2', {}, 'Spend by category'),
      spend.length ? barList(spend, 'spend', currency) : h('p', { class: 'muted' }, 'No spend in this period.'),
      income.length > 0 && h('h2', {}, 'Income by category'),
      income.length > 0 && barList(income, 'income', currency));
  }

  // Spend on one category, one merchant, or one category at one merchant.
  function trendCard(ref: RefData, merchants: RecentMerchant[], shown: Period, currency: string): HTMLElement {
    const category = h('select', { onchange: () => void draw() }, h('option', { value: '' }, 'Any'),
      ref.categories.filter((c) => !c.is_income).sort(byName).map((c) => h('option', { value: c.id }, c.name)));
    const merchant = h('select', { onchange: () => void draw() }, h('option', { value: '' }, 'Any'),
      [...merchants].sort(byName).map((m) => h('option', { value: m.name }, m.name)));
    const chart = h('div', {}, h('p', { class: 'muted small' }, 'Pick a category, a merchant or both.'));
    let draws = 0;
    async function draw(): Promise<void> {
      const request = ++draws;
      if (!category.value && !merchant.value) {
        chart.replaceChildren(h('p', { class: 'muted small' }, 'Pick a category, a merchant or both.'));
        return;
      }
      try {
        const rows = await api<MonthTotals[]>('/stats/trend', { query: { ...limits(shown),
          ...(category.value && { category_id: category.value }), ...(merchant.value && { merchant: merchant.value }) } });
        if (request !== draws) return;
        const months = rows.filter((m) => m.currency === currency);
        const axis = monthsToDraw(shown, months.map((m) => m.month));
        const values = axis.map((month) => months.find((m) => m.month === month)?.spend_cents ?? 0);
        chart.replaceChildren(
          h('p', {}, 'Total: ', h('strong', {}, formatMoney(values.reduce((a, b) => a + b, 0), currency))),
          monthChart(axis, [{ name: 'Spend', tone: 'spend', values }], currency));
      } catch (e) {
        if (request === draws) chart.replaceChildren(h('p', { class: 'error', role: 'alert' }, messageOf(e)));
      }
    }
    return h('section', { class: 'card stack' }, h('h2', {}, 'Spend on one thing'),
      h('div', { class: 'row' }, h('label', {}, 'Category', category), h('label', {}, 'Merchant', merchant)), chart);
  }

  function byPaymentMethod(rows: PaymentMethodTotal[], ref: RefData, shown: Period, currency: string): HTMLElement {
    const nameCell = (id: number | null): HTMLElement | string => {
      if (id === null) return 'Not set';
      const list = new URLSearchParams({ state: 'reviewed', payment_method_id: String(id), currency, ...limits(shown) });
      return h('a', { href: `#/history?${list}` }, ref.paymentMethods.find((m) => m.id === id)?.name ?? 'Deleted');
    };
    return h('section', { class: 'card stack' }, h('h2', {}, 'Check against your statements'),
      h('p', { class: 'muted small' }, 'Everything that went through each payment method, transfers included, on the date it was paid. ' +
        'Choose the dates of a statement above, and its debits and credits should match.'),
      rows.length ? h('table', {},
        h('tr', {}, h('th', {}, 'Paid with'), h('th', { class: 'money' }, 'Debits'), h('th', { class: 'money' }, 'Credits')),
        rows.map((r) => h('tr', {}, h('td', {}, nameCell(r.payment_method_id)),
          h('td', { class: 'money' }, formatMoney(r.debit_cents, currency)),
          h('td', { class: 'money' }, formatMoney(r.credit_cents, currency)))))
        : h('p', { class: 'muted' }, 'Nothing in this period.'));
  }

  // Has its own year, since a tax return is for a financial year whatever period is shown above.
  async function loadTax(year: number): Promise<void> {
    try {
      const body = await api<TaxYear>('/stats/tax', { query: { fy: year } });
      const current = currentFinancialYear();
      const select = h('select', { onchange: () => void loadTax(Number(select.value)) },
        Array.from({ length: 6 }, (_, i) => current - i).map((y) =>
          h('option', { value: y, selected: y === year }, `July ${y - 1} to June ${y}`)));
      const sums = Object.entries(body.totals).map(([currency, cents]) => formatMoney(cents, currency));
      tax.replaceChildren(
        h('h2', {}, 'Tax deductible'),
        h('label', {}, 'Financial year', select),
        h('p', {}, h('strong', {}, sums.join(' + ') || 'Nothing'), ' marked tax deductible'),
        h('p', { class: 'muted small' }, 'Less any refunds and repayments linked to those purchases under “For…”.'),
        body.receipts.length > 0 ? h('details', {}, h('summary', {}, body.receipts.length === 1 ? 'Show the transaction' : `Show the ${body.receipts.length} transactions`),
          h('table', {}, body.receipts.map((r) => h('tr', {}, h('td', {}, r.purchase_date),
            h('td', {}, h('a', { href: `#/receipts/${r.id}` }, r.merchant || 'Unknown')),
            h('td', { class: 'money' }, formatMoney(r.amount_cents, r.currency)))))) : '',
        h('p', { class: 'small' }, 'For this year: ', exportLink('receipts', body), ' · ', exportLink('items', body),
          '. The tax_deductible_amount column of receipts.csv adds up to this total.'));
    } catch (e) {
      tax.replaceChildren(h('p', { class: 'error', role: 'alert' }, messageOf(e)));
    }
  }

  container.replaceChildren(h('section', { class: 'stack insights' }, h('h1', {}, 'Insights'), filters,
    h('p', { class: 'muted small' }, 'Fees, discounts and repayments count with the items they are linked to, in the same month and category.'), error, results, tax));
  void load();
  void loadTax(currentFinancialYear());
}
