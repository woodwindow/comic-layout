import type { DirectoryGrant, HostClient, ScannedAsset } from '../lib/hostClient';

function fileKey(name: string): string {
  return name.replace(/\\/g, '/').toLowerCase();
}

export function matchOutputSequence(
  assets: ScannedAsset[], directory: string, producedPaths: readonly string[],
): ScannedAsset[] {
  const root = fileKey(directory).replace(/\/$/, '');
  const byPath = new Map(assets.map((asset) => [fileKey(asset.path), asset]));
  return producedPaths.map((path) => {
    const key = fileKey(path);
    const asset = byPath.get(key) ?? byPath.get(`${root}/${key}`);
    if (asset === undefined) throw new Error(`找不到本次生成的图片 ${path}，请检查输出目录。`);
    return asset;
  });
}

export async function scanOutputSequence(
  client: HostClient, grant: DirectoryGrant, producedPaths: readonly string[],
): Promise<ScannedAsset[]> {
  const scan = await client.scan(grant.grantId, 'collage', true);
  return matchOutputSequence(scan.assets, grant.path, producedPaths);
}
