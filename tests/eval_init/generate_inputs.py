#!/usr/bin/env python3
"""Generate deterministic stands, saplings, species mapping, and synthetic 10m RS rasters for eval_init."""

from pathlib import Path
import random

EVAL_DIR = Path(__file__).resolve().parent
STAND_GRID_PATH = EVAL_DIR.parent / "fixtures" / "bgd_mini" / "gis" / "stand_grid.asc"
INIT_DIR = EVAL_DIR / "init"

# RS categorical class codes aligned with species_mapping.csv
CLS_BIRCH = 2
CLS_BEECH = 3
CLS_OAK = 5       # orphan class absent from inventory (tests normalizeOrphanClasses)
CLS_SPRUCE = 8
CLS_PINE = 9
CLS_LARCH = 10
CLS_FIR = 14
CLS_OTHER_BL = 16

TREE_ROWS = [
    # Stand 1 (1.55 ha): Pure piab, high density (SDI ~0.90), simple single layer (21-25m)
    (1, "piab", 980, 22.0, 26.0, 95, 70),
    # Stand 2 (1.95 ha): 2-species mosaic piab (60%) + fasy (40%), mod density (~0.77), single mature canopy
    (2, "piab", 420, 25.0, 31.0, 93, 85),
    (2, "fasy", 260, 26.0, 32.0, 93, 85),
    # Stand 3 (0.88 ha): Complex 3-layer Plenterwald (abal, fasy, piab, acps), high stocking (~0.93)
    (3, "abal", 80, 40.0, 48.0, 72, 120),
    (3, "fasy", 90, 36.0, 44.0, 78, 110),
    (3, "piab", 120, 34.0, 42.0, 78, 100),
    (3, "piab", 240, 18.0, 24.0, 92, 55),
    (3, "acps", 180, 16.0, 22.0, 95, 45),
    (3, "fasy", 320, 7.0, 11.0, 115, 25),
    (3, "abal", 220, 7.0, 11.0, 105, 25),
    # Stand 4 (1.77 ha): 6-species mix with pioneers (bepe, lade, pisy) + acps + piab + sparse legacy fasy (~0.60 load)
    (4, "fasy", 24, 46.0, 54.0, 64, 130),
    (4, "piab", 110, 30.0, 38.0, 82, 85),
    (4, "lade", 85, 26.0, 32.0, 82, 70),
    (4, "pisy", 95, 22.0, 28.0, 82, 65),
    (4, "acps", 105, 16.0, 22.0, 95, 45),
    (4, "bepe", 130, 13.0, 18.0, 105, 30),
    # Stand 5 (1.27 ha): Bimodal dense young poles (piab/lade 10-15m) + sparse tall canopy (piab/pice 21-32m) (~0.90)
    (5, "piab", 40, 38.0, 46.0, 70, 110),
    (5, "pice", 35, 28.0, 34.0, 70, 95),
    (5, "piab", 1450, 11.0, 15.0, 92, 30),
    (5, "lade", 550, 11.0, 16.0, 90, 26),
    # Stand 6 (0.58 ha): Sparse open overstory (piab, lade, pice ~0.20 load) + large open gaps
    (6, "piab", 75, 24.0, 32.0, 82, 70),
    (6, "lade", 55, 22.0, 28.0, 85, 65),
    (6, "pice", 50, 22.0, 28.0, 76, 80),
]

