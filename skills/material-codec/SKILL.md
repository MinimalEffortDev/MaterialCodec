---
name: material-codec
description: Analyze, edit, or validate MaterialCodec JSON for Unreal Engine materials. Use for tracing exported material graphs, changing parameters or links, and diagnosing MaterialCodec import errors.
---

# MaterialCodec

Read the [MaterialCodec AI manual](../../docs/AI-MANUAL.md) for the v1/v2 schema, advanced graph structures, and commandlet syntax.

Use the headless `MaterialCodec` commandlet when running Unreal commands. `Validate` checks the document without saving an asset. Use `Import` only when the task calls for creating an asset. Both can run without an editor window.

- For analysis, trace the requested Unreal output upstream through node IDs. Call out shared branches, external asset dependencies, and uncertainty about rendered results.
- For editing, start with the target project's export. Preserve unaffected settings, IDs, and connections. Use the exported pin indices and verified asset paths. Check shared node consumers before changing a parameter default.
- Return a complete JSON document for import. Verify ID uniqueness, pin indices, output links, and acyclicity. Use a new asset path if importing in Unreal. Report whether validation covered only the JSON or included engine import and shader compilation.
