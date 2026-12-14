# Bedrock `1.26.7003.0` Exhaustive Block Coverage Audit (`w65`)

- **Data Root:** `C:\XboxGames\Minecraft for Windows\Content\data`
- **Total Shipped Block IDs Scanned:** `1551`

## Summary by `voxelClass`

| `voxelClass` | Description | Count |
|---:|---|---:|
| `0` | Air / Thin Decals / Non-Occluding | `336` |
| `1` | Full Solid Cube (`opaqueVerts`) | `554` |
| `2` | Porous 3D Foliage Cube (`cutoutVerts`) | `27` |
| `3` | Translucent Cube (`waterVerts` — Water/Glass/Ice) | `46` |
| `4` | Partial Opaque Geometry (`opaqueVerts` — Stairs/Slabs/Shelves/Chests/etc.) | `440` |
| `5` | Glass Panes (`waterVerts`) | `36` |
| `6` | Cross-Quad Flora (`cutoutVerts`) | `70` |
| `7` | Perforated Cutout Partial (`cutoutVerts` — Trapdoors/Doors/Copper Grates/Scaffolding) | `42` |

## Breakdown by Category

| `voxelClass` | Category | Count | Sample Block IDs |
|---:|---|---:|---|
| `0` | `air_or_invisible` | `4` | `air`, `barrier`, `light_block`, `structure_void` |
| `0` | `thin_decal_or_non_occluding` | `332` | `acacia_button`, `acacia_hanging_sign`, `acacia_pressure_plate`, `acacia_standing_sign`, `acacia_wall_sign`, `activator_rail`, ... (+326) |
| `1` | `solid_full_cube` | `554` | `acacia_double_slab`, `acacia_log`, `acacia_planks`, `acacia_wood`, `amethyst_block`, `ancient_debris`, ... (+548) |
| `2` | `foliage_cutout_cube` | `27` | `acacia_leaves`, `azalea`, `azalea_leaves`, `azalea_leaves_flowered`, `birch_leaves`, `cactus`, ... (+21) |
| `3` | `glass_or_ice_cube` | `42` | `black_stained_glass`, `blue_stained_glass`, `brittle_ice`, `brown_stained_glass`, `cyan_stained_glass`, `glass`, ... (+36) |
| `3` | `water` | `4` | `flowing_water`, `underwater_tnt`, `underwater_torch`, `water` |
| `4` | `bamboo_stalk` | `2` | `bamboo`, `bamboo_shelf` |
| `4` | `door_solid` | `6` | `crimson_door`, `dark_oak_door`, `mangrove_door`, `pale_oak_door`, `spruce_door`, `warped_door` |
| `4` | `fence_gate` | `13` | `acacia_fence_gate`, `bamboo_fence_gate`, `birch_fence_gate`, `cherry_fence_gate`, `crimson_fence_gate`, `dark_oak_fence_gate`, ... (+7) |
| `4` | `furniture_or_prop_partial` | `90` | `amethyst_cluster`, `anvil`, `bed`, `bedrock`, `bell`, `big_dripleaf`, ... (+84) |
| `4` | `lantern` | `10` | `copper_lantern`, `exposed_copper_lantern`, `lantern`, `oxidized_copper_lantern`, `soul_lantern`, `waxed_copper_lantern`, ... (+4) |
| `4` | `shelf` | `12` | `acacia_shelf`, `birch_shelf`, `cherry_shelf`, `crimson_shelf`, `dark_oak_shelf`, `jungle_shelf`, ... (+6) |
| `4` | `structural_partial` | `293` | `acacia_fence`, `acacia_slab`, `acacia_stairs`, `andesite_slab`, `andesite_stairs`, `andesite_wall`, ... (+287) |
| `4` | `torch` | `9` | `colored_torch_blue`, `colored_torch_bp`, `colored_torch_green`, `colored_torch_purple`, `colored_torch_red`, `colored_torch_rg`, ... (+3) |
| `4` | `trapdoor_solid` | `5` | `crimson_trapdoor`, `dark_oak_trapdoor`, `mangrove_trapdoor`, `spruce_trapdoor`, `warped_trapdoor` |
| `5` | `glass_pane` | `36` | `black_stained_glass_pane`, `blue_stained_glass_pane`, `brown_stained_glass_pane`, `cyan_stained_glass_pane`, `glass_pane`, `gray_stained_glass_pane`, ... (+30) |
| `6` | `flora_cross_quad` | `70` | `acacia_sapling`, `allium`, `azure_bluet`, `bamboo_sapling`, `beetroot`, `birch_sapling`, ... (+64) |
| `7` | `copper_grate_cutout` | `8` | `copper_grate`, `exposed_copper_grate`, `oxidized_copper_grate`, `waxed_copper_grate`, `waxed_exposed_copper_grate`, `waxed_oxidized_copper_grate`, ... (+2) |
| `7` | `door_cutout` | `16` | `acacia_door`, `bamboo_door`, `birch_door`, `cherry_door`, `copper_door`, `exposed_copper_door`, ... (+10) |
| `7` | `scaffolding_cutout` | `1` | `scaffolding` |
| `7` | `trapdoor_cutout` | `17` | `acacia_trapdoor`, `bamboo_trapdoor`, `birch_trapdoor`, `cherry_trapdoor`, `copper_trapdoor`, `exposed_copper_trapdoor`, ... (+11) |
