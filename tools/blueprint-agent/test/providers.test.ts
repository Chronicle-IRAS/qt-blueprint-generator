import assert from "node:assert/strict";
import { once } from "node:events";
import { createServer, type ServerResponse } from "node:http";
import { test, type TestContext } from "node:test";
import { AgentError, type ModelMessage, type ModelRequest } from "../src/contracts.ts";
import { createModelClient, type ProviderConfig } from "../src/providers/index.ts";

const model = "local-test-alias";
const token = "synthetic-loopback-credential";

interface Posted {
  path: string;
  auth: string | undefined;
  body: Record<string, unknown>;
}

async function fixture(t: TestContext, reply: (res: ServerResponse, turn: number) => void) {
  const posts: Posted[] = [];
  const server = createServer(async (req, res) => {
    let body = "";
    req.setEncoding("utf8");
    for await (const chunk of req) body += chunk;
    posts.push({
      path: req.url!,
      auth: req.headers.authorization,
      body: JSON.parse(body),
    });
    reply(res, posts.length);
  });
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  t.after(async () => {
    const closed = once(server, "close");
    server.close();
    server.closeAllConnections();
    await closed;
  });
  const address = server.address();
  assert.ok(address && typeof address !== "string");
  const endpoint = "http://127.0.0.1:" + address.port + "/private/path/chat/completions";
  const config: ProviderConfig = { endpoint, provider: "openai-compatible", model };
  return { config, posts };
}

test("rejects ambiguous destinations, credentials in URLs and cleartext remote endpoints", () => {
  for (const endpoint of [
    "not-a-url", "file:///tmp/x", "http://api.example.invalid/chat",
    "http://127.1/chat", "http://2130706433/chat", "http://127.0.0.1.example.invalid/chat", "http://127.0.0.1@host.invalid",
    "https://name:" + token + "@example.invalid", "https://@example.invalid",
    "https://host.invalid/" + token, "https://host.invalid/%73" + token.slice(1),
    "https://host.invalid/path?key=" + token, "https://host.invalid/path#secret",
    "https://host.invalid/chat?", "https://host.invalid/chat#", "https://host.invalid/\npath",
  ]) {
    assert.throws(() => createModelClient({ endpoint, provider: "deepseek", model }, token),
      (error) => !String(error).includes(token));
  }
});

const request: ModelRequest = {
  messages: [{ role: "system", content: "Be precise" }, { role: "user", content: "Count" }],
  tools: [{ name: "read_file", description: "Read one file", parameters: { type: "object" } }],
  maxOutputTokens: 128,
};

function signal() {
  return new AbortController().signal;
}

function completion(content: string) {
  return { choices: [{ message: { role: "assistant", content }, finish_reason: "stop" }] };
}

function data(packet: unknown) {
  return "data: " + JSON.stringify(packet) + "\r\n\r\n";
}

function chunk(delta: object, finish_reason: string | null = null) {
  return data({ choices: [{ index: 0, delta, finish_reason }] });
}

const done = "data: [DONE]\r\n\r\n";

test("non-streaming compatible endpoints retain the configured model and provider capabilities", async (t) => {
  const { config, posts } = await fixture(t, (res) => {
    res.end(JSON.stringify({
      ...completion("answer"), model: "concrete-version",
      usage: { prompt_tokens: 100, completion_tokens: 20,
        prompt_tokens_details: { cached_tokens: 30, cache_write_tokens: 4 },
        completion_tokens_details: { reasoning_tokens: 8 } },
    }));
  });
  const client = createModelClient({ ...config, stream: false, tools: false,
    maxTokensField: "max_completion_tokens" }, token);
  assert.equal(client.remote, true);
  assert.equal(client.supportsTools, false);
  assert.ok(!JSON.stringify(client).includes(token));
  const outputs: string[] = [];
  const reply = await client.complete({ ...request, tools: [] }, signal(), (text) => outputs.push(text));
  assert.deepEqual(outputs, ["answer"]);
  assert.deepEqual(reply, {
    content: "answer", actualModel: "concrete-version",
    usage: { inputTokens: 100, outputTokens: 20, cacheReadTokens: 30, cacheWriteTokens: 4 },
  });
  assert.equal(client.model, model);
  assert.deepEqual(posts, [{
    path: "/private/path/chat/completions", auth: "Bearer " + token,
    body: { model, stream: false, max_completion_tokens: 128, messages: request.messages },
  }]);
});

