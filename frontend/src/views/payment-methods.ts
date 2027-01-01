import { api } from '../api';
import { h, messageOf } from '../dom';
import type { PaymentMethod } from '../types';

// The user's cards, accounts and cash, edited in place: each change is saved as it is made.
export function paymentMethodsCard(): HTMLElement {
  const error = h('p', { class: 'error', role: 'alert' });
  const status = h('p', { class: 'muted small', role: 'status' });
  const list = h('ul', { class: 'picked' });
  const preselected = h('select', { onchange: () => void setDefault() });
  const name = h('input', { required: true, autocomplete: 'off', placeholder: 'e.g. Amex, or Visa 1234', 'aria-label': 'New payment method' });
  const add = h('button', { type: 'submit' }, 'Add');
  let methods: PaymentMethod[] = [];

  // Shows the server's list again after every change, also after a refused one, so that the page
  // never shows something that wasn't saved.
  async function save(change: () => Promise<unknown>, done: string): Promise<boolean> {
    error.textContent = status.textContent = '';
    let saved = false;
    try {
      await change();
      saved = true;
      status.textContent = done;
    } catch (e) {
      error.textContent = messageOf(e);
    }
    await load();
    return saved;
  }
  const patch = (method: PaymentMethod, json: Partial<PaymentMethod>, done = 'Saved.'): Promise<boolean> =>
    save(() => api(`/payment-methods/${method.id}`, { method: 'PATCH', json }), done);

  async function load(): Promise<void> {
    try {
      methods = await api<PaymentMethod[]>('/payment-methods');
      render();
    } catch (e) {
      error.textContent = messageOf(e);
    }
  }

  function render(): void {
    list.replaceChildren(...methods.map(row));
    preselected.replaceChildren(
      h('option', { value: 0 }, 'None'),
      ...methods.map((m) => h('option', { value: m.id, selected: m.is_default }, m.name)));
  }

  function row(method: PaymentMethod): HTMLElement {
    const rename = h('input', { value: method.name, 'aria-label': `Name of ${method.name}`, onchange: () => {
      if (rename.value.trim()) void patch(method, { name: rename.value.trim() });
      else rename.value = method.name;
    } });
    const prepaid = h('input', { type: 'checkbox', checked: method.stored_value,
                                 onchange: () => void patch(method, { stored_value: prepaid.checked }) });
    return h('li', { class: 'line' }, rename,
      h('label', { class: 'check' }, prepaid, 'Prepaid'),
      h('button', { type: 'button', class: 'link danger', 'aria-label': `Delete ${method.name}`, onclick: () => {
        const prompt = `Delete “${method.name}”? Transactions paid with it stay, but no longer say how they were paid.` +
          (method.stored_value ? ' They will also start counting as spending.' : '') + ' This can’t be undone.';
        if (confirm(prompt)) void save(() => api(`/payment-methods/${method.id}`, { method: 'DELETE' }), 'Deleted.');
      } }, 'Delete'));
  }

  async function setDefault(): Promise<void> {
    const chosen = methods.find((m) => m.id === Number(preselected.value));
    const current = methods.find((m) => m.is_default);
    if (chosen) await patch(chosen, { is_default: true });
    else if (current) await patch(current, { is_default: false });
  }

  async function onAdd(event: SubmitEvent): Promise<void> {
    event.preventDefault();
    add.disabled = true;
    const added = await save(() => api('/payment-methods', { method: 'POST', json: { name: name.value } }), 'Added.');
    if (added) name.value = '';
    add.disabled = false;
  }

  void load();
  return h('section', { class: 'card stack' },
    h('h1', {}, 'Payment methods'),
    h('p', { class: 'muted small' },
      'Add each card or account separately, so that its monthly total can be checked against its own statement. ' +
      'Tick “Prepaid” for a gift card, an Opal card and the like: topping it up counts as the spending, so what you ' +
      'then buy with it doesn’t. Ticking or unticking it also applies to past purchases.'),
    list,
    h('form', { class: 'line', onsubmit: onAdd }, name, add),
    h('label', {}, 'Preselected when you quick-add a purchase', preselected),
    error, status);
}
