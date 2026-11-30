# Recorded Benchmark Camera Paths

This folder stores shareable recorded camera path JSON files (`version: 1`) for external benchmark scenes. Because Unreal's runtime discovery folder (`Saved/BenchmarkPaths/`) is gitignored in `.gitignore`, tracked copies live here so collaborators can copy them into their local `Saved/BenchmarkPaths/` directory.

## Available Paths

| File | Path Name | Path ID | Target Map Package | FPS | Frames |
| --- | --- | --- | --- | --- | --- |
| `7E253D3D428F3D3B291E81BF53AAF87D.json` | `imidera_path (trimmed)` | `7E253D3D428F3D3B291E81BF53AAF87D` | `/Game/Imidera/Assets/Levels/L_Imidera_MainLevel` | 30 | 300 |
| `4FDE8FDB44A5C2897AB86681F55EF893.json` | `chinese temple (trimmed)` | `4FDE8FDB44A5C2897AB86681F55EF893` | `/Game/Chinese_Temple/Maps/Main_level` | 30 | 300 |

## Prerequisites: Scene Asset Placement

The large scene packs (`Imidera.rar` and `Chinese_Temple.rar`) are not committed to Git. Before loading a path, extract the corresponding scene archive into the project's `Content/` folder so its internal `/Game/...` package references and map path match exactly:

- **Imidera:** Extract `Imidera.rar` into `Content/` so the map lives at:
  `Content/Imidera/Assets/Levels/L_Imidera_MainLevel.umap`
- **Chinese Temple:** Extract `Chinese_Temple.rar` into `Content/` so the map lives at:
  `Content/Chinese_Temple/Maps/Main_level.umap`

> **Why exact paths matter:** `USLFlythroughSubsystem::RefreshPaths()` filters `Saved/BenchmarkPaths/*.json` strictly by comparing each JSON file's `map` field against the active world's package name (stripping PIE's `UEDPIE_<n>_` prefix). If a scene is placed in a different `Content/` subfolder, its path will not appear in the **Camera path** dropdown.

## Step 1: Copy the Path JSONs into `Saved/BenchmarkPaths/`

From the repository root, copy the JSON file(s) you want (or both) into `Saved/BenchmarkPaths/`:

**PowerShell (Windows):**
```powershell
New-Item -ItemType Directory -Force Saved\BenchmarkPaths | Out-Null
Copy-Item BenchmarkPaths\*.json Saved\BenchmarkPaths\
```

**Bash (macOS/Linux/Git Bash):**
```bash
mkdir -p Saved/BenchmarkPaths
cp BenchmarkPaths/*.json Saved/BenchmarkPaths/
```

*(You can also copy only one `.json` file if you only have one of the two scenes extracted.)*

## Step 2: Open the Target Scene

Open the scene matching the path you want to run—either directly in Unreal Editor or by updating `Config/DefaultEngine.ini`:

### Option A: Open in Unreal Editor (no config edit)
1. Launch `SL_Test.uproject` in Unreal Editor.
2. Open the level via **File -> Open Level...**:
   - Imidera: `/Game/Imidera/Assets/Levels/L_Imidera_MainLevel`
   - Chinese Temple: `/Game/Chinese_Temple/Maps/Main_level`

### Option B: Point `DefaultEngine.ini` to a scene (for Standalone / CLI / startup)
Update `GameDefaultMap` and `EditorStartupMap` under `[/Script/EngineSettings.GameMapsSettings]` in `Config/DefaultEngine.ini`:

- **Imidera:**
  ```ini
  GameDefaultMap=/Game/Imidera/Assets/Levels/L_Imidera_MainLevel.L_Imidera_MainLevel
  EditorStartupMap=/Game/Imidera/Assets/Levels/L_Imidera_MainLevel.L_Imidera_MainLevel
  ```
- **Chinese Temple:**
  ```ini
  GameDefaultMap=/Game/Chinese_Temple/Maps/Main_level.Main_level
  EditorStartupMap=/Game/Chinese_Temple/Maps/Main_level.Main_level
  ```

## Step 3: Load and Use the Path in Play

1. Start **Play** (PIE or Standalone Game) in the target map.
2. Open the benchmark UI by entering `gm` in the console (`~`).
3. In the Flythrough Benchmark panel, click **Refresh Camera Paths** (the panel also refreshes automatically when constructed).
4. Open the **Camera path** dropdown and select the recording for the active scene:
   - `imidera_path (trimmed) [7E253D3D]` on `L_Imidera_MainLevel`
   - `chinese temple (trimmed) [4FDE8FDB]` on `Main_level`
5. Optional: click **Preview / Trim Recorded Path** to scrub frames or play back the trajectory before rendering.
6. Select **512spp** (or your configured GT) and click **Render Flythrough**, then render your test methods and click **Compute Metrics**.

## Notes & Troubleshooting

- **Path not showing in the dropdown?**
  - Verify the `.json` file is directly inside `Saved/BenchmarkPaths/` (not still only in `BenchmarkPaths/` or `Saved/BenchmarkPaths/Deleted/`).
  - Verify you opened the exact map listed in **Available Paths** above (for example, `L_Imidera_MainLevel`, not one of the `L_Imidera_AssetsBreakdown_*` or `Preview_level` maps).
  - Click **Refresh Camera Paths** in the `gm` panel if you copied the file while the game was already running.
- **Result isolation:** Captures and metrics for recorded paths are isolated under `renders/.../recorded_<map_crc>/<path_id>_<samples_crc>/` so different scenes, path IDs, or trimmed edits never mix outputs.
- **Safe deletion:** Clicking **Delete Selected Path** in the UI moves the file out of `Saved/BenchmarkPaths/` into `Saved/BenchmarkPaths/Deleted/` rather than permanently erasing it, and does not modify the tracked files in `BenchmarkPaths/`.