test("DeepSeek thinking replays private fields across multiple tool turns with interleaved SSE calls", async (t) => {
  const { config, posts } = await fixture(t, (res, turn) => {
    res.setHeader("Content-Type", "text/event-stream");
    res.write(": keep-alive\r\n\r\n");
    res.write(chunk({ role: "assistant", reasoning_content: "opaque" }));
    res.write(chunk({ reasoning_content: "-turn-" + turn }));
    if (turn < 3) {
      res.write(chunk({ tool_calls: [
        { index: 0, type: "function", id: "a" + turn, function: { name: "read_file", arguments: '{"n":' } },
        { index: 1, type: "function", id: "b" + turn, function: { name: "read_file", arguments: '{"n":' } },
      ] }));
      res.write(chunk({ tool_calls: [
        { index: 1, function: { arguments: "2}" } },
        { index: 0, function: { arguments: "1}" } },
      ] }));
    } else {
      res.write(chunk({ content: "visible" }));
    }
    res.end(data({
      model: "served-version", choices: [{ index: 0, delta: {}, finish_reason: turn < 3 ? "tool_calls" : "stop" }],
      usage: { prompt_tokens: 32, prompt_cache_hit_tokens: 7, prompt_cache_miss_tokens: 25,
        completion_tokens: 12, completion_tokens_details: { reasoning_tokens: 10 } },
    }) + done);
  });
  const client = createModelClient({ ...config, provider: "deepseek", thinking: true }, token);
  const messages: ModelMessage[] = [...request.messages];
  const deltas: string[] = [];
  for (let turn = 1; turn <= 3; ++turn) {
    const reply = await client.complete({ ...request, messages }, signal(), (part) => deltas.push(part));
    assert.equal(reply.actualModel, "served-version");
    assert.deepEqual(reply.usage, { inputTokens: 32, outputTokens: 12, cacheReadTokens: 7, cacheWriteTokens: 0 });
    assert.equal(reply.reasoning, "opaque-turn-" + turn);
    if (turn === 3) break;
    assert.deepEqual(reply.toolCalls, [
      { id: "a" + turn, name: "read_file", arguments: { n: 1 } },
      { id: "b" + turn, name: "read_file", arguments: { n: 2 } },
    ]);
    messages.push({ role: "assistant", content: reply.content, reasoning: reply.reasoning, toolCalls: reply.toolCalls });
    for (const call of reply.toolCalls) {
      messages.push({ role: "tool", toolCallId: call.id, name: call.name, content: "result" });
    }
  }
  assert.deepEqual(deltas, ["visible"]);
  assert.equal(posts.length, 3);
  const body = posts[2]!.body;
  assert.equal(body.model, model);
  assert.equal(body.max_tokens, 128);
  assert.deepEqual(body.stream_options, { include_usage: true });
  assert.deepEqual(body.thinking, { type: "enabled" });
  assert.deepEqual(body.tools, [{ type: "function", function: request.tools[0] }]);
  const history = body.messages as Record<string, unknown>[];
  assert.equal(history[2]!.reasoning_content, "opaque-turn-1");
  assert.equal(history[5]!.reasoning_content, "opaque-turn-2");
  assert.deepEqual(history[5]!.tool_calls, [
    { id: "a2", type: "function", function: { name: "read_file", arguments: '{"n":1}' } },
    { id: "b2", type: "function", function: { name: "read_file", arguments: '{"n":2}' } },
  ]);
  assert.deepEqual(history[6], { role: "tool", tool_call_id: "a2", content: "result" });
});

