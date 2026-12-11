import type { DirectoryGrant, ScannedAsset, ScanResult } from '../lib/hostClient';
import type { ProjectSession } from '../lib/session';

function pathKey(path: string): string {
  return path.replace(/[\\/]+$/, '').replaceAll('\\', '/').toLowerCase();
}

interface OriginalSource {
  grant: DirectoryGrant | null;
  name: string;
  assets: ScannedAsset[];
  skipped: string[];
  restoredSelection: string[];
}

export function observeOriginalSource(
  session: ProjectSession, onChange: (source: OriginalSource, replaced: boolean) => void,
): () => void {
  let latestDirectory: ReturnType<ProjectSession['getSourceInput']> = null;
  let latestProject: ReturnType<ProjectSession['getRestoredProject']> = null;
  let latestAssets: ScannedAsset[] | undefined;
  let identity = '';

  function refresh(): void {
    const directory = session.getSourceInput();
    const project = directory ? null : session.getRestoredProject();
    const assets = directory?.assets ?? (project ? session.state('sort').assets : undefined);
    if (!assets || (directory === latestDirectory && project === latestProject && assets === latestAssets)) return;
    const name = directory?.grant.path ?? project?.sourcePath ?? project?.title ?? '';
    const next = `${directory ? 'directory' : 'project'}:${pathKey(name)}`;
    const replaced = next !== identity || project !== latestProject;
    identity = next;
    latestDirectory = directory;
    latestProject = project;
    latestAssets = assets;
    onChange({
      grant: directory?.grant ?? null, name, assets,
      skipped: directory?.skipped ?? session.state('sort').skipped,
      restoredSelection: project?.selected ?? [],
    }, replaced);
  }

  refresh();
  return session.subscribe(refresh);
}

export function useSequenceInCollage(
  session: ProjectSession, grant: DirectoryGrant | null, assets: ScannedAsset[], skipped: string[] = [],
): void {
  session.patch('collage', {
    inputGrant: grant, assets, skipped, selected: [], plan: null,
    planEpoch: session.state('collage').planEpoch + 1,
  });
}

export function publishOriginalScan(session: ProjectSession, grant: DirectoryGrant, scan: ScanResult): void {
  session.setSourceInput(grant, retainOriginalOrder(session, grant, scan.assets), scan.skipped);
}

export function retainOriginalOrder(
  session: ProjectSession, grant: DirectoryGrant, assets: ScannedAsset[],
): ScannedAsset[] {
  const original = session.getSourceInput();
  if (!original || pathKey(original.grant.path) !== pathKey(grant.path)) return assets;
  const remaining = new Map(assets.map((asset) => [pathKey(asset.path), asset]));
  const ordered = original.assets.flatMap((asset) => {
    const key = pathKey(asset.path);
    const current = remaining.get(key);
    if (!current) return [];
    remaining.delete(key);
    return [current];
  });
  return [...ordered, ...remaining.values()];
}
