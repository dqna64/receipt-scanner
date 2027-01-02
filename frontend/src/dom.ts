type Child = Node | string | number | null | undefined | false | Child[];
type Props = Record<string, unknown> | null;

// h('button', {class: 'primary', onclick}, 'Save') -> element. Props starting with "on" become
// listeners; null/false children are skipped. The one render helper the views share.
export function h<K extends keyof HTMLElementTagNameMap>(tag: K, props: Props = {}, ...children: Child[]):
    HTMLElementTagNameMap[K] {
  const el = document.createElement(tag);
  for (const [key, value] of Object.entries(props ?? {})) {
    if (value === null || value === undefined || value === false) continue;
    if (key.startsWith('on')) {
      el.addEventListener(key.slice(2), value as EventListener);
    } else if (key === 'class') {
      el.className = String(value);
    } else if (value === true) {
      el.setAttribute(key, '');
    } else {
      el.setAttribute(key, String(value));
    }
  }
  appendChildren(el, children);
  return el;
}

function appendChildren(el: HTMLElement, children: Child[]): void {
  for (const child of children) {
    if (child === null || child === undefined || child === false) continue;
    if (Array.isArray(child)) appendChildren(el, child);
    else el.append(child instanceof Node ? child : String(child));
  }
}

// The first letter in upper case, for a kind at the start of a line.
export const capitalized = (text: string): string => text.charAt(0).toUpperCase() + text.slice(1);

// Amounts are integer cents, 1/100 of the main unit for every currency (spec Money).
export function formatMoney(cents: number, currency: string): string {
  try {
    return new Intl.NumberFormat(undefined, { style: 'currency', currency }).format(cents / 100);
  } catch {
    return `${(cents / 100).toFixed(2)} ${currency}`;
  }
}

// Today's date in Sydney, as YYYY-MM-DD: the calendar the server uses (spec: Australia/Sydney).
export function todayInSydney(): string {
  return new Intl.DateTimeFormat('en-CA', { timeZone: 'Australia/Sydney' }).format(new Date());
}

// Cents -> the text a money input shows ("-2.50"), without currency symbols or grouping.
export function centsText(cents: number): string {
  const sign = cents < 0 ? '-' : '';
  const abs = Math.abs(cents);
  return `${sign}${Math.floor(abs / 100)}.${String(abs % 100).padStart(2, '0')}`;
}

// A typed amount ("12", "12.5", "-3.40", "$1,234.56") -> integer cents, or null if it isn't one.
export function parseCents(text: string): number | null {
  const cleaned = text.replace(/[$,\s]/g, '');
  const match = /^(-?)(\d*)(?:\.(\d{0,2}))?$/.exec(cleaned);
  if (!match || (match[2] === '' && !match[3])) return null;
  const cents = Number(match[2] || '0') * 100 + Number((match[3] ?? '').padEnd(2, '0'));
  return match[1] ? -cents : cents;
}

export function messageOf(error: unknown): string {
  return error instanceof Error ? error.message : String(error);
}