test("compatible SSE decodes split UTF-8 and CRLF, multiline data and usage-only trailers", async (t) => {
  const { config, posts } = await fixture(t, (res) => {
    const frame = Buffer.from('data: {"model":"private-v2",\r\ndata: "choices":[{"delta":{"content":"你好"}}]}\r');
    const split = frame.indexOf(Buffer.from("你")) + 1;
    res.write(frame.subarray(0, split));
    setImmediate(() => {
      res.write(frame.subarray(split));
      setImmediate(() => {
        res.end("\n\r\n" + chunk({ content: "!" }, "stop")
          + data({ choices: [], usage: { prompt_tokens: 8, completion_tokens: 4,
            prompt_tokens_details: { cached_tokens: 5 } } }) + done);
      });
    });
  });
  const client = createModelClient({ ...config, includeStreamUsage: false });
  const deltas: string[] = [];
  const reply = await client.complete(request, signal(), (part) => deltas.push(part));
  assert.equal(posts[0]!.auth, undefined);
  assert.ok(!("stream_options" in posts[0]!.body));
  assert.deepEqual(deltas, ["你好", "!"]);
  assert.deepEqual(reply, {
    actualModel: "private-v2", content: "你好!",
    usage: { inputTokens: 8, outputTokens: 4, cacheReadTokens: 5, cacheWriteTokens: 0 },
  });
});

test("DeepSeek non-streaming calls keep private reasoning only when tools and thinking are active", async (t) => {
  const tool = { id: "c", type: "function", function: { name: "read_file", arguments: "{}" } };
  const { config, posts } = await fixture(t, (res, turn) => {
    const message = turn === 1
      ? { content: null, tool_calls: [tool], reasoning_content: "opaque" }
      : { content: "done", reasoning_content: "ignored" };
    res.end(JSON.stringify({ choices: [{ message, finish_reason: turn === 1 ? "tool_calls" : "stop" }] }));
  });
  const provider = { ...config, provider: "deepseek" as const, stream: false };
  const first = await createModelClient(provider).complete(request, signal(), () => {});
  assert.deepEqual(first, {
    content: "", reasoning: "opaque", toolCalls: [{ id: "c", name: "read_file", arguments: {} }],
  });
  const history: ModelMessage[] = [...request.messages,
    { role: "assistant", content: "previous", reasoning: "opaque" }, { role: "user", content: "next" }];
  const reply = await createModelClient({ ...provider, thinking: false })
    .complete({ ...request, messages: history, tools: [] }, signal(), () => {});
  assert.deepEqual(reply, { content: "done" });
  assert.deepEqual(posts[1]!.body.thinking, { type: "disabled" });
  assert.ok(!JSON.stringify(posts[1]!.body).includes("opaque"));
  assert.ok(!("stream_options" in posts[1]!.body));
});

function safeError(code: string) {
  return (error: unknown) => {
    assert.ok(error instanceof AgentError);
    assert.equal(error.code, code);
    assert.ok(!String(error.stack).includes(token));
    assert.ok(!String(error.stack).includes("/private/path"));
    return true;
  };
}

test("malformed or incomplete packets never yield an executable tool call", async (t) => {
  const call = { index: 0, id: "call", type: "function", function: { name: "read_file", arguments: "{}" } };
  const runTool = (args: string) => chunk({ tool_calls: [{ ...call, function: { ...call.function, arguments: args } }] }, "tool_calls");
  const invalid = [
    chunk({ content: "partial" }, "length") + done,
    chunk({ content: "partial" }, "content_filter") + done,
    chunk({ content: "partial" }, "insufficient_system_resource") + done,
    chunk({ content: "partial" }) + done,
    chunk({ content: "partial" }, "stop"),
    runTool("{}"),
    runTool("{") + done,
    runTool("[]") + done,
    chunk({ tool_calls: [call] }, "length") + done,
    chunk({ tool_calls: [call] }, "stop") + done,
    chunk({}, "tool_calls") + done,
    chunk({ tool_calls: [call, { ...call, index: 1 }] }, "tool_calls") + done,
    chunk({ tool_calls: [{ ...call, index: 2 }] }, "tool_calls") + done,
    chunk({ tool_calls: [{ ...call, type: "other" }] }, "tool_calls") + done,
    data({ model: "model-a", choices: [{ delta: { content: "x" } }] })
      + data({ model: "model-b", choices: [{ delta: {}, finish_reason: "stop" }] }) + done,
    data({ error: { message: token } }) + done,
    "data: " + token + "\n\n" + done,
    chunk({ content: "text" }, "stop") + data({ choices: [], usage: { prompt_tokens: -1, completion_tokens: 1 } }) + done,
  ];
  const { config, posts } = await fixture(t, (res, turn) => res.end(invalid[turn - 1]));
  const client = createModelClient(config, token);
  for (const _ of invalid) {
    await assert.rejects(client.complete(request, signal(), () => {}), safeError("INVALID_RESPONSE"));
  }
  assert.equal(posts.length, invalid.length);
});

