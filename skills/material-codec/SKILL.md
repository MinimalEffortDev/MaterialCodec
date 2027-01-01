---
name: material-codec
description: Create, analyze, edit, or validate Unreal Engine Materials, Material Instances, and Material Functions with MaterialCodec JSON and CLI.
---

# MaterialCodec

Read the [MaterialCodec AI manual](../../docs/AI-MANUAL.md) for the v1/v2 schema, advanced graph structures, and commandlet syntax.

Use the headless `MaterialCodec` commandlet when running Unreal commands. For creation, draft a v2 document and validate it against the target project. Import referenced functions or parent materials before creating assets that depend on them. Run `Validate` without saving an asset and use `Import` when the task calls for creating one.

- For analysis, trace the requested Unreal output upstream through node IDs. Call out shared branches, external asset dependencies, and uncertainty about rendered results.
- For editing, start with the target project's export. Preserve unaffected settings, IDs, and connections. Use the exported pin indices and verified asset paths. Check shared node consumers before changing a parameter default.
- For readability edits, use `Arrange`, `Reroute`, or `Cleanup` with JSON input and output when iterating without saving assets. Use graph and node IDs to scope targeted cleanup.
- Return the complete JSON document. Verify ID uniqueness, pin indices, output links, and acyclicity. Use a new asset path for ordinary import.
- For a requested in-place edit, preserve the current export's `source` block and existing node and comment IDs. Preview with `-Mode=Import -InPlace -DryRun -Asset=<original path> -Json=<edited file>`. Apply with the same command without `-DryRun` when the change list matches the task. A stale revision requires a fresh export and reapplying the intended edits.
- In the Content Browser, use **Apply MaterialCodec JSON…** on the original asset. Confirm the preview and save the edited asset after review. A single Undo reverses the update. Report whether you checked the JSON, previewed the change list, or applied it with shader validation.
