# MaterialCodec manual for AI agents

MaterialCodec exchanges Unreal Engine 5.9 Material graphs, Material Instance Constant overrides, and Material Function graphs as JSON. For edits, start from an export from the target project. It supplies the exact node types, editable properties, pin layouts, and asset paths used by that project.

## Create, analyze, or edit a material asset

1. For new assets, select the document kind and use the examples in this manual. Author dependency assets first. A function call and a material instance require an existing function or parent before validation or import.
2. For analysis, start at the requested entry in `outputs` and follow each referenced node's `links` upstream. Resolve IDs through `nodes`. Check `constants` for direct material input defaults. Consider the material domain, blend mode, and whether the graph uses Material Attributes before describing what an output does.
3. For edits, change only the properties or links necessary for the request. For example, if `MP_Roughness` links to a dedicated `ScalarParameter`, edit its `properties.DefaultValue`. If the node feeds other inputs, changing it affects those consumers too. For an edit scoped to one output, keep shared branches intact and use a separate supported node if needed.
4. Check the full document for valid JSON, unique IDs, valid pin indices, at most one link per destination pin, resolved asset references, and an acyclic graph. Preserve values outside the request and supply the complete revised JSON for import. Keep the source export available for comparison.
5. Prefer the commandlet for an unattended workflow. For a new asset, use `Validate` and then `Import` with a new asset path. For an existing asset, preserve the export's `source` metadata, preview with `Import -InPlace -DryRun`, then apply using `Import -InPlace` at the exported object path.

When a texture, Material Function, static branch selection, or runtime input determines a result, describe that dependency. The JSON contains references and default values. Inspect the referenced project assets or rendered output when the task needs their actual contents or behavior.

## Headless CLI

Run `UnrealEditor-Cmd.exe` from Unreal Engine 5.9 with a project that has MaterialCodec enabled and built. It starts a commandlet process and does not require an editor window or a running editor session. This example uses PowerShell and paths to an existing project.

```powershell
$ue = 'C:\UE_5.9\Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
$project = 'C:\Work\MyProject\MyProject.uproject'
$original = 'C:\Work\MyProject\Saved\Original.json'
$revised = 'C:\Work\MyProject\Saved\Revised.json'

& $ue $project -run=MaterialCodec -Mode=Export '-Asset=/Game/Materials/M_Example.M_Example' "-Json=$original" -unattended -nullrhi -stdout
& $ue $project -run=MaterialCodec -Mode=Validate "-Json=$revised" -unattended -nullrhi -stdout
& $ue $project -run=MaterialCodec -Mode=Import '-Asset=/Game/Materials/M_Example_Revision.M_Example_Revision' "-Json=$revised" -unattended -nullrhi -stdout
```

Exit code zero indicates success. A nonzero code comes with diagnostics in the Unreal log. Export requires a new JSON filename. Validate resolves asset references and rebuilds a transient graph. Ordinary import saves a new Unreal asset package. To check shaders during new-asset import, enable rendering using `-AllowCommandletRendering` and omit `-nullrhi`.

### Apply JSON to an existing asset

Run the export above, edit a copy of the JSON, then use the exact exported object path for both commands.

```powershell
& $ue $project -run=MaterialCodec -Mode=Import -InPlace -DryRun '-Asset=/Game/Materials/M_Example.M_Example' "-Json=$revised" -unattended -nullrhi -stdout
& $ue $project -run=MaterialCodec -Mode=Import -InPlace '-Asset=/Game/Materials/M_Example.M_Example' "-Json=$revised" -unattended -nullrhi -stdout
```

