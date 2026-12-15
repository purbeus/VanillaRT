#!/usr/bin/env python3
"""Exhaustive Bedrock 1.26.7003.0 Block Coverage Audit for VibrantPT.

Scans all shipped vanilla*/experimental* blocks.json files in retail Bedrock,
mirrors StandaloneChunkStreamer.cpp classification rules, and writes
docs/BLOCK_COVERAGE_AUDIT.md.
"""
import glob
import json
import os
import re
import sys
from collections import Counter, defaultdict

ROOT_CANDIDATES = [
    r"C:\XboxGames\Minecraft for Windows\Content\data",
    *glob.glob(r"C:\Program Files\WindowsApps\Microsoft.MinecraftUWP_*\data"),
]


def find_data_root() -> str:
    for p in ROOT_CANDIDATES:
        if os.path.isdir(os.path.join(p, "resource_packs")):
            return p
    raise SystemExit("ERROR: Could not locate Bedrock data/resource_packs directory")


def load_all_blocks(data_root: str) -> list[str]:
    blocks = set()
    patterns = [
        os.path.join(data_root, "resource_packs", "vanilla*", "blocks.json"),
        os.path.join(data_root, "resource_packs", "experimental*", "blocks.json"),
        os.path.join(data_root, "resource_packs", "chemistry*", "blocks.json"),
    ]
    files = []
    for pat in patterns:
        files.extend(glob.glob(pat))
    for fp in sorted(set(files)):
        try:
            with open(fp, "r", encoding="utf-8-sig") as f:
                text = f.read()
            text = re.sub(r"//[^\n]*", "", text)
            text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
            text = re.sub(r",\s*([}\]])", r"\1", text)
            raw = json.loads(text)
            if isinstance(raw, dict):
                for k in raw.keys():
                    if k == "format_version":
                        continue
                    blocks.add(k if ":" in k else f"minecraft:{k}")
        except Exception as e:
            print(f"[WARN] Failed reading {fp}: {e}", file=sys.stderr)
    return sorted(blocks)


def classify_block(name: str) -> tuple[int, str]:
    """Mirrors StandaloneChunkStreamer.cpp w85 classification."""
    def has(sub: str) -> bool:
        return sub in name

    if name in ("minecraft:air", "minecraft:cave_air", "minecraft:void_air", "minecraft:structure_void", "minecraft:light_block", "minecraft:barrier"):
        return (0, "air_or_invisible")
    if name in ("minecraft:water", "minecraft:flowing_water"):
        return (3, "water")
    if has("glass_pane"):
        return (5, "glass_pane")
    if (has("glass") and not has("glass_pane")) or (has("ice") and not has("packed_ice") and not has("blue_ice") and not has("frosted_ice")) or has("slime") or has("honey_block"):
        return (3, "glass_or_ice_cube")
    if has("torch") and not has("redstone_torch") and not has("unlit_redstone_torch") and not has("torchflower"):
        return (4, "torch")
    if has("lantern") and not has("sea_lantern") and not has("jack_o_lantern"):
        return (4, "lantern")
    if has("_shelf") and not has("bookshelf"):
        return (4, "shelf")
    if has("bamboo") and not any(has(x) for x in ("shelf", "planks", "block", "mosaic", "slab", "stairs", "fence", "door", "trapdoor", "sign", "button", "pressure_plate", "sapling")):
        return (4, "bamboo_stalk")
    if has("trapdoor"):
        if any(has(x) for x in ("spruce_trapdoor", "dark_oak_trapdoor", "crimson_trapdoor", "warped_trapdoor", "mangrove_trapdoor")):
            return (4, "trapdoor_solid")
        return (7, "trapdoor_cutout")
    if has("_door") or name in ("minecraft:wooden_door", "minecraft:iron_door"):
        if any(has(x) for x in ("spruce_door", "dark_oak_door", "crimson_door", "warped_door", "mangrove_door", "pale_oak_door")):
            return (4, "door_solid")
        return (7, "door_cutout")
    if has("fence_gate"):
        return (4, "fence_gate")
    if has("grate"):
        return (7, "copper_grate_cutout")
    if has("scaffolding"):
        return (7, "scaffolding_cutout")
    if any(has(x) for x in ("stairs", "slab", "wall", "fence", "_bars", "chain", "lightning_rod", "end_rod")) and not any(has(x) for x in ("double_", "sign", "banner", "fan", "coral")):
        return (4, "structural_partial")
    if name == "minecraft:bed" or (has("_bed") and not has("bedrock")) or (has("_head") and not has("cave_vines")) or any(has(x) for x in (
        "chest", "campfire", "enchanting_table", "daylight_detector", "hopper",
        "cauldron", "composter", "anvil", "grindstone", "lectern", "stonecutter",
        "brewing_stand", "decorated_pot", "bell", "heavy_core", "cake", "end_portal_frame",
        "pointed_dripstone", "chorus_plant", "chorus_flower", "sculk_sensor", "sculk_shrieker",
        "flower_pot", "skull", "conduit", "copper_golem_statue", "sniffer_egg",
        "turtle_egg", "dragon_egg", "cocoa", "snow_layer", "amethyst_cluster", "amethyst_bud",
        "big_dripleaf", "spore_blossom"
    )):
        return (4, "furniture_or_prop_partial")
    if any(has(x) for x in ("leaves", "vine", "azalea", "cactus", "mangrove_roots")):
        return (2, "foliage_cutout_cube")
    if any(has(x) for x in (
        "flower", "dandelion", "poppy", "orchid", "allium", "bluet", "tulip", "daisy",
        "cornflower", "wither_rose", "lily_of_the_valley", "torchflower", "pitcher_plant",
        "eyeblossom", "sunflower", "lilac", "rose_bush", "peony", "crop", "wheat", "carrots",
        "potatoes", "beetroot", "sapling", "cane", "reeds", "sugar_cane", "nether_wart",
        "short_grass", "tall_grass", "tallgrass", "fern", "dead_bush", "deadbush", "bush", "sprouts",
        "roots", "seagrass", "dry_grass", "propagule", "kelp", "fungus", "mushroom"
    )) and not has("mushroom_block") and not has("mushroom_stem") and not has("potted_"):
        return (6, "flora_cross_quad")
    if any(has(x) for x in (
        "rail", "button", "pressure_plate", "lever", "redstone_wire", "repeater", "comparator",
        "tripwire", "sign", "banner", "carpet", "lily_pad", "waterlily", "ladder", "web",
        "portal", "fire", "glow_lichen", "sculk_vein", "frog_spawn", "leaf_litter",
        "wildflowers", "pink_petals", "hanging_roots", "sea_pickle", "coral_fan", "coral",
        "candle", "redstone_torch", "unlit_redstone_torch", "item_frame", "glow_frame",
        "painting", "string", "bubble_column", "powder_snow", "flowing_lava", "lava",
        "light_block", "structure_void", "moving_block", "piston_arm_collision", "unknown",
        "info_update", "reserved6", "client_request_placeholder_block", "invisible_bedrock",
        "border_block", "allow", "deny", "camera", "chalkboard", "chemical_heat",
        "colored_torch", "hard_glass", "element_", "compound_creator"
    )):
        return (0, "thin_decal_or_non_occluding")
    return (1, "solid_full_cube")


