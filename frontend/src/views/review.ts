import { api } from '../api';
import { capitalized, centsText, formatMoney, h, messageOf, parseCents } from '../dom';
import { loadRefData, type RefData } from '../refdata';
import { isBusy, statusOf } from '../status';
import { dropGuard, guardChanges, mayDiscard } from '../unsaved';
import type { Identifier, ImageRef, Item, LinkedItem, Kind, KindRules, Receipt, ScannedItem } from '../types';
import { openZoom } from './zoom';
import { uploadAsOne } from '../upload-flow';
import { matchPanel } from './match-panel';
import { describeTarget, otherReceiptsPicker } from './target-picker';

const POLL_MS = 2500;

// One item row being edited. `key` names it before it has an id; `saved` is the server's
// version (null for a new row), so a save sends only what changed.
interface DraftItem {
  key: number;
  saved: Item | null;
  name: string;
  amount: string; // as typed, e.g. "-2.50"
  quantity: string;
  categoryId: number | null;
  tagIds: number[];
  targetKeys: number[]; // targets on this receipt, by row key
  foreignTargets: LinkedItem[]; // targets on other receipts
  deleted: boolean;
}

interface ReceiptDraft {
  kind: Kind;
  direction: 'inflow' | 'outflow';
  merchant: string;
  date: string;
  total: string;
  currency: string;
  fxRate: string;
  paymentMethodId: number | null;
  taxDeductible: boolean;
  note: string;
  identifiers: Identifier[];
}

// Scrolls to an item's row and marks it.
function showItem(row: Element | null | undefined): void {
  row?.parentElement?.querySelector('.shown')?.classList.remove('shown');
  row?.classList.add('shown');
  row?.scrollIntoView({ block: 'center' });
}