- **Dry run** validates and decodes the full JSON, then reports added, removed, and changed nodes, links, and settings. Apply additionally runs shader validation on a transient copy at the session's shader platform and quality level. For functions it compiles a preview for each output. This checks the edited asset in the active configuration. Caller graphs and other shader platforms and permutations may need separate verification.
- **Revision guard.** Keep the top-level `source` object intact. It binds the document to the exported object path, the exported asset state, and the saved package file. If the revision is stale, export the current asset and carry your intended edits forward. Earlier JSON without `source` remains valid for validation and new-asset import. Save before exporting when switching between the editor and CLI so both see the same revision.
- **Identity.** Keep the IDs of nodes and comments you are editing. If replacing an expression class, assign a new node ID and update its connections. Existing nodes keep their parameter GUIDs. An identical document leaves the package and graph untouched.
- **Supported assets.** The existing class must match the document kind and function subtype. Material, Material Instance Constant, and Material Function (including Layer and Layer Blend) are supported. A function's existing pin IDs, names, order, and types must stay compatible so its callers can retain their connections. Unsupported expression classes, execution wires, and existing graphs with missing or duplicate node or comment GUIDs return an error. A function without output pins cannot be compiled for in-place apply.
- **Editor.** Close the asset editor for the target, then select **Apply MaterialCodec JSON…** from that asset's Content Browser menu. Review the change list and confirm. The update is a single editor transaction. Save the edited package in the editor after reviewing it.

### Arrange and reroute

Use `-Mode=Arrange` to space and arrange nodes, `-Mode=Reroute` to replace long numeric and texture-object wires with Named Reroutes, or `-Mode=Cleanup` to run both in that order. These modes accept a Material or Material Function graph. Choose one input (`-Asset` or `-Json`) and one new output (`-OutputAsset` or `-OutputJson`). The default scope includes root and collapsed graphs. Pass `-Graph=Root` or a Composite node GUID to restrict it. Use `-Nodes=<GUID>,<GUID>` for specific nodes. `Output` refers to the base Material root node. For targeted edits, use node IDs from an export or assign valid GUIDs in JSON you author. A reroute with a node selection requires both endpoints in that selection.

Arrange uses Slate bounds when available and otherwise estimates node dimensions from titles, pins, and expanded previews or Custom code. It reserves extra height for nodes with many output pins, including Particle Color, Decal Color, and Vertex Color. Arrange orders incoming nodes by destination pin and centers packed rows around their consumers. Reroute preserves single wires to the adjacent column and sizes each inserted node from its final label. Labels use the parameter name (including Collection Parameter) or the source node title. Custom outputs use the description, a named destination pin, or `Result` when neither is available. Duplicate labels get numeric suffixes.

Pass `-InPlace` to apply Arrange, Reroute, or Cleanup to existing base Materials. Use `-Asset` for one Material or `-AssetList` for a UTF-8 file with one Unreal object path per line. The command saves changed packages at their current paths. Supply asset paths without JSON or output arguments. Each asset saves independently, and the command returns a nonzero status if any asset fails.

```powershell
& $ue $project -run=MaterialCodec -Mode=Cleanup -InPlace "-AssetList=$list" -unattended -nullrhi -stdout
& $ue $project -run=MaterialCodec -Mode=Export "-AssetList=$list" "-JsonDir=$destination" -CheckRoundTrip -unattended -nullrhi -stdout
```

Batch export creates one JSON file per asset under `-JsonDir`, using each object's Unreal path for the relative filename. Export reports all unsupported expression nodes it finds in an asset. `-CheckRoundTrip` validates each export by decoding it and checking that a re-export using the original document name produces identical JSON. It works with single-asset export too.

Editor Python can call `unreal.MaterialCodecEditorLibrary.cleanup_material(material)` before recompiling and saving a generated material. It applies the same Arrange and Reroute passes as CLI Cleanup to the root graph and collapsed subgraphs in memory. To arrange only the root, call `arrange_material(material)`. When the plugin is optional, look up the library with `getattr(unreal, "MaterialCodecEditorLibrary", None)`.

```powershell
& $ue $project -run=MaterialCodec -Mode=Cleanup "-Json=$revised" '-OutputJson=C:\Work\MyProject\Saved\Clean.json' -unattended -nullrhi -stdout
& $ue $project -run=MaterialCodec -Mode=Cleanup '-Asset=/Game/Materials/M_Example.M_Example' '-OutputAsset=/Game/Materials/M_Example_Clean.M_Example_Clean' -unattended -nullrhi -stdout
```