SAPLING_ROWS = [
    # Stand 1: Moderate regen with light-demanding pioneers targeting 20% gaps
    (1, "lade", 650, 0.40, 2.60, 0, 10),
    (1, "bepe", 500, 0.40, 2.40, 0, 8),
    (1, "piab", 800, 0.30, 2.20, 0, 14),
    # Stand 2: Two-species mosaic regen (seed-source affinity + shade response)
    (2, "fasy", 900, 0.40, 2.80, 0, 12),
    (2, "piab", 900, 0.40, 2.80, 0, 14),
    # Stand 3: Rich Plenterwald multi-species regen
    (3, "fasy", 950, 0.40, 2.80, 0, 12),
    (3, "abal", 700, 0.30, 2.40, 0, 15),
    (3, "piab", 650, 0.30, 2.40, 0, 14),
    (3, "acps", 500, 0.50, 3.00, 0, 10),
    (3, "lade", 350, 0.60, 2.80, 0, 9),
    # Stand 4: Diverse mix (pioneers vs climax)
    (4, "bepe", 650, 0.50, 2.80, 0, 8),
    (4, "lade", 550, 0.50, 2.80, 0, 9),
    (4, "pisy", 450, 0.40, 2.50, 0, 11),
    (4, "fasy", 550, 0.30, 2.20, 0, 12),
    (4, "acps", 450, 0.40, 2.60, 0, 10),
    # Stand 5: Light understory regeneration under bimodal dense poles
    (5, "piab", 450, 0.30, 2.00, 0, 14),
    (5, "lade", 300, 0.30, 2.00, 0, 10),
    (5, "pice", 250, 0.25, 1.80, 0, 18),
    # Stand 6: Heavy regeneration + tall saplings (recruitment test in 50% open gaps)
    (6, "piab", 1400, 0.60, 3.40, 0, 12),
    (6, "lade", 1100, 0.70, 3.50, 0, 9),
    (6, "bepe", 800, 0.60, 3.20, 0, 8),
    (6, "pice", 650, 0.50, 3.00, 0, 15),
    (6, "soau", 600, 0.50, 2.80, 0, 10),
    (6, "pimu", 500, 0.30, 1.80, 0, 16),
]

SPECIES_MAPPING_CSV = """species,Birch,Beech,Oak,Spruce,Pine,Larch,Fir,OtherBroadleaf
code,2,3,5,8,9,10,14,16
abal,0,0,0,0.4,0,0,1,0
acps,0.3,0.4,0.3,0,0,0,0,1
bepe,1,0.1,0.2,0,0,0,0,0.4
fasy,0.1,1,0.2,0,0,0,0,0.3
lade,0,0,0,0.1,0.4,1,0,0
piab,0,0,0,1,0.1,0,0.4,0
pice,0,0,0,0.5,0.7,0.3,0.2,0
pimu,0,0,0,0.2,0.8,0.2,0,0
pisy,0,0,0,0.1,1,0.3,0,0
soau,0.4,0.2,0.2,0,0,0,0,0.8
*conifer,0,0,0,0.3,0.3,0.3,0.3,0
*broadleaved,0.3,0.3,0.3,0,0,0,0,0.4
*default,0.2,0.2,0.2,0.2,0.2,0.2,0.2,0.2
"""


def read_asc(path: Path):
    lines = path.read_text().splitlines()
    header = lines[:6]
    rows = [[int(float(v)) for v in ln.split()] for ln in lines[6:]]
    return header, rows


def write_asc(path: Path, header, grid, fmt="{:.1f}"):
    out = list(header)
    for row in grid:
        out.append(" ".join(fmt.format(v) if isinstance(v, float) else str(int(v)) for v in row))
    path.write_text("\n".join(out) + "\n")


def smooth_field(nrows, ncols, seed):
    """Smooth spatial scalar field in [0, 1] using sinusoidal modes + low local jitter."""
    rng = random.Random(seed)
    field = [[0.0] * ncols for _ in range(nrows)]
    import math
    p1, p2, p3 = rng.uniform(0, 6.28), rng.uniform(0, 6.28), rng.uniform(0, 6.28)
    for r in range(nrows):
        for c in range(ncols):
            v = (
                0.5
                + 0.25 * math.sin(0.55 * c + 0.35 * r + p1)
                + 0.18 * math.cos(0.40 * c - 0.60 * r + p2)
                + 0.12 * math.sin(0.95 * c + 0.85 * r + p3)
                + rng.gauss(0.0, 0.06)
            )
            field[r][c] = max(0.0, min(1.0, v))
    return field


