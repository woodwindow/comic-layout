<script lang="ts">
  /**
   * The page's own header band.
   *
   * One page title lives here and nowhere else: the shell keeps a slim app bar (project,
   * host state), and every workspace opens with this band. That is what the concept does
   * ("WORKSPACE / 04 - IMPOSITION" + 漫画拼贴 + a one-line subtitle + the page's primary
   * actions on the right) and it prevents the old duplicate-title problem where a Card
   * repeated the page name three lines below the top bar.
   *
   * `actions` is a snippet so each page decides which buttons are primary; the band only
   * guarantees they sit in one place, at the same height, on every page.
   */
  import type { Snippet } from 'svelte';

  interface Props {
    /** Short index such as "04". Navigation, page order and task steps only. */
    index?: string;
    /** Latin micro-label, matching the concept's "IMPOSITION". */
    latin?: string;
    title: string;
    subtitle?: string;
    actions?: Snippet;
    meta?: Snippet;
  }

  let { index = '', latin = '', title, subtitle = '', actions, meta }: Props = $props();
</script>

<header class="pagehead">
  <div class="text">
    <div class="eyebrow">
      {#if index !== ''}<span>WORKSPACE / {index}</span>{/if}
      {#if latin !== ''}<span class="idx">—</span><span>{latin}</span>{/if}
    </div>
    <div class="headline"><h1>{title}</h1>{#if subtitle !== ''}<p class="sub">{subtitle}</p>{/if}</div>
  </div>
  {#if actions}
    <div class="actions">{@render actions()}</div>
  {/if}
</header>
{#if meta}<div class="page-meta">{@render meta()}</div>{/if}

<style>
  .pagehead {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 16px;
    min-height: 100px;
    padding: 12px 0;
    border-bottom: 1px solid var(--ccs-border);
    flex: 0 0 auto;
    min-width: 0;
  }

  .text {
    min-width: 0;
  }

  .eyebrow {
    display: flex;
    align-items: center;
    gap: 6px;
  }

  .idx {
    color: var(--ccs-accent);
  }

  .headline { display: flex; align-items: baseline; gap: 16px; }

  h1 {
    margin: 7px 0 0;
    font-size: 25px;
    font-weight: 500;
    letter-spacing: .04em;
    white-space: nowrap;
  }

  .sub {
    margin: 0;
    font-size: 11px;
    color: var(--ccs-muted);
    max-width: 68ch;
  }

  .actions {
    display: flex;
    align-items: center;
    gap: 8px;
    flex-wrap: wrap;
    justify-content: flex-end;
    flex: 0 0 auto;
  }

  .actions :global(button) { min-height: 37px; display: inline-flex; align-items: center; justify-content: center; gap: 10px; }
  .actions :global(button.primary) { min-width: 134px; }
  .page-meta { height: 36px; display: flex; flex: 0 0 auto; align-items: center; gap: 10px; min-width: 0; color: var(--ccs-muted); font-size: 11px; }

  @media (max-width: 1240px) { .headline { gap: 11px; } }
  @media (max-width: 1100px) { .sub { display: none; } }
  @media (max-height: 740px) { .pagehead { min-height: 78px; } .page-meta { height: 29px; } }

  @media (max-width: 780px) {
    .pagehead {
      min-height: 76px;
      align-items: center;
    }

    .actions {
      justify-content: flex-start;
    }
    .actions :global(button) { padding-inline: 8px; }
    .actions :global(button.primary) { min-width: auto; }
  }
</style>
