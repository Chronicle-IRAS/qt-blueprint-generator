import path from "node:path";
import { AgentError } from "../contracts.ts";

export const MAX_FILE_BYTES = 256 * 1024;
export const MAX_FILES = 2_000;
export const MAX_COMPONENTS = 32;
export const MAX_ENTRIES = 10_000;

export function checkCancelled(signal?: AbortSignal): void {
  if (signal?.aborted) throw new AgentError("CANCELLED", "Workspace operation cancelled.");
}

export function unsafe(): never {
  throw new AgentError("PATH_UNSAFE", "Expected an ordinary file or directory inside the authorized workspace.");
}

function sensitive(): never {
  throw new AgentError("SENSITIVE_FILE", "Credentials, private settings and hidden files are excluded.");
}

// Same local path and device-name rules as qbg's blueprint-store-paths.ts.
// Refuse ambiguous spellings before using path.resolve, on every platform.
function checkPart(name: string): void {
  if (!name || name.length > 255 || /[\ud800-\udfff]/u.test(name) || name !== name.trim() ||
      /[\x00-\x1f\x7f<>:"|?*/\\\u202a-\u202e\u2066-\u2069]/u.test(name) || name.endsWith(".") ||
      /^(?:con|prn|aux|nul|conin\$|conout\$|com[0-9¹²³]|lpt[0-9¹²³]) *(?:\.|$)/i.test(name) ||
      /~[0-9]+(?:\.|$)/i.test(name)) unsafe();
}

export function localPathChain(absolutePath: string): string[] {
  if (typeof absolutePath !== "string" || !path.isAbsolute(absolutePath) ||
      /^[\\/]{2}/.test(absolutePath) || (process.platform === "win32" && !/^[a-z]:[\\/]/i.test(absolutePath))) unsafe();
  const root = path.parse(absolutePath).root;
  const result = [root];
  let current = root;
  for (const part of absolutePath.slice(root.length).split(process.platform === "win32" ? /[\\/]/ : "/")) {
    if (!part) continue;
    checkPart(part);
    current = path.join(current, part);
    result.push(current);
  }
  return result;
}

const embeddedKey = /(?:^|[^a-zA-Z0-9])(?:sk-[A-Za-z0-9_-]{15,}|AKIA[A-Z0-9]{16}|gh[pousr]_[a-zA-Z0-9]{20,})\b/;
const restrictedDirectories = new Set([
  "generation-manifest.json", "import-manifest.json", "candidates", "node_modules", "cmakefiles", "__pycache__", "venv", "appdata", "keychains",
  "passwords", "certs", "certificates", "keys", "ssh", "gnupg", "vault", "auth", "sessions",
]);
const sensitiveNames = new Set([
  "config", "settings", "appsettings", "web.config", "local.properties", "cmakecache.txt",
  "cmakeuserpresets.json", "compile_commands.json", "npmrc", "netrc", "kubeconfig", "known_hosts",
  "authorized_keys", "keyring", "htpasswd", "shadow", "passwd", "dockerconfigjson",
]);
const secretWord = /(?:password|passwd|passphrase|secret|credential|private[-_ ]?key|api[-_ ]?key|access[-_ ]?key|access[-_ ]?token|refresh[-_ ]?token|service[-_ ]?account|firebase-adminsdk|client[-_ ]?key)/i;
const secretStem = /(?:^|[._ -])(?:env|token|tokens|auth|oauth|secrets?|id_(?:rsa|dsa|ed25519|ecdsa)|pem|pfx|p12|p7b|p7c|key|keytab|keystore|jks|crt|cer|kdbx|ovpn|gpg|pgp|asc)(?:[._ -]|$)/i;
const configFile = /^(?:appsettings|config|settings|launch|application|database|connectionstrings|secrets?)(?:\..*)?\.(?:json|xml|ini|conf|cfg|toml|yaml|yml|config|properties)$/i;

export function checkDirectory(name: string): void {
  checkPart(name);
  if (name.startsWith(".") || restrictedDirectories.has(name.toLowerCase()) ||
      embeddedKey.test(name) || secretWord.test(name) || secretStem.test(name)) sensitive();
}

export function checkFileName(name: string): void {
  checkPart(name);
  if (name === ".qbg-manifest.json") return;
  if (name.startsWith(".") || sensitiveNames.has(name.toLowerCase()) || embeddedKey.test(name) || secretWord.test(name) ||
      secretStem.test(name) || configFile.test(name) || /\.(?:ini|env|config|conf|cfg|properties|log|bak|tmp|swp|db|sqlite\d*|sql|zip|gz|7z|exe|dll|lib|obj|pdb|bin|png|jpg|jpeg|pdf|gif|webp|ico|ttf|woff2?)$/i.test(name)) sensitive();
}

export function relativeParts(input: string): string[] {
  if (typeof input !== "string" || !input || input.length > 2048 || input.includes("\\")) unsafe();
  const parts = input.split("/");
  if (parts.length > MAX_COMPONENTS) unsafe();
  for (const folder of parts.slice(0, -1)) checkDirectory(folder);
  checkFileName(parts[parts.length - 1]!);
  return parts;
}

export function assertEditablePath(
  input: string, kind: "source" | "blueprint" = "source", authorizedRoot?: string,
): void {
  const parts = relativeParts(input);
  const name = parts[parts.length - 1]!;
  // A narrow grant (e.g. src/modules/counter) must not make contract.h
  // editable. Use the pinned canonical root string, never read files above it.
  const prefix = authorizedRoot?.split(path.sep) ?? [];
  if (prefix.some(part => /^generated-project$/i.test(part))) unsafe();
  const scoped = [...prefix, ...parts];
  if (scoped.some(part => /^(?:external|contracts|candidates|cmakefiles|node_modules)$/i.test(part))) unsafe();
  if (kind === "blueprint") {
    if (name !== "blueprint.json" || parts.some(part => part.toLowerCase() === "generated-project")) unsafe();
    return;
  }
  if (kind !== "source" || !/\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx|inl|qml|ui|js|mjs|ts|py|md|txt)$/i.test(name) ||
      /^(?:CMakeLists\.txt|README\.md|placeholder\.h)$/i.test(name) ||
      /(?:^|\/)(?:src\/main\.cpp|src\/runtime\/workflow_controller\.(?:cpp|h)|src\/modules\/[^/]+\/contract\.h|tests\/scaffold_smoke\.cpp)$/i.test(scoped.join("/"))) unsafe();
}

