<script lang="ts">
  /**
   * Placeholder for workspaces whose native half is not wired yet.
   *
   * It states plainly that the workspace is not implemented.  Showing a fully styled but
   * non-functional panel would misrepresent progress, which the docs forbid.
   */
  interface Props {
    title: string;
    hint: string;
  }

  let { title, hint }: Props = $props();
</script>

<div class="placeholder">
  <h2>{title}</h2>
  <p class="muted">{hint}</p>
  <p class="notice">此工作区尚未接入原生实现，当前版本不提供操作。</p>
</div>

<style>
  .placeholder {
    margin: auto;
    text-align: center;
    max-width: 460px;
    padding: 28px;
  }

  h2 {
    margin: 0 0 6px;
    font-size: 16px;
  }

  .notice {
    margin-top: 14px;
    padding: 10px 14px;
    border: 1px dashed var(--ccs-border);
    border-radius: var(--ccs-radius-md);
    color: var(--ccs-warning);
    font-size: 12px;
  }
</style>
