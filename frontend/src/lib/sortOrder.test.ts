/**
 * Ordering rules for the 排序命名 workspace.
 *
 * These tests pin the behaviours that are easy to regress and impossible to eyeball:
 * natural ordering, stable tie-breaks, and the difference between "reverse the sorted
 * array" and "sort with an inverted comparator".
 */
import { describe, expect, it } from 'vitest';
import {
  compareNatural,
  exportFileName,
  mergeCheckExport,
  renumberFromOne,
  sortAutoOrder,
  splitCheckExport,
  type AutoItem,
} from '../workspaces/sortOrder';

function item(overrides: Partial<AutoItem> & { id: string }): AutoItem {
  return {
    id: overrides.id,
    name: overrides.name ?? overrides.id,
    sizeBytes: overrides.sizeBytes ?? 0,
    modifiedTicks: overrides.modifiedTicks ?? 0,
    createdTicks: overrides.createdTicks ?? 0,
  };
}

describe('compareNatural', () => {
  it('orders numeric segments by value, not by text', () => {
    const names = ['1.png', '2.png', '10.png'];
    const sorted = [...names].sort(compareNatural);
    expect(sorted).toEqual(['1.png', '2.png', '10.png']);
  });

  it('puts 2 before 10 where a plain string sort would not', () => {
    expect(compareNatural('2.png', '10.png')).toBeLessThan(0);
    expect(['10.png', '9.png'].sort(compareNatural)).toEqual(['9.png', '10.png']);
  });

  it('treats leading zeros as the same number', () => {
    expect(compareNatural('page1.png', 'page01.png')).toBe(0);
  });

  it('is case insensitive on the text parts', () => {
    expect(compareNatural('A.png', 'a.png')).toBe(0);
  });

  it('returns 0 for identical names', () => {
    expect(compareNatural('same.png', 'same.png')).toBe(0);
  });
});

describe('sortAutoOrder', () => {
  it('sorts by name naturally ascending', () => {
    const items = [item({ id: 'p10.png' }), item({ id: 'p2.png' }), item({ id: 'p1.png' })];
    expect(sortAutoOrder(items, 'name', 'asc').map((entry) => entry.id)).toEqual([
      'p1.png',
      'p2.png',
      'p10.png',
    ]);
  });

  it('sorts by name descending', () => {
    const items = [item({ id: 'p10.png' }), item({ id: 'p2.png' }), item({ id: 'p1.png' })];
    expect(sortAutoOrder(items, 'name', 'desc').map((entry) => entry.id)).toEqual([
      'p10.png',
      'p2.png',
      'p1.png',
    ]);
  });

  it('sorts by size and by modified time', () => {
    const items = [
      item({ id: 'big.png', sizeBytes: 300, modifiedTicks: 100 }),
      item({ id: 'small.png', sizeBytes: 100, modifiedTicks: 300 }),
      item({ id: 'mid.png', sizeBytes: 200, modifiedTicks: 200 }),
    ];
    expect(sortAutoOrder(items, 'size', 'asc').map((entry) => entry.id)).toEqual([
      'small.png',
      'mid.png',
      'big.png',
    ]);
    expect(sortAutoOrder(items, 'modified', 'asc').map((entry) => entry.id)).toEqual([
      'big.png',
      'mid.png',
      'small.png',
    ]);
  });

  it('sorts by extension for the type field', () => {
    const items = [item({ id: 'a.png' }), item({ id: 'b.jpg' }), item({ id: 'c.bmp' })];
    expect(sortAutoOrder(items, 'type', 'asc').map((entry) => entry.id)).toEqual([
      'c.bmp',
      'b.jpg',
      'a.png',
    ]);
  });

  it('keeps equal keys in their original order when descending', () => {
    // This is the subtle case: Python's list.sort(reverse=True) is stable, so reversing
    // the already-sorted array preserves the input order of equal elements.  A comparator
    // inversion would have swapped them.
    const items = [
      item({ id: 'first.png', sizeBytes: 100 }),
      item({ id: 'second.png', sizeBytes: 100 }),
      item({ id: 'third.png', sizeBytes: 100 }),
    ];
    expect(sortAutoOrder(items, 'size', 'desc').map((entry) => entry.id)).toEqual([
      'first.png',
      'second.png',
      'third.png',
    ]);
  });

  it('does not mutate the input array', () => {
    const items = [item({ id: 'b.png' }), item({ id: 'a.png' })];
    sortAutoOrder(items, 'name', 'asc');
    expect(items.map((entry) => entry.id)).toEqual(['b.png', 'a.png']);
  });
});

describe('mergeCheckExport', () => {
  it('puts selected items in click order before the rest in base order', () => {
    const base = ['a.png', 'b.png', 'c.png', 'd.png'];
    const selected = ['c.png', 'a.png'];
    expect(mergeCheckExport(selected, base)).toEqual(['c.png', 'a.png', 'b.png', 'd.png']);
  });

  it('keeps the base order for the unselected tail', () => {
    const base = ['1.png', '2.png', '3.png'];
    expect(mergeCheckExport([], base)).toEqual(['1.png', '2.png', '3.png']);
    expect(mergeCheckExport(['3.png'], base)).toEqual(['3.png', '1.png', '2.png']);
  });

  it('never duplicates an item', () => {
    const merged = mergeCheckExport(['b.png'], ['a.png', 'b.png']);
    expect(merged.filter((id) => id === 'b.png')).toHaveLength(1);
  });
});

describe('splitCheckExport', () => {
  it('separates the two groups without changing their internal order', () => {
    const base = ['a.png', 'b.png', 'c.png'];
    const result = splitCheckExport(['c.png', 'a.png'], base);
    expect(result.selected).toEqual(['c.png', 'a.png']);
    expect(result.unselected).toEqual(['b.png']);
  });
});

describe('renumberFromOne', () => {
  it('numbers contiguously from 1', () => {
    expect(renumberFromOne(['x', 'y', 'z'])).toEqual([
      { id: 'x', number: 1 },
      { id: 'y', number: 2 },
      { id: 'z', number: 3 },
    ]);
  });

  it('closes the gap when an item is removed', () => {
    // The legacy program re-walks the array after removal, so numbers stay contiguous.
    const before = ['a', 'b', 'c'];
    const after = before.filter((id) => id !== 'b');
    expect(renumberFromOne(after).map((entry) => entry.number)).toEqual([1, 2]);
  });
});

describe('exportFileName', () => {
  it('zero-pads to three digits by default and keeps the extension', () => {
    expect(exportFileName(1, 3, '.png')).toBe('001.png');
    expect(exportFileName(42, 3, '.jpg')).toBe('042.jpg');
    expect(exportFileName(999, 3, '.png')).toBe('999.png');
  });

  it('widens when the number needs more digits', () => {
    expect(exportFileName(1000, 3, '.png')).toBe('1000.png');
  });

  it('honours a non-default digit count', () => {
    expect(exportFileName(7, 5, '.png')).toBe('00007.png');
    expect(exportFileName(7, 1, '.png')).toBe('7.png');
  });
});
