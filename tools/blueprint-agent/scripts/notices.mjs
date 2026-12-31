// Some tarballs omit the repository license. These exceptions refer to the
// exact projects in package-lock.json. New exceptions require explicit review.
const pi = new Set(["pi-agent-core", "pi-ai", "pi-schema", "pi-telemetry"].map(name => "@earendil-works/" + name));
const aws = new Set(["credential-provider-http", "credential-provider-login", "nested-clients"].map(name => "@aws-sdk/" + name));

const licenses = {
  "MIT": /Permission is hereby granted.*THE SOFTWARE IS PROVIDED.*(LIABILITY|SOFTWARE)/i,
  "Apache-2.0": /Apache License.*Version 2\.0.*9\. Accepting Warranty/i,
  "BSD-3-Clause": /Redistribution and use.*endorse.*AS IS.*DAMAGE/i,
  "0BSD": /Permission to use, copy, modify.*without fee.*AS IS.*DAMAGES/i,
};

function checked(id, text, label) {
  if (!Object.hasOwn(licenses, id) || !text || !licenses[id].test(text.replace(/\s+/g, " ")))
    throw new Error(`Missing or unrecognized ${id} license for ${label}`);
  return text;
}

// Include notices for code embedded in SDKs, even when the corresponding
// TypeScript sources aren't deployed. All reads use the checked file list.
export function packageNotices(name, paths, read) {
  const entries = {};
  for (const file of paths) {
    if (/(^|\/)(?:licen[cs]e|notice|copyrightnotice|third_party_licenses|typebox-license)(?:\.md|\.txt)?$/i.test(file)) {
      const body = read(file).trim();
      if (!body) throw new Error(`Empty notice in ${name}/${file}`);
      entries[file] = body;
    }
  }
  if (name === "data-uri-to-buffer") {
    const match = read("README.md").match(/\(The MIT License\)[\s\S]*?SOFTWARE\./);
    entries["README.md"] = match?.[0].replaceAll("&lt;", "<").replaceAll("&gt;", ">");
  }
  return entries;
}

export function notices(packages, nodeVersion, supplied) {
  const node = checked("MIT", supplied.node, "Node.js");
  if (!["Node.js contributors", "deps/openssl", "deps/uv", "deps/v8"].every(marker => node.includes(marker)))
    throw new Error("Expected the Node.js distribution LICENSE including third-party notices");
  if (!supplied.pi?.includes("Earendil Inc.") || !supplied.proxy?.includes("Nathan Rajlich"))
    throw new Error("Expected upstream Pi and proxy-agent-negotiate license texts");
  const sections = [`Node.js ${nodeVersion}\n\n${node.trim()}`];
  for (const { name, version, path, license, texts } of packages) {
    const sources = { ...texts };
    if (pi.has(name)) sources["earendil-works/pi LICENSE"] = supplied.pi;
    if (name === "proxy-agent-negotiate") sources["TooTallNate/proxy-agents LICENSE"] = supplied.proxy;
    if (aws.has(name)) sources["aws/aws-sdk-js-v3 LICENSE"] = packages.find(p => p.name === "@aws-sdk/core")?.texts.LICENSE;
    const primary = Object.keys(sources).find(file =>
      /^licen[cs]e(?:\.txt|\.md)?$/i.test(file) || file.endsWith(" LICENSE") || file === "README.md");
    checked(license, sources[primary], name);
    sections.push([`${name}@${version} (${license})\n${path}`,
      ...Object.entries(sources).map(([file, text]) => `${file}\n\n${text.trim()}`),
    ].join("\n\n"));
  }
  return sections.join("\n\n" + "=".repeat(72) + "\n\n").replaceAll("\r\n", "\n") + "\n";
}