def main() -> int:
    data_root = find_data_root()
    blocks = load_all_blocks(data_root)
    by_class = Counter()
    by_cat = defaultdict(list)
    for b in blocks:
        vc, cat = classify_block(b)
        by_class[vc] += 1
        by_cat[(vc, cat)].append(b)

    out_path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "docs", "BLOCK_COVERAGE_AUDIT.md")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("# Bedrock `1.26.7003.0` Exhaustive Block Coverage Audit (`w85`)\n\n")
        f.write(f"- **Data Root:** `{data_root}`\n")
        f.write(f"- **Total Shipped Block IDs Scanned:** `{len(blocks)}`\n\n")
        f.write("## Summary by `voxelClass`\n\n")
        f.write("| `voxelClass` | Description | Count |\n|---:|---|---:|\n")
        desc = {
            0: "Air / Thin Decals / Non-Occluding",
            1: "Full Solid Cube (`opaqueVerts`)",
            2: "Porous 3D Foliage Cube (`cutoutVerts`)",
            3: "Translucent Cube (`waterVerts` — Water/Glass/Ice)",
            4: "Partial Opaque Geometry (`opaqueVerts` — Stairs/Slabs/Shelves/Chests/etc.)",
            5: "Glass Panes (`waterVerts`)",
            6: "Cross-Quad Flora (`cutoutVerts`)",
            7: "Perforated Cutout Partial (`cutoutVerts` — Trapdoors/Doors/Copper Grates/Scaffolding)",
        }
        for vc in sorted(desc.keys()):
            f.write(f"| `{vc}` | {desc[vc]} | `{by_class[vc]}` |\n")
        f.write("\n## Breakdown by Category\n\n")
        f.write("| `voxelClass` | Category | Count | Sample Block IDs |\n|---:|---|---:|---|\n")
        for (vc, cat), items in sorted(by_cat.items()):
            sample = ", ".join(f"`{x.replace('minecraft:', '')}`" for x in items[:6])
            if len(items) > 6:
                sample += f", ... (+{len(items)-6})"
            f.write(f"| `{vc}` | `{cat}` | `{len(items)}` | {sample} |\n")

    print(f"[AUDIT OK] Scanned {len(blocks)} blocks from {data_root} -> {out_path}")
    for vc in sorted(desc.keys()):
        print(f"  voxelClass={vc}: {by_class[vc]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
