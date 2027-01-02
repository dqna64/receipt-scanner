import { formatMoney, h } from './dom';
import { monthLabel } from './periods';

// The Insights page's two charts, drawn without a library. All text comes from the user's data, so
// it only ever goes in as text nodes.

export interface Series {
  name: string;
  tone: 'income' | 'spend'; // the colour, which always means the same thing
  values: number[]; // cents, one per month
}

function svg(tag: string, attributes: Record<string, string | number>, ...children: (Node | string)[]): SVGElement {
  const el = document.createElementNS('http://www.w3.org/2000/svg', tag);
  for (const [key, value] of Object.entries(attributes)) el.setAttribute(key, String(value));
  el.append(...children);
  return el;
}

// Three to six round numbers that span the data, always including 0.
function axisTicks(min: number, max: number): number[] {
  const rough = Math.max(max - min, 100) / 4;
  const power = 10 ** Math.floor(Math.log10(rough));
  const step = ([1, 2, 5, 10].find((m) => m * power >= rough) ?? 10) * power;
  const ticks: number[] = [];
  for (let n = Math.floor(min / step); n <= Math.ceil(max / step); n++) ticks.push(n * step);
  return ticks;
}

// A column that is round at its data end and square at the baseline, up or down.
function columnPath(x: number, width: number, zero: number, end: number): string {
  const radius = Math.min(4, width / 2, Math.abs(end - zero));
  const back = end < zero ? radius : -radius;
  return `M${x},${zero} V${end + back} Q${x},${end} ${x + radius},${end} H${x + width - radius} ` +
    `Q${x + width},${end} ${x + width},${end + back} V${zero} Z`;
}

const HEIGHT = 220;
const MARGIN = { top: 10, right: 4, bottom: 38, left: 44 };
const MIN_BAND = 26; // narrower than this, the chart scrolls sideways instead

// Amounts per month as columns, side by side for two series. Pointing at a month, or moving to it
// with the keyboard, shows its numbers; the same numbers are in a table below.
export function monthChart(months: string[], series: Series[], currency: string): HTMLElement {
  const values = series.flatMap((s) => s.values);
  const ticks = axisTicks(Math.min(0, ...values), Math.max(0, ...values));
  const low = ticks[0] ?? 0;
  const high = ticks[ticks.length - 1] ?? 100;
  const compact = high >= 1_000_000 || low <= -1_000_000;
  const tickText = new Intl.NumberFormat(undefined, compact ? { notation: 'compact' } : { maximumFractionDigits: 2 });
  const y = (cents: number): number =>
    MARGIN.top + ((high - cents) / (high - low)) * (HEIGHT - MARGIN.top - MARGIN.bottom);

  const tooltip = h('div', { class: 'tooltip', hidden: true });
  const plot = h('div', { class: 'plot' });
  const frame = h('div', { class: 'chart' }, plot, tooltip);

  function show(index: number, center: number): void {
    tooltip.replaceChildren(h('div', { class: 'small muted' }, monthLabel(months[index] ?? '', 'long')),
      ...series.map((s) => h('div', { class: 'key' }, h('i', { class: s.tone }),
        h('strong', {}, formatMoney(s.values[index] ?? 0, currency)), ` ${s.name}`)));
    tooltip.hidden = false;
    const left = center - plot.scrollLeft - tooltip.offsetWidth / 2;
    tooltip.style.left = `${Math.max(0, Math.min(left, frame.clientWidth - tooltip.offsetWidth))}px`;
  }
  const hide = (): void => { tooltip.hidden = true; };

  function draw(): void {
    const width = Math.max(frame.clientWidth, MARGIN.left + MARGIN.right + months.length * MIN_BAND);
    const band = (width - MARGIN.left - MARGIN.right) / months.length;
    const column = Math.min(24, (band * 0.7 - 2 * (series.length - 1)) / series.length);
    const group = column * series.length + 2 * (series.length - 1);
    const grid = ticks.flatMap((tick) => [
      svg('line', { x1: MARGIN.left, x2: width - MARGIN.right, y1: y(tick), y2: y(tick), class: tick === 0 ? 'zero' : 'grid' }),
      svg('text', { x: MARGIN.left - 6, y: y(tick) + 4, 'text-anchor': 'end' }, tickText.format(tick / 100)),
    ]);
    const bands = months.map((month, i) => {
      const left = MARGIN.left + i * band;
      const center = left + band / 2;
      const numbers = series.map((s) => `${s.name} ${formatMoney(s.values[i] ?? 0, currency)}`).join(', ');
      const el = svg('g', { class: 'band', tabindex: 0, role: 'img', 'aria-label': `${monthLabel(month, 'long')}: ${numbers}` },
        svg('rect', { x: left, y: MARGIN.top, width: band, height: HEIGHT - MARGIN.top - MARGIN.bottom, class: 'hit' }),
        ...series.flatMap((s, n) => {
          const value = s.values[i] ?? 0;
          if (value === 0) return [];
          return [svg('path', { d: columnPath(center - group / 2 + n * (column + 2), column, y(0), y(value)), class: s.tone })];
        }),
        svg('text', { x: center, y: HEIGHT - 20, 'text-anchor': 'middle' }, monthLabel(month, 'short')));
      if (i === 0 || month.endsWith('-01')) {
        el.append(svg('text', { x: center, y: HEIGHT - 5, 'text-anchor': 'middle' }, month.slice(0, 4)));
      }
      for (const event of ['pointerenter', 'pointerdown', 'focus']) el.addEventListener(event, () => show(i, center));
      for (const event of ['pointerleave', 'blur']) el.addEventListener(event, hide);
      return el;
    });
    hide();
    plot.replaceChildren(svg('svg', { width, height: HEIGHT }, ...grid, ...bands));
  }
  plot.addEventListener('scroll', hide);
  new ResizeObserver(draw).observe(frame);

  return h('div', { class: 'stack' },
    series.length > 1 && h('div', { class: 'legend small' },
      series.map((s) => h('span', { class: 'key' }, h('i', { class: s.tone }), s.name))),
    frame,
    h('details', { class: 'small' }, h('summary', {}, 'Show as a table'),
      h('table', {},
        h('tr', {}, h('th', {}, 'Month'), series.map((s) => h('th', { class: 'money' }, s.name))),
        months.map((month, i) => h('tr', {}, h('td', {}, monthLabel(month, 'long')),
          series.map((s) => h('td', { class: 'money' }, formatMoney(s.values[i] ?? 0, currency))))))));
}

export interface Bar {
  label: string;
  href?: string;
  cents: number;
}

// Amounts as horizontal bars that share a zero line, so that a negative one points the other way.
export function barList(bars: Bar[], tone: Series['tone'], currency: string): HTMLElement {
  const low = Math.min(0, ...bars.map((b) => b.cents));
  const range = Math.max(0, ...bars.map((b) => b.cents)) - low || 1;
  const percent = (cents: number): string => `${(cents / range) * 100}%`;
  return h('ul', { class: 'bars' }, bars.map(({ label, href, cents }) => {
    const bar = h('i', { class: cents < 0 ? `${tone} negative` : tone });
    bar.style.left = percent(Math.min(cents, 0) - low);
    bar.style.width = percent(Math.abs(cents));
    return h('li', {},
      href ? h('a', { href }, label) : h('span', {}, label),
      h('span', { class: 'amount' }, formatMoney(cents, currency)),
      h('div', { class: 'track', 'aria-hidden': 'true' }, bar));
  }));
}