// A non-sensitive filename does not make an embedded private key safe to return.
export function checkText(text: string): void {
  if (typeof text !== "string" || /[\ud800-\udfff]/u.test(text) || text.startsWith("\ufeff") ||
      /[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]/.test(text))
    throw new AgentError("ENCODING_INVALID", "Only UTF-8 text without a BOM or binary controls is supported.");
  if (Buffer.byteLength(text) > MAX_FILE_BYTES)
    throw new AgentError("FILE_TOO_LARGE", "Workspace files are limited to 256 KiB.");
  if (embeddedKey.test(text) || /-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----/.test(text) ||
      /(?:api[_-]?key|password|passphrase|private[_-]?key|client[_-]?secret|access[_-]?token|refresh[_-]?token|authorization|auth[_-]?token)["']?\s*[:=]\s*["'][^\s"']+/i.test(text) ||
      /^[ \t]*(?:export[ \t]+)?[A-Za-z0-9_]*(?:api[_-]?key|password|access[_-]?token|client[_-]?secret)\s*[:=]\s*[^\s"']+/im.test(text) ||
      /\bbearer\s+[a-zA-Z0-9_~+./=-]{8,}|\b(?:https?|postgres(?:ql)?|mysql):\/\/[^\s/:@]+:[^\s/@]+@/i.test(text)) sensitive();
}
