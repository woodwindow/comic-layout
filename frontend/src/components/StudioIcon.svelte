<script lang="ts">
  let { name = "grid", size = 18 }: { name?: string; size?: number } = $props();
  const paths: Record<string,string> = {
    grid:'<rect x="3" y="3" width="7" height="7"/><rect x="14" y="3" width="7" height="7"/><rect x="3" y="14" width="7" height="7"/><rect x="14" y="14" width="7" height="7"/>',
    sort:'<path d="M4 5h16M4 12h11M4 19h6m8-9v11m-3-3 3 3 3-3"/>',
    select:'<rect x="4" y="4" width="16" height="16" rx="1"/><path d="m8 12 3 3 6-6"/>',
    split:'<path d="M12 2v20M8 5H3v14h5m8-14h5v14h-5"/>',
    book:'<path d="M12 5c-4-2-7-2-10-1v15c3-1 6-1 10 1 4-2 7-2 10-1V4c-3-1-6-1-10 1Zm0 0v15"/>',
    tool:'<path d="M14 3a6 6 0 0 0-7 8L2 16l6 6 5-5a6 6 0 0 0 8-7l-5 3-4-4Z"/>',
    folder:'<path d="M3 7V4h7l3 3h8v13H3Z"/>',
    flow:'<rect x="3" y="3" width="6" height="6"/><rect x="15" y="15" width="6" height="6"/><path d="M6 9v9h9M9 6h9v9"/>',
    cover:'<rect x="4" y="2" width="16" height="20"/><path d="M8 2v20m3-15h6m-6 4h6"/>',
    plus:'<path d="M12 4v16M4 12h16"/>',
    minus:'<path d="M4 12h16"/>',
    arrow:'<path d="M4 12h16m-6-6 6 6-6 6"/>',
    chevron:'<path d="m9 5 7 7-7 7"/>',
    down:'<path d="m5 9 7 7 7-7"/>',
    check:'<path d="m5 12 4 4L19 6"/>',
    eye:'<path d="M2 12s4-7 10-7 10 7 10 7-4 7-10 7S2 12 2 12Z"/><circle cx="12" cy="12" r="3"/>',
    fit:'<path d="M3 9V3h6m6 0h6v6m0 6v6h-6M9 21H3v-6"/>',
    image:'<rect x="3" y="3" width="18" height="18"/><circle cx="8" cy="8" r="2"/><path d="m3 18 6-6 4 4 3-4 5 6"/>',
    close:'<path d="m5 5 14 14M5 19 19 5"/>',
    sun:'<circle cx="12" cy="12" r="4"/><path d="M12 1v3m0 16v3M1 12h3m16 0h3M4 4l2 2m12 12 2 2M4 20l2-2M18 6l2-2"/>',
    moon:'<path d="M20 15A9 9 0 0 1 9 4 9 9 0 1 0 20 15Z"/>',
    info:'<circle cx="12" cy="12" r="9"/><path d="M12 11v6m0-10v1"/>',
    save:'<path d="M4 3h13l4 4v14H3V3h1Zm3 0v7h10V3M7 21v-7h10v7"/>',
    play:'<path d="m8 4 13 8-13 8Z"/>',
    clock:'<circle cx="12" cy="12" r="9"/><path d="M12 6v6l4 3"/>',
    download:'<path d="M12 2v13m-5-5 5 5 5-5M3 16v5h18v-5"/>',
    layers:'<path d="m12 2 10 6-10 6L2 8Zm-10 11 10 6 10-6M2 18l10 6 10-6"/>',
    settings:'<path d="M3 6h18M3 18h18M8 3v6m8 6v6M3 12h18m-9-3v6"/>',
    file:'<path d="M5 2h10l5 5v15H5Zm10 0v6h5M8 13h8m-8 4h8"/>',
    undo:'<path d="m8 3-6 6 6 6M2 9h12a7 7 0 0 1 0 14"/>',
    grip:'<circle cx="8" cy="5" r=".6"/><circle cx="16" cy="5" r=".6"/><circle cx="8" cy="12" r=".6"/><circle cx="16" cy="12" r=".6"/><circle cx="8" cy="19" r=".6"/><circle cx="16" cy="19" r=".6"/>',
  };
</script>
<svg width={size} height={size} viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="square" stroke-linejoin="miter" aria-hidden="true">{@html paths[name] || paths.grid}</svg>

