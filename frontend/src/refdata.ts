import { api } from './api';
import type { Category, KindRules, PaymentMethod, Tag } from './types';

export interface RefData {
  kinds: KindRules[];
  categories: Category[];
  tags: Tag[];
  paymentMethods: PaymentMethod[];
}

// The lists every review screen needs, fetched together. Not cached across screens: categories
// and tags are user-editable, and four small GETs per review are cheap.
export async function loadRefData(): Promise<RefData> {
  const [kinds, categories, tags, paymentMethods] = await Promise.all([
    api<KindRules[]>('/kinds'),
    api<Category[]>('/categories'),
    api<Tag[]>('/tags'),
    api<PaymentMethod[]>('/payment-methods'),
  ]);
  return { kinds, categories, tags, paymentMethods };
}