test("rejects credentials in inputs and outputs even when an echo spans SSE events", async (t) => {
  const { config, posts } = await fixture(t, (res, turn) => {
    if (turn === 1) {
      res.end(chunk({ content: "safe " + token.slice(0, 5) })
        + chunk({ content: token.slice(5, 12) }) + chunk({ content: token.slice(12) }, "stop") + done);
    } else if (turn === 2) {
      res.end(chunk({ tool_calls: [{ id: "c", index: 0, type: "function",
        function: { name: "read_file", arguments: JSON.stringify({ path: token }) } }] }, "tool_calls") + done);
    } else {
      res.end(data({ model: token, choices: [{ delta: { content: "x" }, finish_reason: "stop" }] }) + done);
    }
  });
  const client = createModelClient(config, token);
  const unsafe = { ...request, messages: [{ role: "user" as const, content: "input " + token }] };
  await assert.rejects(client.complete(unsafe, signal(), () => {}), safeError("INVALID_CONFIG"));
  assert.equal(posts.length, 0);
  const visible: string[] = [];
  await assert.rejects(client.complete(request, signal(), (part) => visible.push(part)), safeError("INVALID_RESPONSE"));
  assert.deepEqual(visible, ["safe "]);
  await assert.rejects(client.complete(request, signal(), () => {}), safeError("INVALID_RESPONSE"));
  await assert.rejects(client.complete(request, signal(), () => {}), safeError("INVALID_RESPONSE"));
  assert.equal(posts.length, 3);
});

test("never follows a redirect, retries an HTTP failure, or includes a server body in errors", async (t) => {
  const { config, posts } = await fixture(t, (res, turn) => {
    if (turn === 1) res.writeHead(307, { Location: "/another-model" });
    else res.writeHead(429);
    res.end(token);
  });
  const client = createModelClient(config, token);
  await assert.rejects(client.complete(request, signal(), () => {}), safeError("PROVIDER_ERROR"));
  assert.equal(posts.length, 1);
  await assert.rejects(client.complete(request, signal(), () => {}), safeError("PROVIDER_ERROR"));
  assert.equal(posts.length, 2);
  assert.ok(posts.every((post) => post.body.model === model && post.path === "/private/path/chat/completions"));
});

test("abort before dispatch, cancel mid-stream, time out on a stalled body, then recover", async (t) => {
  const { config, posts } = await fixture(t, (res, turn) => {
    if (turn < 3) res.write(chunk({ content: "first" }));
    else res.end(chunk({ content: "recovered" }, "stop") + done);
  });
  const client = createModelClient(config, token);
  await assert.rejects(client.complete(request, AbortSignal.abort(token), () => {}), safeError("CANCELLED"));
  assert.equal(posts.length, 0);
  const cancel = new AbortController();
  await assert.rejects(client.complete(request, cancel.signal, () => cancel.abort(token)), safeError("CANCELLED"));
  assert.equal(posts.length, 1);
  const impatient = createModelClient({ ...config, timeoutMs: 300 });
  await assert.rejects(impatient.complete(request, signal(), () => {}), safeError("TIMEOUT"));
  const reply = await client.complete(request, signal(), () => {});
  assert.equal(reply.content, "recovered");
  assert.equal(posts.length, 3);
});

