<script lang="ts">
  /**
   * A workspace section, with the concept's quiet panel chrome.
   *
   * The card is a surface, not a headline: the page already has its own title band
   * (PageHeader), so the card's header carries a section name only. `bare` drops the
   * padding and border for a section that is itself a canvas or a table.
   */
  import type { Snippet } from 'svelte';

  interface Props {
    title?: string;
    subtitle?: string;
    /** Right-hand slot in the header row: counts, small actions. */
    meta?: Snippet;
    actions?: Snippet;
    children?: Snippet;
    /** No chrome: the child owns the surface (used by the canvas viewport). */
    bare?: boolean;
    /** Let the body fill the remaining height instead of sizing to content. */
    fill?: boolean;
  }

  let {
    title = '',
    subtitle = '',
    meta,
    actions,
    children,
    bare = false,
    fill = false,
  }: Props = $props();
</script>

<section class="card" class:bare class:fill>
  {#if title !== '' || actions !== undefined}
    <header>
      <div class="headtext">
        {#if title !== ''}<h2>{title}</h2>{/if}
        {#if subtitle !== ''}<p class="muted">{subtitle}</p>{/if}
      </div>
      {#if meta}<div class="meta">{@render meta()}</div>{/if}
      {#if actions}<div class="actions">{@render actions()}</div>{/if}
    </header>
  {/if}
  <div class="body">
    {@render children?.()}
  </div>
</section>

<style>
  .card {
    background: var(--ccs-panel);
    border: 1px solid var(--ccs-border-soft);
    border-radius: var(--ccs-radius);
    display: flex;
    flex-direction: column;
    gap: 10px;
    min-width: 0;
    min-height: 0;
    padding: 12px 14px;
  }

  .card.bare {
    padding: 0;
    border: none;
    background: transparent;
    gap: 0;
  }

  header {
    display: flex;
    align-items: flex-start;
    gap: 12px;
    padding-bottom: 8px;
    border-bottom: 1px solid var(--ccs-border-soft);
    flex: 0 0 auto;
  }

  .headtext {
    min-width: 0;
    flex: 1;
  }

  header h2 {
    margin: 0;
    font-size: 13px;
    font-weight: 600;
    letter-spacing: 0.02em;
  }

  header p {
    margin: 2px 0 0;
    font-size: 11.5px;
  }

  .meta {
    display: flex;
    align-items: center;
    gap: 10px;
    color: var(--ccs-muted);
    font-size: 11px;
    flex: 0 0 auto;
  }

  .actions {
    display: flex;
    align-items: center;
    gap: 6px;
    flex-wrap: wrap;
    justify-content: flex-end;
    flex: 0 0 auto;
  }

  .body {
    display: flex;
    flex-direction: column;
    gap: 9px;
    min-height: 0;
    min-width: 0;
  }

  .card.fill .body {
    flex: 1;
  }
</style>