// The review screen for one receipt (spec Review): its photos beside its fields and items, with
// item categories, tags and attribution targets, a warning when the items don't add up to the
// total, and save / mark reviewed / delete. While the receipt is being scanned it shows the photos
// and polls. onReviewed runs after "mark reviewed"; onDeleted after a delete. Returns a cleanup
// function that stops polling. It lists receipts that may be the same transaction until this one is
// reviewed; `suggest` lists that receipt too, whatever the state. `item` is the item to
// scroll to. onMerged gets the id of the receipt that is left when that isn't this one.
export function reviewView(
  container: HTMLElement,
  { id, suggest, item, onReviewed, onDeleted, onMerged }: {
    id: number;
    suggest?: number;
    item?: number;
    onReviewed: () => void;
    onDeleted: () => void;
    onMerged: (id: number) => void;
  },
): () => void {
  let stopped = false;
  let timer: ReturnType<typeof setTimeout> | undefined;
  let ref: RefData | null = null;
  const keptApart = new Set<number>(); // matches the user chose "Keep both" for, until they leave
  const error = h('p', { class: 'error', role: 'alert' });
  const body = h('div', {}, h('p', { class: 'muted' }, 'Loading…'));
  container.replaceChildren(
    h('section', { class: 'stack' }, h('a', { href: '#/review', class: 'small' }, 'Back to the review queue'), error, body));

  async function load(): Promise<void> {
    try {
      ref ??= await loadRefData();
      const [receipt, items, images] = await Promise.all([
        api<Receipt>(`/receipts/${id}`),
        api<Item[]>(`/receipts/${id}/items`),
        api<ImageRef[]>(`/receipts/${id}/images`),
      ]);
      if (stopped) return;
      error.textContent = '';
      if (isBusy(receipt)) {
        dropGuard();
        body.replaceChildren(busyView(receipt, images));
        timer = setTimeout(load, POLL_MS);
        return;
      }
      body.replaceChildren(editor(receipt, items, images, ref));
      if (item !== undefined) showItem(body.querySelector(`[data-item="${item}"]`));
      item = undefined; // only on arrival, not when a save reloads the form
    } catch (e) {
      error.textContent = messageOf(e);
    }
  }

  function busyView(receipt: Receipt, images: ImageRef[]): HTMLElement {
    return h('div', { class: 'review' },
      photos(images),
      h('div', { class: 'card stack' },
        h('span', { class: `badge ${statusOf(receipt).tone}` }, statusOf(receipt).label),
        h('p', { class: 'muted' }, 'The scanner is reading this receipt. This page fills in when it is done.')));
  }

  function photos(images: ImageRef[]): HTMLElement {
    const note = h('span', { class: 'muted small', role: 'status' });
    const picker = h('input', { type: 'file', accept: 'image/*,.heic,.heif', multiple: true, hidden: true });
    picker.addEventListener('change', async () => {
      const files = [...(picker.files ?? [])];
      picker.value = '';
      if (!files.length || !mayDiscard()) return; // the new scan reloads the form
      try {
        await uploadAsOne(files, { receiptId: id, onProgress: (t) => (note.textContent = t) });
        void load();
      } catch (e) {
        note.textContent = messageOf(e);
      }
    });
    return h('div', { class: 'photos' },
      images.length
        ? images.map((image) => h('button', { type: 'button', class: 'photo', 'aria-label': 'Enlarge photo',
                                              onclick: () => openZoom(`/api/v1/images/${image.id}`) },
            h('img', { src: `/api/v1/images/${image.id}`, alt: 'Receipt photo', loading: 'lazy' })))
        : h('p', { class: 'muted' }, 'No photo.'),
      h('div', { class: 'line' }, note, h('button', { class: 'link', onclick: () => picker.click() }, 'Add photo'), picker));
  }

  function editor(receipt: Receipt, items: Item[], images: ImageRef[], ref: RefData): HTMLElement {
    // A kind missing from GET /kinds would mean the server and its own Kinds.h disagree; the
    // fallback shows every control and leaves the server to reject what doesn't fit.
    const rulesOf = (kind: Kind): KindRules => ref.kinds.find((k) => k.name === kind) ??
      { name: kind, canonical_direction: null, allows_tax_deductible: true, uses_income_categories: false };
    const draft: ReceiptDraft = {
      kind: receipt.kind,
      direction: receipt.direction,
      merchant: receipt.merchant ?? '',
      date: receipt.purchase_date ?? '',
      total: centsText(receipt.total_cents),
      currency: receipt.currency,
      fxRate: receipt.fx_rate_to_aud?.toString() ?? '',
      paymentMethodId: receipt.payment_method_id,
      taxDeductible: receipt.tax_deductible,
      note: receipt.note ?? '',
      identifiers: receipt.identifiers.map((identifier) => ({ ...identifier })),
    };

    let nextKey = 1;
    let rows: DraftItem[] = items.map((item) => ({
      key: nextKey++,
      saved: item,
      name: item.name ?? '',
      amount: centsText(item.amount_cents),
      quantity: item.quantity?.toString() ?? '',
      categoryId: item.category_id,
      tagIds: [...item.tag_ids],
      targetKeys: [],
      foreignTargets: [],
      deleted: false,
    }));
    const keyOfId = new Map(rows.flatMap((row) => (row.saved ? [[row.saved.id, row.key] as const] : [])));
    for (const row of rows) {
      for (const target of row.saved?.targets ?? []) {
        const key = keyOfId.get(target.id);
        if (key) row.targetKeys.push(key);
        else row.foreignTargets.push(target);
      }
    }
    const live = (): DraftItem[] => rows.filter((row) => !row.deleted);
    // The row's targets on this receipt. A deleted one keeps its key, so that undoing brings the link back.
    const liveTargets = (row: DraftItem): DraftItem[] => live().filter((other) => row.targetKeys.includes(other.key));

    const fields = h('div', { class: 'stack' });
    const scanDiff = h('div', { class: 'card stack warn-card', hidden: true });
    const itemList = h('ul', { class: 'items' });
    const sum = h('p', { class: 'small', role: 'status' });
    const status = h('p', { class: 'muted small', role: 'status' });

    const draftCurrency = (): string => draft.currency.trim().toUpperCase();

    // ---- receipt fields ----

    function input(value: string, onInput: (v: string) => void, props: Record<string, unknown> = {}): HTMLInputElement {
      const el = h('input', { value, ...props });
      el.addEventListener('input', () => { onInput(el.value); updateSum(); });
      return el;
    }

    function select<T>(options: [T, string][], value: T, onChange: (v: T) => void): HTMLSelectElement {
      const el = h('select', {}, options.map(([v, label], i) => h('option', { value: i, selected: v === value }, label)));
      el.addEventListener('change', () => onChange(options[el.selectedIndex]![0]));
      return el;
    }

    function renderFields(): void {
      const rules = rulesOf(draft.kind);
      const income = draft.kind === 'income';
      const kindSelect = select(ref.kinds.map((k): [Kind, string] => [k.name, k.name]), draft.kind, (kind) => {
        const sideChanged = rulesOf(kind).uses_income_categories !== rules.uses_income_categories;
        draft.kind = kind;
        draft.direction = rulesOf(kind).canonical_direction ?? draft.direction;
        if (sideChanged) for (const row of rows) row.categoryId = null;
        renderFields();
        renderItems();
      });
      const payment = select<number | null>(
        [[null, 'Not set'], ...ref.paymentMethods.map((m): [number, string] => [m.id, m.name])],
        draft.paymentMethodId, (v) => (draft.paymentMethodId = v));
      const tax = h('input', { type: 'checkbox', checked: draft.taxDeductible });
      tax.addEventListener('change', () => (draft.taxDeductible = tax.checked));
      const note = h('textarea', { rows: 2 });
      note.value = draft.note;
      note.addEventListener('input', () => (draft.note = note.value));
      const isAud = (): boolean => draft.currency.trim().toUpperCase() === 'AUD';
      const fxRate = h('label', { hidden: isAud() }, 'AUD per 1 unit (optional)',
        input(draft.fxRate, (v) => (draft.fxRate = v), { inputmode: 'decimal' }));
      const currency = input(draft.currency, (v) => {
        draft.currency = v;
        fxRate.hidden = isAud();
      }, { maxlength: 3, autocapitalize: 'characters', class: 'currency' });

      fields.replaceChildren(
        h('div', { class: 'row' },
          h('label', {}, 'Kind', kindSelect),
          rules.canonical_direction === null && h('label', {}, 'Direction',
            select<'inflow' | 'outflow'>([['outflow', 'Money out'], ['inflow', 'Money in']], draft.direction,
              (v) => (draft.direction = v)))),
        h('label', {}, income ? 'Employer' : 'Merchant',
          input(draft.merchant, (v) => (draft.merchant = v), { autocomplete: 'off' }),
          receipt.store_name_raw && receipt.store_name_raw !== draft.merchant &&
            h('span', { class: 'muted small' }, `Printed as “${receipt.store_name_raw}”`)),
        h('div', { class: 'row' },
          h('label', {}, income ? 'Pay date' : 'Date', input(draft.date, (v) => (draft.date = v), { type: 'date' })),
          h('label', {}, income ? 'Net pay' : 'Total',
            input(draft.total, (v) => (draft.total = v), { inputmode: 'decimal', class: 'money' })),
          h('label', {}, 'Currency', currency)),
        fxRate,
        h('div', { class: 'row' },
          h('label', {}, 'Paid with', payment),
          rules.allows_tax_deductible && h('label', { class: 'check' }, tax, 'Tax deductible')),
        h('label', {}, 'Note', note),
        identifierFields());
      renderScanDiff();
    }

    // The printed numbers that duplicate matching will compare. Optional: a blank one is dropped.
    function identifierFields(): HTMLElement {
      const list = h('div', { class: 'stack' });
      const render = (): void => list.replaceChildren(...draft.identifiers.map((identifier) => {
        const name = identifier.label ?? 'Document number';
        return h('div', { class: 'identifier' },
          h('label', {}, name,
            input(identifier.value, (v) => (identifier.value = v), { autocomplete: 'off', maxlength: 100 })),
          h('button', { type: 'button', class: 'link danger', 'aria-label': `Remove ${name}`, onclick: () => {
            draft.identifiers = draft.identifiers.filter((other) => other !== identifier);
            render();
          } }, 'Remove'));
      }));
      render();
      return h('div', { class: 'stack' },
        h('div', { class: 'line' },
          h('span', { class: 'muted small' }, 'Document numbers, used to spot duplicates'),
          h('button', { type: 'button', class: 'link', onclick: () => {
            draft.identifiers.push({ label: null, value: '' });
            render();
            list.querySelector<HTMLInputElement>('.identifier:last-child input')?.focus();
          } }, 'Add number')),
        list);
    }

    // Shows each field where the photo contradicts what was recorded, with a button that takes the
    // scan's value. A line goes away once the form holds that value.
    function renderScanDiff(): void {
      const diff = receipt.scan_diff ?? {};
      const income = draft.kind === 'income';
      const currency = draft.currency.trim().toUpperCase();
      const lines: { label: string; recorded: string; scanned: string; use: () => void; also?: string }[] = [];
      const { total_cents: total, currency: scannedCurrency, purchase_date: date, merchant } = diff;
      if (total !== undefined && scannedCurrency !== undefined) {
        const recorded = parseCents(draft.total);
        if (recorded !== total || scannedCurrency !== currency) {
          lines.push({
            label: income ? 'Net pay' : 'Total',
            recorded: recorded === null ? draft.total : formatMoney(recorded, currency || 'AUD'),
            scanned: formatMoney(total, scannedCurrency),
            use: () => {
              draft.total = centsText(total);
              draft.currency = scannedCurrency;
              useScannedItems(diff.items ?? []);
            },
            also: itemEffect(diff.items ?? []),
          });
        }
      }
      if (date !== undefined && date !== draft.date) {
        lines.push({ label: income ? 'Pay date' : 'Date', recorded: draft.date, scanned: date,
                     use: () => (draft.date = date) });
      }
      if (merchant !== undefined && merchant !== draft.merchant.trim()) {
        lines.push({ label: income ? 'Employer' : 'Merchant', recorded: draft.merchant, scanned: merchant,
                     use: () => (draft.merchant = merchant) });
      }
      scanDiff.hidden = lines.length === 0;
      scanDiff.replaceChildren(
        h('h2', {}, 'The photo doesn’t match what you recorded'),
        ...lines.map((line) => h('div', { class: 'line' },
          h('span', {}, h('strong', {}, `${line.label}: `),
            `you recorded ${line.recorded || 'nothing'}, the scan says ${line.scanned}${line.also ?? ''}`),
          h('button', { type: 'button', class: 'link', 'aria-label': `Use the scanned ${line.label.toLowerCase()}`,
                        onclick: () => { line.use(); renderFields(); updateSum(); } }, 'Use scanned'))),
        h('p', { class: 'muted small' }, 'To keep what you recorded, mark the receipt reviewed as it is.'));
    }

    // ---- items ----

    // Pairs each scanned item with the row of the same name, ignoring case and spacing. Only exact
    // names, because pairing the wrong two would quietly change the wrong amount.
    function pairItems(scanned: ScannedItem[]): [ScannedItem, DraftItem | undefined][] {
      const plain = (name: string | null): string => (name ?? '').trim().replace(/\s+/g, ' ').toLowerCase();
      const free = live();
      return scanned.map((item) => {
        const at = plain(item.name) ? free.findIndex((row) => plain(row.name) === plain(item.name)) : -1;
        return [item, at < 0 ? undefined : free.splice(at, 1)[0]];
      });
    }

    // What taking the scanned total does to the items, for the text next to its button.
    function itemEffect(scanned: ScannedItem[]): string {
      const pairs = pairItems(scanned);
      const added = pairs.filter(([, row]) => !row).length;
      const changed = pairs.filter(([item, row]) => row && parseCents(row.amount) !== item.amount_cents).length;
      const items = (n: number): string => `${n} item${n === 1 ? '' : 's'}`;
      const parts = [changed && `changes ${items(changed)}`, added && `adds ${items(added)}`].filter(Boolean);
      return parts.length ? `. Using it also ${parts.join(' and ')}` : '';
    }

    // A row with a scanned item's name takes its amount and keeps the rest; other scanned items are
    // added; rows the scan doesn't have stay, since a photo may show only part of the receipt.
    function useScannedItems(scanned: ScannedItem[]): void {
      const income = rulesOf(draft.kind).uses_income_categories;
      for (const [item, row] of pairItems(scanned)) {
        const quantity = item.quantity?.toString();
        if (row) {
          row.amount = centsText(item.amount_cents);
          row.quantity = quantity ?? row.quantity;
          continue;
        }
        const category = ref.categories.find((c) => c.id === item.category_id && c.is_income === income);
        rows.push({ key: nextKey++, saved: null, name: item.name ?? '', amount: centsText(item.amount_cents),
                    quantity: quantity ?? '', categoryId: category?.id ?? null,
                    tagIds: item.tag_ids.filter((id) => ref.tags.some((tag) => tag.id === id)),
                    targetKeys: [], foreignTargets: [], deleted: false });
      }
      renderItems();
    }

    const targetIds = (row: DraftItem): string =>
      JSON.stringify([...liveTargets(row).map((other) => other.saved?.id ?? 0),
                      ...row.foreignTargets.map((target) => target.id)].sort((a, b) => a - b));

    // What saving would do to a row, or null for nothing.
    function changeOf(row: DraftItem): { label: string; tone: string } | null {
      if (row.deleted) return { label: 'Deleted', tone: 'bad' };
      if (!row.saved) return { label: 'New', tone: 'ok' };
      const cents = parseCents(row.amount);
      if (cents !== row.saved.amount_cents) {
        return { label: `Modified, was ${formatMoney(row.saved.amount_cents, receipt.currency)}`, tone: 'todo' };
      }
      let same = false; // a quantity that can't be read is a change too; saving reports it
      try {
        same = Object.keys(itemChanges(row)).length === 0 &&
          targetIds(row) === JSON.stringify(row.saved.target_item_ids);
      } catch { /* not the same */ }
      return same ? null : { label: 'Modified', tone: 'todo' };
    }

    function renderMarker(row: DraftItem, marker: HTMLElement): void {
      const change = changeOf(row);
      marker.hidden = change === null;
      marker.className = `badge small ${change?.tone ?? ''}`;
      marker.textContent = change?.label ?? '';
    }

    function categoryOptions(row: DraftItem): [number | null, string][] {
      const income = rulesOf(draft.kind).uses_income_categories;
      const fitting = ref.categories.filter((c) => c.is_income === income || c.id === row.categoryId);
      fitting.sort((a, b) => a.name.localeCompare(b.name));
      return [[null, 'Uncategorized'], ...fitting.map((c): [number, string] => [c.id, c.name])];
    }

    // Opens the other receipt at that item, in a new tab so that unsaved edits here survive.
    const linkTo = (other: LinkedItem): HTMLElement =>
      h('a', { href: `#/receipts/${other.receipt_id}?item=${other.id}`, target: '_blank' }, describeTarget(other));

    const linkToRow = (other: DraftItem): HTMLElement =>
      h('button', { type: 'button', class: 'link inline', onclick: () => showItem(itemList.children[rows.indexOf(other)]) },
        other.name || 'an item');

    const commaSeparated = (parts: HTMLElement[]): (string | HTMLElement)[] =>
      parts.flatMap((part, i) => (i ? [', ', part] : [part]));

    function targetLabel(row: DraftItem): HTMLElement | false {
      const links = [...liveTargets(row).map(linkToRow), ...row.foreignTargets.map(linkTo)];
      return links.length > 0 && h('p', { class: 'muted small' }, 'For: ', commaSeparated(links));
    }

    // The reverse of targetLabel, read-only: the items that are for this one. A link is edited on the
    // item that is for the other.
    function targetedByLabels(row: DraftItem): HTMLElement[] {
      const here = live().filter((other) => other.targetKeys.includes(row.key));
      const elsewhere = (row.saved?.targeted_by ?? []).filter((other) => other.receipt_id !== id);
      return [
        ...(here.length ? [h('p', { class: 'muted small' }, 'Linked from: ', commaSeparated(here.map(linkToRow)))] : []),
        ...elsewhere.map((other) => h('p', { class: 'muted small' }, `${capitalized(other.kind)}: `, linkTo(other),
          ` · ${formatMoney(other.amount_cents, other.currency)}`)),
      ];
    }

    function itemRow(row: DraftItem): HTMLLIElement {
      const marker = h('span', {});
      renderMarker(row, marker);
      if (row.deleted) {
        return h('li', { class: 'item' },
          h('div', { class: 'line' }, marker,
            h('s', { class: 'muted' }, `${row.name || 'Unnamed'} ${row.amount}`),
            h('button', { class: 'link', type: 'button', 'aria-label': `Undo deleting ${row.name || 'the item'}`,
                          onclick: () => { row.deleted = false; renderItems(); } }, 'Undo')));
      }
      const name = input(row.name, (v) => (row.name = v), { placeholder: 'Item', 'aria-label': 'Item name' });
      const amount = input(row.amount, (v) => (row.amount = v),
        { inputmode: 'decimal', class: 'money', 'aria-label': 'Amount' });
      // The amount stays what was charged: a changed quantity doesn't change it.
      const quantity = input(row.quantity, (v) => (row.quantity = v),
        { inputmode: 'decimal', class: 'quantity', placeholder: 'Qty', 'aria-label': 'Quantity' });
      const category = select(categoryOptions(row), row.categoryId, (v) => (row.categoryId = v));
      category.setAttribute('aria-label', 'Category');
      const tags = ref.tags.length > 0 && h('details', {},
        h('summary', { class: 'small muted' }, row.tagIds.length ? `Tags (${row.tagIds.length})` : 'Tags'),
        ref.tags.map((tag) => {
          const box = h('input', { type: 'checkbox', checked: row.tagIds.includes(tag.id) });
          box.addEventListener('change', () => {
            row.tagIds = box.checked ? [...row.tagIds, tag.id] : row.tagIds.filter((t) => t !== tag.id);
          });
          return h('label', { class: 'check' }, box, tag.name);
        }));
      const li = h('li', { class: 'item', 'data-item': row.saved?.id },
        marker,
        h('div', { class: 'row' }, quantity, h('span', { class: 'muted', 'aria-hidden': 'true' }, '×'), name, amount),
        h('div', { class: 'row' },
          category,
          h('button', { class: 'link', type: 'button', onclick: () => pickTargets(row) }, 'For…'),
          h('button', { class: 'link danger', type: 'button', 'aria-label': 'Remove item', onclick: () => removeRow(row) },
            'Remove')),
        targetLabel(row),
        targetedByLabels(row),
        tags);
      for (const event of ['input', 'change']) li.addEventListener(event, () => renderMarker(row, marker));
      return li;
    }

    function renderItems(): void {
      itemList.replaceChildren(...rows.map(itemRow));
      if (!rows.length) itemList.replaceChildren(h('li', { class: 'muted small' }, 'No items.'));
      updateSum();
    }

    function removeRow(row: DraftItem): void {
      if (row.saved) row.deleted = true;
      else rows = rows.filter((r) => r !== row);
      renderItems();
    }

    function addRow(): void {
      rows.push({ key: nextKey++, saved: null, name: '', amount: '', quantity: '', categoryId: null, tagIds: [],
                  targetKeys: [], foreignTargets: [], deleted: false });
      renderItems();
      itemList.querySelector<HTMLInputElement>('li:last-child input')?.focus();
    }

    // The attribution picker (spec Item attribution): this receipt's own items, then items on other
    // reviewed receipts, which lead for a refund or reimbursement. A target has a positive amount and
    // no targets of its own, and an item that is a target can't have targets.
    function pickTargets(row: DraftItem): void {
      const dialog = h('dialog', { class: 'dialog' });
      const done = (): void => { dialog.close(); dialog.remove(); };
      const isTarget = live().some((other) => other.targetKeys.includes(row.key));
      const candidates = live().filter((other) => other !== row && (parseCents(other.amount) ?? 0) > 0 &&
                                                  liveTargets(other).length === 0 && other.foreignTargets.length === 0);
      const boxes = candidates.map((other) => [other, h('input', { type: 'checkbox', checked: row.targetKeys.includes(other.key) })] as const);
      const paysBack = draft.kind === 'refund' || draft.kind === 'reimbursement';
      const others = isTarget ? null
        : otherReceiptsPicker({ receiptId: id, merchant: draft.merchant, currency: draftCurrency(), initial: row.foreignTargets });
      dialog.append(
        h('h2', {}, `What was “${row.name || 'this item'}” for?`),
        isTarget
          ? h('p', {}, 'Another item is attributed to this one, so this one can’t be attributed to others.')
          : h('div', { class: 'stack' },
              h('p', { class: 'muted small' },
                'Pick the items this charge, discount or payment was for. Insights shares its amount across them, ' +
                'in their categories and months.'),
              others && h('details', { open: paysBack || row.foreignTargets.length > 0 },
                h('summary', {}, 'Items on other receipts'), others.element),
              h('h3', {}, 'Items on this receipt'),
              candidates.length
                ? boxes.map(([other, box]) => h('label', { class: 'check' }, box,
                    `${other.name || 'Unnamed'} (${formatMoney(parseCents(other.amount) ?? 0, draft.currency)})`))
                : h('p', { class: 'muted' }, 'No other item on this receipt can be picked.'),
              boxes.length > 1 && h('button', { type: 'button', class: 'link',
                                                onclick: () => boxes.forEach(([, box]) => (box.checked = true)) },
                'Select all')),
        h('div', { class: 'actions' },
          h('button', { type: 'button', onclick: done }, 'Cancel'),
          !isTarget && h('button', { type: 'button', class: 'primary', onclick: () => {
            row.targetKeys = boxes.filter(([, box]) => box.checked).map(([other]) => other.key);
            row.foreignTargets = others?.chosen() ?? [];
            if (paysBack) row.categoryId ??= sharedCategory(row.foreignTargets);
            done();
            renderItems();
          } }, 'Done')));
      document.body.append(dialog);
      dialog.showModal();
    }

    // The category that all the targets have, if it fits this receipt's kind. Money paid back then
    // nets against what it was spent on, in the breakdown by each item's own category too.
    function sharedCategory(targets: LinkedItem[]): number | null {
      const ids = new Set(targets.map((target) => target.category_id));
      const [only] = ids;
      const category = ids.size === 1 ? ref.categories.find((c) => c.id === only) : undefined;
      return category?.is_income === rulesOf(draft.kind).uses_income_categories ? category.id : null;
    }

    function updateSum(): void {
      const total = parseCents(draft.total);
      const amounts = live().map((row) => parseCents(row.amount));
      if (total === null || amounts.some((a) => a === null) || !amounts.length) {
        sum.textContent = '';
        return;
      }
      const itemsTotal = amounts.reduce<number>((a, b) => a + (b ?? 0), 0);
      const currency = draft.currency.trim().toUpperCase() || 'AUD';
      const off = itemsTotal !== total;
      sum.className = `small ${off ? 'warn' : 'muted'}`;
      sum.textContent = off
        ? `Items add up to ${formatMoney(itemsTotal, currency)}, but the total is ${formatMoney(total, currency)} ` +
          `(${formatMoney(itemsTotal - total, currency)} out).`
        : `Items add up to the total.`;
    }

    // ---- saving ----

    function amountOf(text: string, what: string): number {
      const cents = parseCents(text);
      if (cents === null) throw new Error(`${what} is not an amount: “${text}”.`);
      return cents;
    }

    // null for an empty field: most receipts don't print a quantity.
    function quantityOf(row: DraftItem): number | null {
      const text = row.quantity.trim();
      if (text === '') return null;
      const quantity = Number(text);
      if (!Number.isFinite(quantity) || quantity <= 0) {
        throw new Error(`The quantity of “${row.name || 'an item'}” is not a number above 0: “${text}”.`);
      }
      return quantity;
    }

    function receiptChanges(): Record<string, unknown> {
      const changes: Record<string, unknown> = {};
      const set = (key: string, value: unknown, was: unknown): void => { if (value !== was) changes[key] = value; };
      const currency = draft.currency.trim().toUpperCase();
      const fx = currency === 'AUD' || draft.fxRate.trim() === '' ? null : Number(draft.fxRate);
      if (fx !== null && !(fx > 0)) throw new Error('The AUD rate must be a positive number.');
      set('kind', draft.kind, receipt.kind);
      if (rulesOf(draft.kind).canonical_direction === null) set('direction', draft.direction, receipt.direction);
      set('merchant', draft.merchant.trim() || null, receipt.merchant);
      set('purchase_date', draft.date || null, receipt.purchase_date);
      set('total_cents', amountOf(draft.total, 'The total'), receipt.total_cents);
      set('currency', currency, receipt.currency);
      set('fx_rate_to_aud', fx, receipt.fx_rate_to_aud);
      set('payment_method_id', draft.paymentMethodId, receipt.payment_method_id);
      set('tax_deductible', rulesOf(draft.kind).allows_tax_deductible && draft.taxDeductible, receipt.tax_deductible);
      set('note', draft.note.trim() || null, receipt.note);
      const identifiers = draft.identifiers.map(({ label, value }) => ({ label, value: value.trim() }))
        .filter(({ value }) => value);
      if (JSON.stringify(identifiers) !== JSON.stringify(receipt.identifiers)) changes.identifiers = identifiers;
      return changes;
    }

    function itemChanges(row: DraftItem): Record<string, unknown> {
      const next: Record<string, unknown> = {
        name: row.name.trim() || null,
        amount_cents: amountOf(row.amount, `The amount of “${row.name || 'an item'}”`),
        quantity: quantityOf(row),
        category_id: row.categoryId,
        tag_ids: [...row.tagIds].sort((a, b) => a - b),
      };
      if (!row.saved) return next;
      const was: Record<string, unknown> = {
        name: row.saved.name, amount_cents: row.saved.amount_cents, quantity: row.saved.quantity,
        category_id: row.saved.category_id, tag_ids: [...row.saved.tag_ids].sort((a, b) => a - b),
      };
      return Object.fromEntries(Object.entries(next).filter(([key, value]) =>
        JSON.stringify(value) !== JSON.stringify(was[key])));
    }

    // The server refuses a link between receipts in two currencies. Checked before anything is saved.
    function requireSameCurrencyTargets(): void {
      const currency = draftCurrency();
      for (const row of live()) {
        const other = row.foreignTargets.find((target) => target.currency !== currency);
        if (other) {
          throw new Error(`“${row.name || 'An item'}” is linked to ${describeTarget(other)}, which is in ` +
            `${other.currency}, but this receipt is in ${currency}. Remove the link under “For…” first.`);
        }
      }
    }

    // The server's copy of a row that save() has already written. Throws, and save() shows the
    // message, if the row has none, rather than sending "null" as an item id.
    function savedOf(row: DraftItem): Item {
      if (!row.saved) throw new Error('An item was not saved. Reload the receipt and try again.');
      return row.saved;
    }

    // Saves in an order the server's rules accept: the receipt first (a kind change decides which
    // categories fit), then deletions, new rows, field edits, and last the targets, which may
    // name rows that only now have ids. Rows whose targets are cleared go before rows that gain
    // them, so an item can stop having targets before it becomes one. A currency change is the
    // exception: the links it would make invalid have to go before the receipt is saved. `then` runs
    // once everything is saved; if it throws, the form stays as it is and shows the message.
    async function save(then: () => Promise<void>): Promise<void> {
      requireSameCurrencyTargets();
      const receiptBody = receiptChanges();
      const itemBodies = new Map(live().map((row) => [row, itemChanges(row)]));
      setBusy(true, 'Saving…');
      try {
        if ('currency' in receiptBody) {
          for (const row of rows) {
            if (!row.saved) continue;
            const kept = row.saved.targets.filter((t) => t.receipt_id === id || t.currency === draftCurrency());
            if (kept.length === row.saved.targets.length) continue;
            row.saved = await api<Item>(`/receipts/${id}/items/${row.saved.id}`,
              { method: 'PATCH', json: { target_item_ids: kept.map((t) => t.id) } });
          }
        }
        if (Object.keys(receiptBody).length) {
          await api(`/receipts/${id}`, { method: 'PATCH', json: receiptBody });
        }
        for (const row of rows) {
          if (row.deleted && row.saved) await api(`/receipts/${id}/items/${row.saved.id}`, { method: 'DELETE' });
        }
        rows = live();
        for (const [row, changes] of itemBodies) {
          if (!row.saved) {
            row.saved = await api<Item>(`/receipts/${id}/items`, { method: 'POST', json: changes });
          } else if (Object.keys(changes).length) {
            row.saved = await api<Item>(`/receipts/${id}/items/${row.saved.id}`, { method: 'PATCH', json: changes });
          }
        }
        const wanted = (row: DraftItem): number[] =>
          [...liveTargets(row).map((other) => savedOf(other).id), ...row.foreignTargets.map((target) => target.id)].sort((a, b) => a - b);
        const changed = rows.filter((row) =>
          JSON.stringify(wanted(row)) !== JSON.stringify(savedOf(row).target_item_ids));
        changed.sort((a, b) => wanted(a).length - wanted(b).length);
        for (const row of changed) {
          row.saved = await api<Item>(`/receipts/${id}/items/${savedOf(row).id}`,
            { method: 'PATCH', json: { target_item_ids: wanted(row) } });
        }
        await then();
      } catch (e) {
        // Whatever was saved before the failure stays saved; reloading would lose the rest of the
        // user's edits, so keep the form as it is.
        setBusy(false, '');
        error.textContent = messageOf(e);
      }
    }

    async function markReviewed(): Promise<void> {
      await api(`/receipts/${id}`, { method: 'PATCH', json: { reviewed: true } });
      if (stopped) return;
      dropGuard();
      onReviewed();
    }

    async function merge(targetId: number, sourceId: number): Promise<void> {
      await api(`/receipts/${targetId}/merge-from`, { method: 'POST', json: { source_id: sourceId } });
      if (targetId === id) return load();
      if (stopped) return;
      dropGuard();
      onMerged(targetId);
    }

    async function remove(): Promise<void> {
      if (!confirm('Delete this receipt, its photos and its items? This can’t be undone.')) return;
      setBusy(true, 'Deleting…');
      try {
        await api(`/receipts/${id}`, { method: 'DELETE' });
        if (stopped) return;
        dropGuard();
        onDeleted();
      } catch (e) {
        setBusy(false, '');
        error.textContent = messageOf(e);
      }
    }

    async function retry(): Promise<void> {
      if (!mayDiscard()) return;
      try {
        await api(`/receipts/${id}/retry-scan`, { method: 'POST' });
        void load();
      } catch (e) {
        error.textContent = messageOf(e);
      }
    }

    const confirmed = receipt.is_confirmed && !receipt.needs_review;
    const buttons = [
      h('button', { type: 'button', class: 'link danger', onclick: remove }, 'Delete'),
      h('button', { type: 'button', onclick: () => save(load).catch((e) => (error.textContent = messageOf(e))) },
        'Save'),
      !confirmed && h('button', { type: 'button', class: 'primary',
                                  onclick: () => save(markReviewed).catch((e) => (error.textContent = messageOf(e))) },
        'Save and mark reviewed'),
    ].filter((b): b is HTMLButtonElement => b !== false);

    // While a save runs, the fields and items can't change: save() works from the rows as they
    // were when it started.
    function setBusy(busy: boolean, text: string): void {
      for (const button of buttons) button.disabled = busy;
      fields.inert = busy;
      scanDiff.inert = busy;
      if (matches) matches.inert = busy;
      itemsCard.inert = busy;
      status.textContent = text;
    }

    const showsMatches = receipt.needs_review || suggest !== undefined;
    const matches = showsMatches && matchPanel(receipt, {
      suggest,
      keptApart,
      merge: (targetId, sourceId) => {
        save(() => merge(targetId, sourceId)).catch((e) => (error.textContent = messageOf(e)));
      },
      discard: remove,
    });
    fields.addEventListener('input', renderScanDiff);
    renderFields();
    renderItems();
    const snapshot = (): string => JSON.stringify([draft, rows.map(({ saved, ...edits }) => edits)]);
    const before = snapshot();
    guardChanges(() => snapshot() !== before);
    const state = statusOf(receipt);
    const itemsCard = h('div', { class: 'card stack' },
      h('div', { class: 'line' }, h('h2', {}, 'Items'),
        h('button', { type: 'button', class: 'link', onclick: addRow }, 'Add item')),
      itemList,
      sum);
    return h('div', { class: 'review' },
      photos(images),
      h('form', { class: 'stack', onsubmit: (e: Event) => e.preventDefault() },
        h('div', { class: 'line' },
          h('h1', {}, receipt.merchant || receipt.store_name_raw || 'Receipt'),
          h('span', { class: `badge ${state.tone}` }, state.label)),
        receipt.scan_state === 'scan_failed' && h('div', { class: 'card warn-card' },
          h('p', {}, 'The scan failed. Enter the details from the photo yourself, or try the scan again.'),
          h('button', { type: 'button', onclick: retry }, 'Retry scan')),
        matches,
        scanDiff,
        h('div', { class: 'card' }, fields),
        itemsCard,
        receipt.is_confirmed && receipt.source !== 'recurring' && receipt.kind !== 'refund' &&
          receipt.kind !== 'reimbursement' &&
          h('a', { class: 'small', href: `#/recurring/new?from=${id}` }, 'Make this recurring, or pay it off in instalments'),
        h('div', { class: 'actions-bar' }, status, ...buttons)));
  }

  void load();
  return () => {
    stopped = true;
    clearTimeout(timer);
  };
}
