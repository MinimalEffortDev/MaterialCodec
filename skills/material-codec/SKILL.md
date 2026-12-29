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
- Return a complete JSON document for import. Verify ID uniqueness, pin indices, output links, and acyclicity. Use a new asset path if importing in Unreal. Report whether validation covered only the JSON or included engine import and shader compilation.
