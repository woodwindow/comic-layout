<script lang="ts">
  import type { HostClient } from '../lib/hostClient';

  let { client, path, edge, alt = '', generation = 0, fileId }: {
    client: HostClient | null; path: string; edge: number; alt?: string; generation?: number; fileId?: string;
  } = $props();

  let element = $state<HTMLElement>();
  let visible = $state(false);
  let url = $state('');

  $effect(() => {
    if (element === undefined) return;
    const observer = new IntersectionObserver(([entry]) => {
      visible = entry?.isIntersecting ?? false;
    });
    observer.observe(element);
    return () => observer.disconnect();
  });

  $effect(() => {
    const source = path;
    const host = client;
    const size = edge;
    const grant = fileId;
    void generation;
    url = '';
    if (host === null || !visible) return;
    let active = true;
    void host.requestThumbnail(source, size, true, grant).then((thumbnail) => {
      if (active) url = thumbnail.thumbnailUrl;
    }).catch(() => {});
    return () => { active = false; };
  });
</script>

<span class="thumb" bind:this={element}>
  {#if url}<img src={url} {alt} onerror={() => { url = ''; }} draggable="false" />{/if}
</span>

<style>
  .thumb { display: grid; place-items: center; width: 100%; height: 100%; min-width: 0; min-height: 0; overflow: hidden; }
  img { width: 100%; height: 100%; min-width: 0; min-height: 0; object-fit: contain; }
</style>