test("DeepSeek restores public history without persisting or inventing private reasoning", async (t) => {
  const { config, posts } = await fixture(t, (res) => res.end(JSON.stringify(completion("ok"))));
  const messages: ModelMessage[] = [
    { role: "user", content: "old question" },
    { role: "assistant", content: "old answer" },
    { role: "user", content: "new question" },
    { role: "assistant", content: "", reasoning: "current-only",
      toolCalls: [{ id: "local", name: "read_file", arguments: {} }] },
    { role: "tool", content: "value", toolCallId: "local", name: "read_file" },
  ];
  for (const provider of ["deepseek", "openai-compatible"] as const) {
    const client = createModelClient({ ...config, provider, stream: false });
    await client.complete({ ...request, messages }, signal(), () => {});
  }
  const deepseek = posts[0]!.body.messages as Record<string, unknown>[];
  const compatible = posts[1]!.body.messages as Record<string, unknown>[];
  assert.deepEqual(deepseek[1], { role: "assistant", content: "old answer", reasoning_content: "" });
  assert.equal(deepseek[3]!.reasoning_content, "current-only");
  assert.ok(!("reasoning_content" in compatible[1]!) && !("reasoning_content" in compatible[3]!));
  assert.ok(!("reasoning" in messages[1]!));
});

test("missing completion reasons, partial JSON, incomplete tools and unexpected tool calls fail closed", async (t) => {
  const tool_calls = [{ type: "function", id: "t", function: { name: "read_file", arguments: "{}" } }];
  const malformed = [
    '{"choices": [',
    JSON.stringify({ choices: [{ message: { content: "apparently complete" } }] }),
    JSON.stringify({ choices: [{ message: { tool_calls }, finish_reason: "length" }] }),
    JSON.stringify({ choices: [{ message: { tool_calls }, finish_reason: "tool_calls" }] }),
  ];
  const { config, posts } = await fixture(t, (res, i) => res.end(malformed[i - 1]));
  const client = createModelClient({ ...config, stream: false, tools: false });
  await assert.rejects(client.complete(request, signal(), () => {}), safeError("INVALID_CONFIG"));
  assert.equal(posts.length, 0);
  for (const _ of malformed) {
    await assert.rejects(client.complete({ ...request, tools: [] }, signal(), () => {}), safeError("INVALID_RESPONSE"));
  }
  assert.equal(posts.length, malformed.length);
});

test("network disconnect is sanitized without retry, and a callback cannot leak a credential", async (t) => {
  const { config, posts } = await fixture(t, (res, i) => {
    if (i === 1) res.destroy();
    else res.end(chunk({ content: "ok" }, "stop") + done);
  });
  const client = createModelClient(config, token);
  await assert.rejects(client.complete(request, signal(), () => {}), safeError("PROVIDER_ERROR"));
  assert.equal(posts.length, 1);
  await assert.rejects(client.complete(request, signal(), () => {
    throw new AgentError("LOCAL", token);
  }), safeError("PROVIDER_ERROR"));
  assert.equal(posts.length, 2);
});

test("invalid configuration and unbound capabilities fail before transport", () => {
  const config: ProviderConfig = { provider: "openai-compatible", model, endpoint: "https://example.invalid/chat" };
  assert.throws(() => createModelClient(config), safeError("INVALID_CONFIG"));
  assert.throws(() => createModelClient(config, token + "\n"), safeError("INVALID_CONFIG"));
  assert.throws(() => createModelClient({ ...config, model: " " }, token), safeError("INVALID_CONFIG"));
  assert.throws(() => createModelClient({ ...config, model: token }, token), safeError("INVALID_CONFIG"));
  assert.throws(() => createModelClient({ ...config, thinking: true }, token), safeError("INVALID_CONFIG"));
  assert.throws(() => createModelClient({ ...config, timeoutMs: 0 }, token), safeError("INVALID_CONFIG"));
  const client = createModelClient(config, token);
  config.model = "replacement";
  assert.equal(client.model, model);
  assert.ok(Object.isFrozen(client));
});

