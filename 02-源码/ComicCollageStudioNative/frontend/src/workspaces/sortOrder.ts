/**
 * Ordering rules for the 排序命名 workspace.
 *
 * Kept free of DOM and Svelte so the rules are unit-testable directly.  Every function
 * here reproduces a specific legacy behaviour:
 *
 *   - the sort fields and their direction semantics (extra/from _sorted() in
 *     extra_pages.py);
 *   - stability: Python's list.sort is stable, so equal keys keep their relative order;
 *   - `reverse=True` in Python is NOT an inverted comparator, so a reversed sort still
 *     keeps equal elements in their original order. Comparator inversion alone would
 *     swap them, which is why `sortAutoOrder` sorts then reverses the whole array for
 *     descending order rather than flipping the comparison.
 */

export type SortField = 'name' | 'modified' | 'size' | 'created' | 'type';
export type SortDirection = 'asc' | 'desc';

export interface AutoItem {
  id: string;
  name: string;
  sizeBytes: number;
  modifiedTicks: number;
  createdTicks: number;
}

/** Natural comparison, mirroring the native core's Python-compatible natural sort. */
export function compareNatural(a: string, b: string): number {
  const split = (value: string): (string | number)[] =>
    value
      .split(/(\d+)/)
      .filter((part) => part !== '')
      .map((part) => (/^\d+$/.test(part) ? Number(part) : part.toLowerCase()));

  const left = split(a);
  const right = split(b);
  const limit = Math.min(left.length, right.length);
  for (let i = 0; i < limit; i += 1) {
    const x = left[i];
    const y = right[i];
    if (x === y) continue;
    if (typeof x === 'number' && typeof y === 'number') {
      return x < y ? -1 : 1;
    }
    // A number sorts before a string, matching the native key's alternating shape.
    if (typeof x === 'number') return -1;
    if (typeof y === 'number') return 1;
    return (x as string) < (y as string) ? -1 : 1;
  }
  if (left.length === right.length) return 0;
  return left.length < right.length ? -1 : 1;
}

function extensionOf(name: string): string {
  const dot = name.lastIndexOf('.');
  return dot <= 0 ? '' : name.slice(dot).toLowerCase();
}

function comparatorFor(field: SortField): (a: AutoItem, b: AutoItem) => number {
  switch (field) {
    case 'name':
      return (a, b) => compareNatural(a.name, b.name);
    case 'modified':
      return (a, b) => a.modifiedTicks - b.modifiedTicks;
    case 'size':
      return (a, b) => a.sizeBytes - b.sizeBytes;
    case 'created':
      return (a, b) => a.createdTicks - b.createdTicks;
    case 'type':
      return (a, b) => {
        const x = extensionOf(a.name);
        const y = extensionOf(b.name);
        if (x === y) return 0;
        return x < y ? -1 : 1;
      };
    default:
      return () => 0;
  }
}

/**
 * Sort for the automatic mode.
 *
 * Ascending : stable sort by the chosen key.
 * Descending: stable sort with the comparator NEGATED, not `sorted.reverse()`.
 *
 * This distinction is easy to get backwards and the difference is visible to users.
 * Python's `list.sort(reverse=True)` reverses the comparison while keeping the sort
 * stable, so equal keys stay in their original relative order.  Sorting ascending and
 * then reversing the array instead puts equal keys in reverse order, which silently
 * reshuffles images that share a size or timestamp.
 *
 * `Array.prototype.sort` is stable per spec (ES2019+), so a negated comparator here
 * reproduces Python's behaviour exactly.
 */
export function sortAutoOrder(
  items: readonly AutoItem[],
  field: SortField,
  direction: SortDirection,
): AutoItem[] {
  const comparator = comparatorFor(field);
  const order = direction === 'desc' ? -1 : 1;
  return [...items].sort((a, b) => order * comparator(a, b));
}

/**
 * Export order for the check mode.
 *
 * Legacy rule (`selected_order + unselected`):
 *   - merged:  selected in click order, then unselected in base order;
 *   - split:   the two groups are exported to separate directories, each numbered from 1.
 */
export function mergeCheckExport(
  selected: readonly string[],
  baseOrder: readonly string[],
): string[] {
  const chosen = new Set(selected);
  return [...selected, ...baseOrder.filter((id) => !chosen.has(id))];
}

export function splitCheckExport(
  selected: readonly string[],
  baseOrder: readonly string[],
): { selected: string[]; unselected: string[] } {
  const chosen = new Set(selected);
  return {
    selected: [...selected],
    unselected: baseOrder.filter((id) => !chosen.has(id)),
  };
}

/**
 * Sequential numbers for a list.
 *
 * The legacy program numbers from 1 and the numbers are always contiguous, so removing an
 * item closes the gap.  Returning explicit numbers (rather than index + 1 at the call
 * site) keeps that rule in one place.
 */
export function renumberFromOne(items: readonly string[]): { id: string; number: number }[] {
  return items.map((id, index) => ({ id, number: index + 1 }));
}

/**
 * Zero-padded export file name.
 *
 * Legacy: `f"{index:0{digits}d}{ext}"` with the original extension preserved, default
 * three digits.  The source file is never renamed; this is the copied output name.
 */
export function exportFileName(index: number, digits: number, extension: string): string {
  const width = Math.max(1, Math.trunc(digits));
  const value = String(index).padStart(width, '0');
  return value + extension;
}

/** Move selected items as one ordered block beside an unselected target. */
export function reorderBlock(
  order: readonly string[], selection: ReadonlySet<string>, target: string, after: boolean,
): string[] {
  if (selection.has(target) || !order.includes(target)) return [...order];
  const block = order.filter((id) => selection.has(id));
  const remaining = order.filter((id) => !selection.has(id));
  remaining.splice(remaining.indexOf(target) + Number(after), 0, ...block);
  return remaining;
}

/** Shift every selected row by one position where there is an unselected neighbour. */
export function shiftSelection(
  order: readonly string[], selection: ReadonlySet<string>, direction: -1 | 1,
): string[] {
  const next = [...order];
  let index = direction < 0 ? 1 : next.length - 2;
  for (; index >= 0 && index < next.length; index -= direction) {
    const source = next[index];
    const target = next[index + direction];
    if (source !== undefined && target !== undefined && selection.has(source) && !selection.has(target)) {
      next[index] = target;
      next[index + direction] = source;
    }
  }
  return next;
}
