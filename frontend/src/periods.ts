import { todayInSydney } from './dom';

// The periods the Insights page offers. Dates are "YYYY-MM-DD" and months "YYYY-MM", so they sort
// and compare as text.
export interface Period {
  from: string; // '' if unlimited
  to: string;
}

const pad = (n: number): string => String(n).padStart(2, '0');

// The month `offset` months after `month`.
export function addMonths(month: string, offset: number): string {
  const index = Number(month.slice(0, 4)) * 12 + Number(month.slice(5, 7)) - 1 + offset;
  return `${Math.floor(index / 12)}-${pad((index % 12) + 1)}`;
}

function wholeMonths(first: string, last: string): Period {
  const days = new Date(Date.UTC(Number(last.slice(0, 4)), Number(last.slice(5, 7)), 0)).getUTCDate();
  return { from: `${first}-01`, to: `${last}-${pad(days)}` };
}

// The Australian financial year (July to June) that today is in, named after the year it ends in.
export function currentFinancialYear(): number {
  const today = todayInSydney();
  return Number(today.slice(0, 4)) + (today.slice(5, 7) >= '07' ? 1 : 0);
}

const financialYear = (endYear: number): Period => wholeMonths(`${endYear - 1}-07`, `${endYear}-06`);

export const PRESETS: { id: string; label: string; period: () => Period }[] = [
  { id: 'fy', label: 'This financial year', period: () => financialYear(currentFinancialYear()) },
  { id: 'last-fy', label: 'Last financial year', period: () => financialYear(currentFinancialYear() - 1) },
  { id: 'year', label: 'Last 12 months', period: () => {
    const month = todayInSydney().slice(0, 7);
    return wholeMonths(addMonths(month, -11), month);
  } },
  { id: 'month', label: 'This month', period: () => {
    const month = todayInSydney().slice(0, 7);
    return wholeMonths(month, month);
  } },
  { id: 'last-month', label: 'Last month', period: () => {
    const month = addMonths(todayInSydney().slice(0, 7), -1);
    return wholeMonths(month, month);
  } },
  { id: 'all', label: 'All time', period: () => ({ from: '', to: '' }) },
];

// Every month to draw: the whole period up to now, or further if there is data for it. An open end
// stops at the data.
export function monthsToDraw({ from, to }: Period, withData: string[]): string[] {
  const sorted = [...withData].sort();
  const now = todayInSydney().slice(0, 7);
  const lastData = sorted[sorted.length - 1] ?? '';
  const first = from.slice(0, 7) || sorted[0] || now;
  const until = to && to.slice(0, 7) < now ? to.slice(0, 7) : now;
  const last = lastData > until ? lastData : until;
  const months: string[] = [];
  for (let month = first; month <= last; month = addMonths(month, 1)) months.push(month);
  return months.length ? months : [first];
}

export function monthLabel(month: string, style: 'short' | 'long'): string {
  const date = new Date(`${month}-01T00:00:00Z`);
  return new Intl.DateTimeFormat(undefined, style === 'short' ? { month: 'short', timeZone: 'UTC' }
    : { month: 'long', year: 'numeric', timeZone: 'UTC' }).format(date);
}