test("bounds response bytes and releases an SSE body as soon as the terminator arrives", async (t) => {
  const { config } = await fixture(t, (res, turn) => {
    if (turn === 1) res.end(JSON.stringify(completion("x".repeat(8 * 1024 * 1024))));
    else res.write(chunk({ content: "done" }, "stop") + done);
  });
  const limited = createModelClient({ ...config, stream: false });
  await assert.rejects(limited.complete(request, signal(), () => {}), safeError("INVALID_RESPONSE"));
  const stream = createModelClient({ ...config, timeoutMs: 2000 });
  const reply = await stream.complete(request, signal(), () => {});
  assert.equal(reply.content, "done");
});

test("contradictory usage cannot turn an over-budget tool call into a cheaper one", async (t) => {
  const call = { index: 0, id: "c", type: "function", function: { name: "read_file", arguments: "{}" } };
  const full = { prompt_tokens: 500, completion_tokens: 50, prompt_cache_hit_tokens: 20 };
  const final = data({ choices: [{ delta: { tool_calls: [call] }, finish_reason: "tool_calls" }], usage: full });
  const trailer = (usage: object) => data({ choices: [], usage });
  const partial = (usage: object) => data({ choices: [{ delta: {}, finish_reason: null }], usage });
  const invalid = [
    final + trailer({ prompt_tokens: 1, completion_tokens: 1 }),
    final + trailer({ ...full, completion_tokens: 51 }),
    partial({ ...full, prompt_tokens: 501 }) + final,
    partial({ ...full, completion_tokens: 51 }) + final,
    partial({ ...full, prompt_cache_hit_tokens: 21 }) + final,
    final + trailer({ ...full, total_tokens: 2 }),
  ];
  const valid = partial({ ...full, completion_tokens: 1 }) + final + trailer(full);
  const { config, posts } = await fixture(t, (res, i) => res.end((invalid[i - 1] ?? valid) + done));
  const client = createModelClient(config);
  for (const _ of invalid) {
    await assert.rejects(client.complete(request, signal(), () => {}), safeError("INVALID_RESPONSE"));
  }
  const reply = await client.complete(request, signal(), () => {});
  assert.equal(reply.toolCalls?.[0]?.name, "read_file");
  assert.deepEqual(reply.usage, { inputTokens: 500, outputTokens: 50, cacheReadTokens: 20, cacheWriteTokens: 0 });
  assert.equal(posts.length, invalid.length + 1);
});

test("rejects invalid and truncated UTF-8 in JSON and SSE as invalid model responses", async (t) => {
  const { config, posts } = await fixture(t, (res, i) => {
    res.write(i < 3 ? "data: " : '{"choices":');
    res.end(Buffer.from(i % 2 ? [0xff] : [0xe4, 0xb8]));
  });
  for (const stream of [true, false]) {
    const client = createModelClient({ ...config, stream });
    for (let i = 0; i < 2; i++) {
      await assert.rejects(client.complete(request, signal(), () => {}), safeError("INVALID_RESPONSE"));
    }
  }
  assert.equal(posts.length, 4);
});

test("intermediate usage must be finalized before returning tool calls, but usage is optional", async (t) => {
  const partial = data({ choices: [{ delta: {}, finish_reason: null }],
    usage: { prompt_tokens: 1, completion_tokens: 1 } });
  const tool = { index: 0, id: "pending", type: "function", function: { name: "read_file", arguments: "{}" } };
  const finish = chunk({ tool_calls: [tool] }, "tool_calls");
  const trailer = data({ choices: [], usage: { prompt_tokens: 500, completion_tokens: 50 } });
  const frames = [partial + finish, finish, partial + finish + trailer];
  const { config, posts } = await fixture(t, (res, i) => res.end(frames[i - 1] + done));
  const client = createModelClient(config);
  await assert.rejects(client.complete(request, signal(), () => {}), safeError("INVALID_RESPONSE"));
  const unmetered = await client.complete(request, signal(), () => {});
  assert.equal(unmetered.usage, undefined);
  assert.equal(unmetered.toolCalls?.[0]?.id, "pending");
  const metered = await client.complete(request, signal(), () => {});
  assert.deepEqual(metered.usage, { inputTokens: 500, outputTokens: 50, cacheReadTokens: 0, cacheWriteTokens: 0 });
  assert.equal(metered.toolCalls?.[0]?.id, "pending");
  assert.equal(posts.length, 3);
});
