import { readFileSync } from "node:fs";
import { findPackageJSON } from "node:module";

// Read the CLI's own package, regardless of the working directory or npm link.
const manifest = findPackageJSON(import.meta.url);
if (!manifest) throw new Error("Cannot locate the qbg package manifest");
export const QBG_VERSION: string = JSON.parse(readFileSync(manifest, "utf8")).version;
