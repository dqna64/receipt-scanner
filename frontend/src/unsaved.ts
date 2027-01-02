// Asks before unsaved changes are lost. The view on screen registers a check for them; the router
// (main.ts) asks before it leaves the view, and the browser before the page closes or reloads.
let hasChanges: (() => boolean) | null = null;

export function guardChanges(check: () => boolean): void {
  hasChanges = check;
}

// For when the changes are saved, or the view that had them is gone.
export function dropGuard(): void {
  hasChanges = null;
}

// True if there is nothing to lose, or the user agrees to lose it.
export function mayDiscard(): boolean {
  return !hasChanges?.() || confirm('Discard your changes? They haven’t been saved.');
}

// What a form's fields hold now, to compare with later.
export function formSnapshot(form: HTMLFormElement): string {
  return JSON.stringify([...form.elements].map((el) =>
    el instanceof HTMLInputElement && el.type === 'checkbox' ? el.checked
      : el instanceof HTMLInputElement || el instanceof HTMLSelectElement || el instanceof HTMLTextAreaElement ? el.value
        : null));
}

window.addEventListener('beforeunload', (event) => {
  if (hasChanges?.()) event.preventDefault();
});
