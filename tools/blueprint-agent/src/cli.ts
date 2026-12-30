import { AgentError, type ModelClient } from "./contracts.ts";
import { help, options } from "./cli/options.ts";
import { createModelClient, type ProviderConfig } from "./providers/index.ts";

function model(config?: ProviderConfig): ModelClient | undefined {
  if (!config) return;
  const key = process.env.BLUEPRINT_AGENT_API_KEY;
  delete process.env.BLUEPRINT_AGENT_API_KEY;
  if (key && !/^https:\/\//i.test(config.endpoint)) {
    throw new AgentError("INVALID_CONFIG", "Credentials require HTTPS.");
  }
  return createModelClient(config, key);
}

async function main(argv: string[]) {
  if (!argv.length || (argv.length === 1 && argv[0] === "--help")) {
    process.stdout.write(help);
    return;
  }
  const { command, provider, resume, ...settings } = options(argv);
  if (command === "prompt" && !(process.stdin.isTTY && process.stdout.isTTY && process.stderr.isTTY)) {
    throw new AgentError("TTY_REQUIRED", "Interactive approval requires a terminal.");
  }

  const client = model(provider);
  const { BlueprintHost } = await import("./host.ts");
  const host = new BlueprintHost({ ...settings, client });
  if (command === "serve") {
    const { serveStdio } = await import("./protocol/index.ts");
    return serveStdio(host); // Owns host disposal, including EOF.
  }

  try {
    if (command === "inspect") {
      process.stdout.write(JSON.stringify(await host.inspect()) + "\n");
    } else {
      const { prompt } = await import("./cli/index.ts");
      await prompt(host, resume);
    }
  } finally {
    await host.dispose();
  }
}

try {
  await main(process.argv.slice(2));
} catch (error) {
  // Native exceptions may contain command arguments, paths or response fragments.
  const code = error instanceof AgentError && /^[A-Z][A-Z0-9_]{0,63}$/.test(error.code)
    ? error.code : "CLI_ERROR";
  const hints: Record<string, string> = {
    INVALID_ARGUMENT: "Check the command and options with --help.",
    INVALID_CONFIG: "Check the provider options and BLUEPRINT_AGENT_API_KEY. Credentials require HTTPS.",
    TTY_REQUIRED: "Interactive approval requires a terminal on stdin, stdout and stderr.",
  };
  process.stderr.write(code + "  " + (hints[code] ?? "Agent operation failed.") + "\n");
  process.exitCode = 1;
}
