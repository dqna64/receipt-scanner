// Shapes of the API's JSON responses that the views read (src/controllers/*Controller.cpp).

export type ScanState = 'idle' | 'uploaded' | 'scanning' | 'scan_failed';
export type Kind = 'purchase' | 'refund' | 'reimbursement' | 'income' | 'transfer';

// GET /receipts and GET /receipts/:id (ReceiptController toJson).
export interface Receipt {
  id: number;
  store_name_raw: string | null;
  merchant: string | null;
  purchase_date: string | null;
  total_cents: number;
  direction: 'inflow' | 'outflow';
  currency: string;
  kind: Kind;
  scan_state: ScanState;
  tax_deductible: boolean;
  note: string | null;
  source: string;
  payment_method_id: number | null;
  fx_rate_to_aud: number | null;
  aud_equivalent_cents: number | null;
  proposed_at: string | null;
  reviewed_at: string | null;
  needs_review: boolean;
  is_confirmed: boolean;
  scan_diff: ScanDiff | null;
  identifiers: Identifier[];
  linked_receipts: LinkedReceipt[];
  created_at: string;
  updated_at: string;
}

// Another transaction with an item linked to one of this one's.
export interface LinkedReceipt {
  id: number;
  merchant: string | null;
  kind: Kind;
  purchase_date: string | null;
  total_cents: number;
  currency: string;
  is_target: boolean; // this one was for that one, such as a repayment for a dinner; else the reverse
}

// A printed number that identifies the transaction (invoice, receipt, order no.), and its label.
export interface Identifier {
  label: string | null;
  value: string;
}

// GET /receipts/:id/matches: another receipt that may be the same transaction, the likeliest first.
export interface ReceiptMatch {
  receipt: Receipt;
  image_ids: number[]; // empty: a recorded transaction with no document yet
  shared_identifier: string | null; // the document number both have
  similar_total: boolean;
  suggested: boolean; // listed because ?suggest= named it
}

// What a newly added photo, or a receipt merged into this one, contradicts: its value for each such
// field. total_cents and currency come together; absent fields match.
export interface ScanDiff {
  total_cents?: number;
  currency?: string;
  purchase_date?: string;
  merchant?: string;
  items?: ScannedItem[]; // only with a total, and not if the receipt took the scan's items itself
}

export interface ScannedItem {
  name: string | null;
  quantity: number | null;
  amount_cents: number;
  category_id: number | null;
  tag_ids: number[];
}

// The body of every non-2xx response; a duplicate_image 409 also names the existing image.
export interface ErrorBody {
  error?: {
    code?: string;
    message?: string;
    duplicate_of?: { receipt_id: number; image_id: number };
  };
}

export interface ScannerNotes {
  scanner_notes: string;
}

// The item at the other end of a link, with what names it: its receipt's kind, merchant and date.
export interface LinkedItem {
  id: number;
  receipt_id: number;
  name: string | null;
  amount_cents: number;
  category_id: number | null;
  merchant: string | null;
  purchase_date: string | null;
  currency: string;
  kind: Kind;
}

// GET /receipts/:id/items (ItemController toJson). Amounts are signed integer cents.
export interface Item {
  id: number;
  receipt_id: number;
  name: string | null;
  quantity: number | null;
  unit_price_cents: number | null;
  amount_cents: number;
  category_id: number | null;
  tag_ids: number[];
  target_item_ids: number[]; // the items this one was incurred for, ascending; what a PATCH sends
  targets: LinkedItem[]; // the same items, described
  targeted_by: LinkedItem[]; // the items incurred for this one, such as a repayment
}

export interface Category {
  id: number;
  name: string;
  is_income: boolean;
}

export interface Tag {
  id: number;
  name: string;
}

export interface PaymentMethod {
  id: number;
  name: string;
  stored_value: boolean; // prepaid, such as a gift card: topping it up is the spending
  is_default: boolean; // at most one per user
}

// GET /merchants: where the user has bought something, with what quick-add should prefill.
export interface RecentMerchant {
  name: string;
  suggested_category_id: number | null;
  suggested_payment_method_id: number | null;
}

// GET /kinds: the server's kind rules (Kinds.h), so the client keeps no copy.
export interface KindRules {
  name: Kind;
  canonical_direction: 'inflow' | 'outflow' | null; // null: either way (transfer)
  allows_tax_deductible: boolean;
  uses_income_categories: boolean;
}

// GET /recurring: a definition that puts a receipt in the review queue whenever it comes due.
export interface Recurring {
  id: number;
  name: string;
  merchant: string | null; // null: receipts use the name
  kind: Kind;
  direction: 'inflow' | 'outflow';
  expected_amount_cents: number;
  currency: string;
  interval_n: number;
  interval_unit: 'day' | 'week' | 'month' | 'year';
  anchor_date: string; // the first occurrence
  occurrences_generated: number;
  next_expected_date: string | null; // null once finished
  end_date: string | null;
  occurrences_total: number | null;
  purchase_receipt_id: number | null; // what an instalment plan pays off
  default_payment_method_id: number | null;
  default_category_id: number | null;
  default_tax_deductible: boolean;
  active: boolean;
  finished: boolean;
  has_receipts: boolean; // while true, the first date and the interval are fixed
}

// GET /receipts/:id/images
export interface ImageRef {
  id: number;
  created_at: string;
}

// GET /stats/monthly, /stats/combined and /stats/trend
export interface MonthTotals {
  currency: string;
  month: string; // "2026-12"
  spend_cents: number;
  income_cents: number;
}

export interface CategoryTotal {
  currency: string;
  side: 'spend' | 'income';
  category_id: number | null;
  is_reimbursement: boolean; // without a category: money paid back that nothing says what for
  amount_cents: number;
}

export interface PaymentMethodTotal {
  currency: string;
  payment_method_id: number | null;
  debit_cents: number;
  credit_cents: number;
  num_receipts: number;
}

export interface TaxYear {
  from: string;
  to: string;
  totals: Record<string, number>; // currency -> cents
  receipts: { id: number; purchase_date: string; merchant: string | null; currency: string; amount_cents: number }[]; // amounts paid back are negative
}
