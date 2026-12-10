# Blueprint v2 read-only example

Open this directory with **File → Open Blueprint v2...**. With no bundle selected all three nodes remain visible as UnknownNode. Select `trusted-declarations.json` to recognize nodes through the Registry and Reader.

The blueprint and declaration metadata come from the repository's plugin-descriptors fixture. The trusted pins are independently specified demonstration declarations. They are not inferred from the document's locks and are not verified package hashes. No plugin package is installed or executed.

The graph contains three nodes across two units, one ordinary edge and one declared channel. A channel records a metadata relationship. Properties, port snapshots and diagnostics are selectable/copyable.

Drag a node to reposition it. Hold Shift and drag across empty canvas to select a group, then drag a selected node to move the group. Use the middle mouse button to pan and the wheel to zoom. **Snap to grid** controls alignment. These controls work with UnknownNode placeholders as well.

Choose **Save layout** to remember positions, the view center and zoom for the next time you open this blueprint at the same path. The editor stores this layout in your local application data, outside the blueprint directory. Nodes with duplicate IDs can move independently during a session. Their positions are omitted when saving because the IDs cannot identify them unambiguously on reopen.

To exercise restricted semantic edits, copy only `blueprint.json` into an empty directory, open that copy, and select the trust bundle from its original location. The example directory itself contains extra files and remains protected by the standalone-directory check. **Return to Schema 1 project** restores the retained legacy project.
