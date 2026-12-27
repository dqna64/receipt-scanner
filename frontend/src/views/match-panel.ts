import { api } from '../api';
import { formatMoney, h, messageOf } from '../dom';
import type { Receipt, ReceiptMatch } from '../types';

export interface MatchOptions {
  suggest: number | undefined; // a receipt to list first, whether or not it matches
  keptApart: Set<number>; // receipts the user chose "Keep both" for: not listed
  // Saves the form's edits, then merges `sourceId` into `targetId` and shows the target.
  merge: (targetId: number, sourceId: number) => void;
  // Deletes the receipt under review, after a confirmation.
  discard: () => void;
}

// The receipts that may be the same transaction as `receipt` (spec Dedupe), each with its photos
// and what can be done about it. The likely action is highlighted; nothing happens without a click.
// "Keep both" only adds the match to `keptApart`. The panel stays hidden while it has none.
export function matchPanel(receipt: Receipt, { suggest, keptApart, merge, discard }: MatchOptions): HTMLElement {
  const panel = h('div', { class: 'stack', hidden: true });

  function card(match: ReceiptMatch): HTMLElement {
    const other = match.receipt;
    const element = h('div', { class: 'card stack match' },
      h('h2', {}, titleOf(match)),
      h('div', { class: 'line' },
        h('a', { href: `#/receipts/${other.id}`, target: '_blank' },
          other.merchant || other.store_name_raw || 'Unknown merchant'),
        h('span', { class: 'amount' }, formatMoney(other.total_cents, other.currency))),
      h('p', { class: 'muted small' }, [
        other.purchase_date ?? 'No date',
        other.is_confirmed ? 'reviewed' : 'not reviewed yet',
        match.shared_identifier && `both show number ${match.shared_identifier}`,
      ].filter(Boolean).join(' · ')),
      match.image_ids.length > 0 && h('div', { class: 'match-photos' }, match.image_ids.map((imageId) =>
        h('a', { href: `/api/v1/images/${imageId}`, target: '_blank' },
          h('img', { src: `/api/v1/images/${imageId}`, alt: 'Photo on the other receipt' })))),
      h('div', { class: 'actions' }, buttons(match, () => {
        keptApart.add(other.id);
        element.remove();
        panel.hidden = panel.childElementCount === 0;
      })));
    return element;
  }

  // Photos on both sides usually mean that one is a repeat, so this one can go; merging is there for
  // two photos that each show a part of one receipt. If the other has no photo, or the user asked to
  // combine the two, merging is the likely action.
  function buttons(match: ReceiptMatch, dismiss: () => void): (HTMLElement | false)[] {
    const other = match.receipt;
    const repeat = match.image_ids.length > 0 && !match.suggested;
    const likely = match.similar_total || match.suggested;
    const primary = (on: boolean): string => (on ? 'primary' : '');
    const mergeButton = (label: string, target: number, source: number): HTMLElement =>
      h('button', { type: 'button', class: primary(likely && !repeat), onclick: () => merge(target, source) }, label);
    return [
      h('button', { type: 'button', class: primary(!likely), onclick: dismiss }, 'Keep both'),
      repeat && !receipt.reviewed_at &&
        h('button', { type: 'button', class: primary(likely), onclick: discard }, 'Discard this one'),
      // The merged-in receipt is deleted, so it has to be one that nobody has reviewed.
      !receipt.reviewed_at && mergeButton('Merge this into it', other.id, receipt.id),
      !!receipt.reviewed_at && !other.reviewed_at && mergeButton('Merge it into this one', receipt.id, other.id),
      !!receipt.reviewed_at && !!other.reviewed_at &&
        h('span', { class: 'muted small' }, 'Both are reviewed, so they can’t be merged. Delete one instead.'),
    ];
  }

  const query: Record<string, number> = suggest === undefined ? {} : { suggest };
  api<ReceiptMatch[]>(`/receipts/${receipt.id}/matches`, { query }).then((matches) => {
    const shown = matches.filter((match) => !keptApart.has(match.receipt.id));
    panel.replaceChildren(...shown.map(card));
    panel.hidden = shown.length === 0;
  }).catch((e) => {
    panel.replaceChildren(h('p', { class: 'error' }, `Couldn’t check for duplicates: ${messageOf(e)}`));
    panel.hidden = false;
  });
  return panel;
}

function titleOf(match: ReceiptMatch): string {
  if (match.shared_identifier && !match.similar_total) return 'Same number, different amount';
  if (match.suggested) return 'Merge with this receipt?';
  return match.image_ids.length > 0 ? 'Possible duplicate' : 'Matches a recorded transaction';
}