## Document structure

| Field | Meaning |
| --- | --- |
| `format` | Required string `MaterialCodec`. |
| `version` | `2` for new exports. The importer still accepts v1 base Material JSON. |
| `kind` | In v2, `Material`, `MaterialInstance`, or `MaterialFunction`. A v1 document describes a base Material. |
| `name` | Informational name. The user chooses the destination asset name during import. |
| `source` | Original asset path and revision from the asset export. Required for in-place import. Preserve it when editing. |
| `settings` | Required object of editable Material properties such as `TwoSided`, `BlendMode`, or `bUseMaterialAttributes`. |
| `nodes` | Required for a Material or Material Function. Array of supported expression nodes. |
| `outputs` | Required for a base Material. Object mapping Unreal `MP_*` input names to source node pins. |
| `constants` | Optional object mapping supported `MP_*` input names to explicitly enabled constant defaults. An absent key leaves the engine default in place. |

A node requires a unique non-empty string `id` of at most 128 characters, a supported `type` such as `ScalarParameter`, integer editor coordinates `x` and `y`, a `properties` object, and a `links` array. Preserve existing IDs. For new nodes, choose IDs unique within the document and use the exact type name from an export or the plugin's [supported node list](../Source/MaterialCodec/Private/MaterialCodec.cpp).

A node link such as `{ "input": 0, "node": "strength", "output": 0 }` appears on the receiving node. Its `input` is the receiving pin index and `output` is the source pin index. Both are zero-based. A link in `outputs` has the same source fields and uses the `MP_*` key as its destination. An optional `mask` contains five booleans in the order `[enabled, R, G, B, A]`. When rewiring, omit that field to use the new source pin's default mask unless a custom mask is required.

The optional `inputNames` and `outputNames` arrays describe pin order. Blank names are valid. If these arrays are present, Unreal checks every name and its position during import. Preserve them when the pin layout stays the same. For new or changed layouts, use a known-good export to verify indices and names. Material Function pins come from the referenced function asset, so check its signature before reconnecting.

Property names and enum values use Unreal identifiers such as `DefaultValue` and `BLEND_Masked`. Preserve exported JSON types. Scalars use JSON numbers, booleans use true or false, and components use objects such as `{ "R": 0.2, "G": 0.3, "B": 0.4, "A": 1.0 }`. Discover exact component keys from an export. Asset references use full Unreal object paths such as `/Game/Textures/T_Example.T_Example` or `null` when an optional reference is unset. A Material Function Call requires an existing function asset in `properties.MaterialFunction`. Use `constants` only for direct Material input constants. Node defaults belong under `properties`.

### Minimal importable example

This v2 graph connects a scalar parameter to Roughness. To change the default roughness locally, update `nodes[0].properties.DefaultValue`.

```json
{
  "format": "MaterialCodec",
  "version": 2,
  "kind": "Material",
  "name": "M_RoughnessExample",
  "settings": {},
  "nodes": [
    {
      "id": "roughness",
      "type": "ScalarParameter",
      "x": -220,
      "y": 20,
      "properties": {
        "ParameterName": "Roughness",
        "DefaultValue": 0.65
      },
      "links": []
    }
  ],
  "outputs": {
    "MP_Roughness": { "node": "roughness", "output": 0 }
  }
}
```

## Authoring Material Instances and Functions

For a new instance of an existing Material, use its full object path in `settings.Parent`. Add only the intended local overrides. For example, this assumes the parent defines a global scalar parameter called Roughness.

```json
{
  "format": "MaterialCodec",
  "version": 2,
  "kind": "MaterialInstance",
  "name": "MI_RoughnessExample",
  "settings": {
    "Parent": "/Game/Materials/M_RoughnessExample.M_RoughnessExample",
    "ScalarParameterValues": [
      {
        "ParameterInfo": { "Name": "Roughness", "Association": "GlobalParameter", "Index": -1 },
        "ParameterValue": 0.65
      }
    ]
  },
  "staticParameters": { "runtime": {}, "editor": {} }
}
```

