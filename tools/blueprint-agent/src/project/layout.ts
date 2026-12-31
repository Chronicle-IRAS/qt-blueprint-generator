/** Both qbg compile and the Qt generator use the same module layout. Only
 * names from the workspace index participate; manifests never supply paths. */
export function moduleFile(path: string) {
  if (!/\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx|inl|qml|ui|js|mjs|ts|py)$/i.test(path)) return;
  const match = /(?:^|\/)src\/modules\/([A-Za-z0-9][A-Za-z0-9_-]{0,79})\/(contract\.h|implementation\/.+)$/i.exec(path);
  if (match) {
    const role = /^contract\.h$/i.test(match[2]) ? "contract"
      : /^implementation\/placeholder\.h$/i.test(match[2]) ? "scaffold" : "implementation";
    return { nodeId: match[1], role };
  }
  const test = /(?:^|\/)tests\/([A-Za-z0-9][A-Za-z0-9_-]{0,79})\/(.+)$/i.exec(path);
  if (test) return { nodeId: test[1], role: /^placeholder\.h$/i.test(test[2]) ? "scaffold" : "test" };
}

export function isManifest(path: string): boolean {
  return /(?:^|\/)(generation-manifest|import-manifest|\.qbg-manifest)\.json$/i.test(path);
}