def base_pixel_maps(stand_grid, rng):
    """Build baseline coherent height & species maps per stand pixel, plus closed-canopy variants."""
    nrows = len(stand_grid)
    ncols = len(stand_grid[0])

    # Collect sorted pixel list per stand for exact fractional gap assignment
    stand_pixels = {}
    for r in range(nrows):
        for c in range(ncols):
            sid = stand_grid[r][c]
            stand_pixels.setdefault(sid, []).append((r, c))

    gap_field = smooth_field(nrows, ncols, 101)
    sp_field = smooth_field(nrows, ncols, 202)
    h_noise = [[rng.gauss(0.0, 1.0) for _ in range(ncols)] for _ in range(nrows)]

    # Deterministic per-stand spatial patches: gap mask and coherent species assignment
    is_gap = [[False] * ncols for _ in range(nrows)]
    gap_fracs = {1: 0.20, 2: 0.0, 3: 0.12, 4: 0.15, 5: 0.10, 6: 0.50}
    for sid, frac in gap_fracs.items():
        pts = sorted(stand_pixels.get(sid, []), key=lambda rc: gap_field[rc[0]][rc[1]])
        k = int(round(frac * len(pts)))
        for r, c in pts[:k]:
            is_gap[r][c] = True

    heights_gaps = [[0.0] * ncols for _ in range(nrows)]
    heights_closed = [[0.0] * ncols for _ in range(nrows)]
    species_clean = [[CLS_SPRUCE] * ncols for _ in range(nrows)]

    for r in range(nrows):
        for c in range(ncols):
            sid = stand_grid[r][c]
            u = sp_field[r][c]
            n = h_noise[r][c]
            gap = is_gap[r][c]

            if sid == 1:
                hc = max(18.0, 23.0 + 1.2 * n)
                sp = CLS_SPRUCE
            elif sid == 2:
                # Coherent spatial separation: 60% Spruce, 40% Beech
                if u < 0.60:
                    sp = CLS_SPRUCE
                    hc = max(20.0, 26.0 + 1.4 * n)
                else:
                    sp = CLS_BEECH
                    hc = max(21.0, 27.5 + 1.4 * n)
            elif sid == 3:
                # Complex Plenterwald: tall Fir/Spruce domes, Beech mid/top patches, OtherBL pockets
                if u < 0.34:
                    sp = CLS_FIR
                    hc = max(24.0, 31.0 + 1.8 * n)
                elif u < 0.62:
                    sp = CLS_BEECH
                    hc = max(14.0, 27.0 + 3.0 * n) if gap_field[r][c] > 0.45 else max(8.0, 13.0 + 2.0 * n)
                elif u < 0.84:
                    sp = CLS_SPRUCE
                    hc = max(18.0, 24.5 + 2.2 * n)
                else:
                    sp = CLS_OTHER_BL
                    hc = max(14.0, 19.0 + 1.8 * n)
            elif sid == 4:
                # 6-species mosaic: sparse tall Beech, Spruce, Larch, Pine, Maple, Birch pockets
                if u < 0.14:
                    sp = CLS_BEECH
                    hc = max(27.0, 32.0 + 1.3 * n)
                elif u < 0.36:
                    sp = CLS_SPRUCE
                    hc = max(22.0, 27.5 + 1.5 * n)
                elif u < 0.54:
                    sp = CLS_LARCH
                    hc = max(20.0, 24.5 + 1.4 * n)
                elif u < 0.72:
                    sp = CLS_PINE
                    hc = max(17.0, 21.0 + 1.3 * n)
                elif u < 0.87:
                    sp = CLS_OTHER_BL
                    hc = max(14.0, 18.5 + 1.2 * n)
                else:
                    sp = CLS_BIRCH
                    hc = max(12.0, 16.5 + 1.2 * n)
            elif sid == 5:
                # Bimodal: 12% sparse tall emergents (~25-30m), 88% young poles (11-14m)
                if sp_field[r][c] < 0.15 and c % 2 == 0:
                    sp = CLS_SPRUCE
                    hc = max(23.0, 28.5 + 1.6 * n)
                elif u < 0.72:
                    sp = CLS_SPRUCE
                    hc = max(9.5, 12.2 + 1.0 * n)
                else:
                    sp = CLS_LARCH
                    hc = max(10.0, 13.0 + 1.0 * n)
            else:  # sid == 6
                if u < 0.42:
                    sp = CLS_SPRUCE
                    hc = max(18.0, 23.0 + 1.5 * n)
                elif u < 0.72:
                    sp = CLS_LARCH
                    hc = max(17.0, 21.5 + 1.4 * n)
                else:
                    sp = CLS_PINE
                    hc = max(16.0, 19.5 + 1.3 * n)

            heights_closed[r][c] = round(hc, 1)
            heights_gaps[r][c] = 0.0 if gap else round(hc, 1)
            species_clean[r][c] = sp

    return heights_gaps, heights_closed, species_clean