A Material Function uses `kind: "MaterialFunction"` and `functionType` of `Function`, `Layer`, or `LayerBlend`. Add `FunctionInput` and `FunctionOutput` nodes instead of a Material root `outputs` object. Connect each FunctionOutput's input 0 to the result it should expose. Preserve each exported `pinId` when editing pins, even if you rename a pin. When authoring a new function, omit `pinId` for automatic generation or supply a unique GUID per pin. Layer and Layer Blend graphs must meet Unreal's Material Attributes input and output requirements.

```json
{
  "format": "MaterialCodec",
  "version": 2,
  "kind": "MaterialFunction",
  "functionType": "Function",
  "name": "MF_PassThrough",
  "settings": { "Description": "Pass through a scalar value." },
  "nodes": [
    {
      "id": "incoming",
      "type": "FunctionInput",
      "x": -240,
      "y": 0,
      "properties": { "InputName": "Value", "InputType": "FunctionInput_Scalar" },
      "links": []
    },
    {
      "id": "result",
      "type": "FunctionOutput",
      "x": 240,
      "y": 0,
      "properties": { "OutputName": "Result" },
      "links": [{ "input": 0, "node": "incoming", "output": 0 }]
    }
  ]
}
```

## Advanced graph details

- **Material Instances.** `settings.Parent` is the existing parent asset's object path. Arrays such as `ScalarParameterValues` and `TextureParameterValues` hold local overrides. Identify an override by its type and `ParameterInfo` fields `Name`, `Association`, and `Index`. Preserve its `ExpressionGUID` and other metadata. An absent override is inherited. `staticParameters` carries static switches, component masks, and layer data. `settings.BasePropertyOverrides` pairs override flags with values.
- **Custom HLSL.** `properties` includes `Code`, `Preamble`, `Inputs`, `OutputType`, `AdditionalOutputs`, `AdditionalDefines`, and `IncludeFilePaths`. Input order follows `Inputs`; wire values belong in `links`. Output index 0 is the primary output. Use existing virtual shader include paths and verify compilation with rendering.
- **Collapsed subgraphs.** A `Composite` references two separate `PinBase` nodes through `inputBase` and `outputBase`. Child nodes and comments use `subgraph` to reference their owning Composite. Each PinBase has ordered `ports` entries with a name and a Reroute node ID. Use the physical gateway Reroute nodes for wires. The Composite and PinBase entries have empty `links` arrays. Preserve the ownership tree and port order when editing an existing graph.
- **Named reroutes.** A `NamedRerouteUsage` points to its `NamedRerouteDeclaration` by ID in `declaration`. The declaration owns the upstream link. Treat the declaration as a dependency when tracing or checking for cycles.
- **Graph comments.** `comments` contains boxes with `x`, `y`, `width`, `height` and styling under `properties`. A box can use `subgraph` to place it in a collapsed graph.
- **Complex settings.** Structured properties include Lightmass settings, Nanite overrides, displacement settings, Material Layers data, and editor parameter group sorting. Preserve the fields and types from the target project's export. Some asset references require the original project or installed content.

## Import limits and errors

- The importer accepts up to 4,096 nodes, 4,096 comments, 4,096 entries in each array property, and 16 MiB of JSON. The exporter refuses what the importer would not read and names the property and its count. It rejects unknown node types, unknown or unsupported editable properties, invalid values, unresolved asset paths, invalid connections, duplicate IDs, and cycles.
- The instance format is for Material Instance Constant assets. The plugin's supported node list and reflected property types define the current conversion scope. External texture data and referenced function graphs stay in separate assets. Export a function asset directly to analyze or change its internal graph.
- Import creates a new Material package. If the destination exists, choose another package path.
- A successful JSON validation does not establish shader validity. When the editor reports compile errors, inspect the new Material and its dependencies, then fix the graph before saving.
