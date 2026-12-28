# org.example.demo 1.0.0

This Blueprint v2 plugin declares the static node `org.example.demo/echo` for the
`org.example.demo/application` target. Its Input and Output ports both use `org.example.demo/text`.
The declaration describes the interface. It includes no runtime implementation.

Edit `plugin.json` and keep the matching examples in `tests.json` up to date.
The node requires a nonempty string label. The first case checks both ports
and accepts "Hello". The second checks that the contract rejects a number.

Run these commands from the parent directory. Replace `demo` with the name
of this plugin folder. Keep the output in a separate directory.

```sh
qbg plugins doctor ./demo --json
qbg plugins validate ./demo --json
qbg plugins test ./demo --json
qbg plugins pack ./demo --out ./dist --dry-run --json
```

Review the file list before removing `--dry-run`. Packing grants no trust.
Verify the descriptor digest independently before adding it to a test catalog.