def main():
    INIT_DIR.mkdir(parents=True, exist_ok=True)
    rng = random.Random(2026)

    # 1. Write init_trees.csv and init_saplings.csv
    with (INIT_DIR / "init_trees.csv").open("w") as f:
        f.write("stand_id;species;count;dbh_from;dbh_to;hd;age\n")
        for row in TREE_ROWS:
            f.write(";".join(str(x) for x in row) + "\n")

    with (INIT_DIR / "init_saplings.csv").open("w") as f:
        f.write("stand_id;species;count;height_from;height_to;age;age4m\n")
        for row in SAPLING_ROWS:
            f.write(";".join(str(x) for x in row) + "\n")

    # 2. Write species_mapping.csv
    (INIT_DIR / "species_mapping.csv").write_text(SPECIES_MAPPING_CSV)

    # 3. Generate the 5 RS map scenarios at 10m
    header, stand_grid = read_asc(STAND_GRID_PATH)
    nrows, ncols = len(stand_grid), len(stand_grid[0])
    h_gaps, h_closed, sp_clean = base_pixel_maps(stand_grid, rng)

    all_classes = [CLS_BIRCH, CLS_BEECH, CLS_SPRUCE, CLS_PINE, CLS_LARCH, CLS_FIR, CLS_OTHER_BL]

    # Scenario A: well_fitting_gaps (~10% mild RS species confusion)
    sp_well = [row[:] for row in sp_clean]
    for r in range(nrows):
        for c in range(ncols):
            if rng.random() < 0.10:
                sp_well[r][c] = rng.choice(all_classes)

    # Scenario B: well_fitting_closed (same species, no gap zeros)
    sp_closed = [row[:] for row in sp_well]

    # Scenario C & D: scaled heights
    h_low = [[round(0.70 * v, 1) for v in row] for row in h_gaps]
    h_high = [[round(1.45 * v, 1) for v in row] for row in h_gaps]

    # Scenario E: species_off (40% misclassified + 20% orphan Oak class 5 not in inventory)
    sp_off = [row[:] for row in sp_clean]
    for r in range(nrows):
        for c in range(ncols):
            p = rng.random()
            if p < 0.20:
                sp_off[r][c] = CLS_OAK  # orphan everywhere
            elif p < 0.60:
                choices = [x for x in all_classes if x != sp_clean[r][c]]
                sp_off[r][c] = rng.choice(choices)

    scenarios = {
        "well_fitting_gaps": (h_gaps, sp_well),
        "well_fitting_closed": (h_closed, sp_closed),
        "heights_too_low": (h_low, sp_well),
        "heights_too_high": (h_high, sp_well),
        "species_off": (h_gaps, sp_off),
    }
    for name, (hg, sg) in scenarios.items():
        write_asc(INIT_DIR / f"rs_{name}_height.asc", header, hg, fmt="{:.1f}")
        write_asc(INIT_DIR / f"rs_{name}_species.asc", header, sg, fmt="{:d}")

    print(f"Generated eval inputs in {INIT_DIR} ({len(scenarios)} RS scenarios, {ncols}x{nrows} grid).")


if __name__ == "__main__":
    main()
