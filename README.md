# TrenchBroom

[![TrenchBroom Icon](app/TrenchBroom/resources/graphics/images/AppIcon.png)](https://www.youtube.com/watch?v=shcAvnYp9ow)

TrenchBroom is a modern cross-platform level editor for Quake-engine based games.

- Trailer:   https://www.youtube.com/watch?v=shcAvnYp9ow
- Website:   https://github.com/TrenchBroom/TrenchBroom
- Discord:   https://discord.gg/WGf9uve
- Mastodon:  https://mastodon.gamedev.place/@trenchbroom
- Bluesky:   https://bsky.app/profile/trenchbroom.bsky.social
- Video Tutorial Series:  https://www.youtube.com/playlist?list=PLgDKRPte5Y0AZ_K_PZbWbgBAEt5xf74aE
- Manual:    https://trenchbroom.github.io/manual/latest

## About this fork: built-in MCP server

This fork adds a [Model Context Protocol](https://modelcontextprotocol.io) server inside TrenchBroom, so AI agents such as Claude Code, Codex or Gemini CLI can inspect and edit the open map. Everything else is upstream TrenchBroom.

### Enabling it

Open **Preferences → MCP** and check **Enable MCP server**. The setting is saved, and the server starts and stops immediately. It listens on `http://127.0.0.1:6767/mcp` by default; the port can be changed in the same tab. Then connect your agent:

```sh
claude mcp add --transport http trenchbroom http://127.0.0.1:6767/mcp
codex mcp add trenchbroom --url http://127.0.0.1:6767/mcp
gemini mcp add --transport http trenchbroom http://127.0.0.1:6767/mcp
```

Other clients, such as Cursor, accept `{"mcpServers": {"trenchbroom": {"url": "http://127.0.0.1:6767/mcp"}}}` in their `mcp.json`.

### Tools

The tools act on the map in the front window. Each call is a single step in the undo history, so you can undo anything the agent did.

| Area | Tools |
|---|---|
| Inspect | `get_map_info`, `list_entities`, `list_brushes` (filter by box or material) |
| Select | `select` (all, none, invert, classname, material, everything inside a box) |
| Create | `create_box_brush`, `create_entity` (point entities at an origin, brush entities from the selected brushes) |
| Edit | `set_entity_property`, `set_material`, `translate_selection`, `rotate_selection`, `scale_selection`, `duplicate_selection`, `delete_selection`, `csg` (merge, subtract, intersect, hollow) |
| View | `set_camera` (position, look-at target, or frame the selection), `screenshot` (PNG of the 3D view) |
| File | `undo`, `redo`, `save` |

### Security

The server is off by default and only accepts connections from this computer. It rejects requests from web pages by checking the `Origin` header. There is no authentication, so while the server is on, any local program can control the editor. `save` only writes absolute `.map` paths and never overwrites a file other than the map's own.

### Building

This fork also needs the Qt **HttpServer** module, in addition to what [BUILD.md](BUILD.md) lists. With the official Qt installer, select *Qt HTTP Server* under Additional Libraries. Without a Qt account, you can install it with [aqtinstall](https://github.com/miurahr/aqtinstall), for example `aqt install-qt windows desktop 6.10.3 win64_msvc2022_64 -m qthttpserver qtwebsockets`.

## Features
* **General**
  - Full support for editing in 3D and in up to three 2D views
  - High performance renderer with support for huge maps
  - Unlimited Undo and Redo
  - Macro-like command repetition
  - Issue browser with automatic quick fixes
  - Point file support
  - Automatic backups
  - .obj file export
  - Free and cross platform
* **Brush Editing**
  - Robust vertex editing with edge and face splitting and manipulating multiple vertices together
  - Clipping tool with two and three points
  - Scaling and shearing tools
  - CSG operations: merge, subtract, intersect
  - UV view for easy texture manipulations
  - Precise texture lock for all brush editing operations
  - Multiple material collections
* **Entity Editing**
  - Entity browser with drag and drop support
  - Support for FGD and DEF files for entity definitions
  - Mod support
  - Entity link visualization
  - Displays 3D models in the editor
  - Smart entity property editors
* **Supported Games**
  - Quake (Standard and Valve 220 file formats)
  - Quake 2
  - Quake 3 (partial, no patches or brush primitives yet)
  - Hexen 2
  - Daikatana
  - Generic (for custom engines)
  - More games can be supported with custom game configurations


## Releases

Binary builds are available from [releases](https://github.com/kduske/TrenchBroom/releases).

## Compiling

Read [BUILD.md](BUILD.md) for instructions.

# Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for more information.

# Credits
- [Qt](https://www.qt.io/)
- [FreeType](https://www.freetype.org/)
- [FreeImage](https://freeimage.sourceforge.io/)
- [TinyXML](http://www.grinninglizard.com/tinyxml/)
- miniz
- [Assimp](https://www.assimp.org/)
- [Catch2](https://github.com/catchorg/Catch2)
- [CMake](https://cmake.org/)
- [Pandoc](https://www.pandoc.org/)
- Quake icons by [Th3 ProphetMan](https://www.deviantart.com/th3-prophetman)
- Hexen 2 icon by [thedoctor45](https://www.deviantart.com/thedoctor45)
- [Source Sans Pro](https://fonts.google.com/specimen/Source+Sans+Pro) font

## Changes

See [releases](https://github.com/TrenchBroom/TrenchBroom/releases) for latest changes.
