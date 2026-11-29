#!/usr/bin/env python3
"""Systematic evaluation workbench for iLand tree and sapling placement."""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import csv
import math
import os
import random
import re
import sqlite3
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

EVAL_DIR = Path(__file__).resolve().parent
REPO_ROOT = EVAL_DIR.parent.parent
PROJECT_XML = EVAL_DIR / "project_eval.xml"
STAND_GRID_PATH = REPO_ROOT / "tests" / "fixtures" / "bgd_mini" / "gis" / "stand_grid.asc"
INIT_DIR = EVAL_DIR / "init"
OUTPUT_DIR = EVAL_DIR / "output"
DEFAULT_BINARY = REPO_ROOT / "src" / "ilandc" / "build" / "release" / "ilandc"

SCENARIOS = [
    "well_fitting_gaps",
    "well_fitting_closed",
    "heights_too_low",
    "heights_too_high",
    "species_off",
]

TREATMENT_ORDER = ["baseline_legacy", "legacy_height_only", "height_only", "species_only", "full_default"]

# bgd_mini lightResponseClass values (for StandInitMath::adultReinekeR and intolerance stratification)
LIGHT_RESPONSE_CLASS = {
    "bepe": 1.0,
    "lade": 1.5,
    "pimu": 1.72,
    "pisy": 2.0,
    "soau": 2.73,
    "pice": 2.8,
    "piab": 3.2,
    "acps": 3.73,
    "abal": 5.0,
    "fasy": 5.0,
}
INTOLERANT_SPECIES = {sp for sp, lrc in LIGHT_RESPONSE_CLASS.items() if lrc <= 2.5}

INIT_STD_RE = re.compile(
    r"Stand initialization:\s+\d+\s+stands,\s+(\d+)\s+trees placed in\s+(\d+)\s+ms"
    r"(?:,\s+canopy species match:\s+([\d.]+)%\s+exact,\s+([\d.]+)%\s+similar,\s+([\d.]+)%\s+mismatch)?"
    r"(?:,\s+height fallbacks:\s+(\d+)\s+\(([\d.]+)%\))?"
)
INIT_SAP_RE = re.compile(
    r"Sapling initialization:\s+\d+\s+stands,\s+(\d+)\s+cohorts created \(target (\d+)\) in\s+(\d+)\s+ms\."
)


def read_asc_grid(path: Path, dtype=float):
    """Read ESRI ASCII raster into South-to-North row-indexed [gy][gx] array."""
    lines = path.read_text().splitlines()
    vals = [[dtype(v) for v in ln.split()] for ln in lines[6:]]
    # Row 0 in ESRI ASCII is North; reverse so index 0 is South (gy = int(y // 10)).
    return list(reversed(vals))


def read_lif_world_grid(path: Path, target_nx: int = 200, target_ny: int = 100, origin_x: float = 0.0, origin_y: float = 0.0):
    """Read buffered ESRI ASCII LIF grid and crop to project extent [origin..origin+target*cellsize)."""
    lines = path.read_text().splitlines()
    hdr = {}
    for ln in lines[:6]:
        parts = ln.split()
        if len(parts) >= 2:
            hdr[parts[0].lower()] = float(parts[1])
    xll = hdr.get("xllcorner", 0.0)
    yll = hdr.get("yllcorner", 0.0)
    cellsize = hdr.get("cellsize", 2.0)
    ox = int(round((origin_x - xll) / cellsize))
    oy = int(round((origin_y - yll) / cellsize))
    rows_s2n = list(reversed([[float(v) for v in ln.split()] for ln in lines[6:]]))
    return [rows_s2n[oy + ly][ox : ox + target_nx] for ly in range(target_ny)]


def load_species_mapping(path: Path):
    """Load CSV affinity matrix and derive primary RS class code per iLand species."""
    rows = list(csv.reader(path.read_text().splitlines()))
    header = [h.strip() for h in rows[0]]
    sp_col = next((i for i, h in enumerate(header) if h.lower() == "species"), 0)
    class_cols = [i for i in range(len(header)) if i != sp_col]

    code_row = next(r for r in rows[1:] if r and r[sp_col].strip().lower() in ("code", "_code"))
    col_codes = [int(code_row[c].strip()) for c in class_cols]
    code_to_name = {int(code_row[c].strip()): header[c] for c in class_cols}

    affinity = {}  # (species, code) -> float
    primary_class = {}
    for r in rows[1:]:
        if not r:
            continue
        sp = r[sp_col].strip()
        if not sp or sp.startswith("#") or sp.lower() in ("code", "_code", "*conifer", "*broadleaved", "*broadleaf", "*default"):
            continue
        best_code, best_val = col_codes[0], -1.0
        for c, code in zip(class_cols, col_codes):
            val = float(r[c].strip())
            affinity[(sp, code)] = val
            if val > best_val:
                best_val = val
                best_code = code
        primary_class[sp] = best_code
    return affinity, primary_class, col_codes, code_to_name


def adult_reineke_r(species: str) -> float:
    lrc = max(1.0, min(5.0, LIGHT_RESPONSE_CLASS.get(species, 3.0)))
    return 800.0 + 100.0 * (lrc - 1.0)


def reineke_load(dbh_cm: float, species: str) -> float:
    r_adult = adult_reineke_r(species)
    return ((max(dbh_cm, 0.25) / 25.0) ** 1.605) / (r_adult / 100.0)


def quantile(sorted_vals, q: float):
    if not sorted_vals:
        return math.nan
    idx = q * (len(sorted_vals) - 1)
    lo = int(math.floor(idx))
    hi = int(math.ceil(idx))
    if lo == hi:
        return sorted_vals[lo]
    frac = idx - lo
    return sorted_vals[lo] * (1.0 - frac) + sorted_vals[hi] * frac


def safe_mean(vals):
    clean = [v for v in vals if v is not None and not math.isnan(v)]
    return statistics.fmean(clean) if clean else math.nan


def safe_stdev(vals):
    clean = [v for v in vals if v is not None and not math.isnan(v)]
    return statistics.stdev(clean) if len(clean) >= 2 else math.nan


def pearson_corr(xs, ys):
    if len(xs) < 2:
        return math.nan
    mx = statistics.fmean(xs)
    my = statistics.fmean(ys)
    num = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
    denx = sum((x - mx) ** 2 for x in xs)
    deny = sum((y - my) ** 2 for y in ys)
    den = math.sqrt(denx * deny)
    return (num / den) if den > 1e-12 else math.nan


def cohens_kappa(y_true, y_pred):
    """Unweighted Cohen's kappa across paired categorical labels."""
    n = len(y_true)
    if n == 0:
        return math.nan
    labels = sorted(set(y_true) | set(y_pred))
    agree = sum(1 for a, b in zip(y_true, y_pred) if a == b)
    po = agree / n
    pe = sum((y_true.count(k) / n) * (y_pred.count(k) / n) for k in labels)
    return (po - pe) / (1.0 - pe) if (1.0 - pe) > 1e-12 else 1.0


def build_base_treatment_params(scenario: str, treatment: str):
    """Return XML override dict for a core treatment on a scenario."""
    base = {
        "model.initialization.heightGrid.fileName": f"rs_{scenario}_height.asc",
        "model.initialization.speciesGrid.fileName": f"rs_{scenario}_species.asc",
        "model.initialization.heightGrid.legacyMode": "false",
        "model.initialization.heightGrid.fitFormula": "polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0.10, 1.75,0)",
        "model.initialization.speciesGrid.canopyWeightFormula": "polygon(x, 0.3,0, 0.7,1)",
        "model.initialization.speciesGrid.weight": "0.98",
        "model.initialization.speciesGrid.normalizeOrphanClasses": "true",
        "model.initialization.stockingCap": "1.2",
        "model.initialization.saplings.lightFormula": "polygon(x, 0,0.05, 0.1,0.7, 0.4,1)",
        "model.initialization.saplings.seedSourceWeight": "0.45",
        "model.initialization.saplings.maxRepresentedStems": "10000",
    }
    if treatment == "baseline_legacy":
        base.update(
            {
                "model.initialization.heightGrid.enabled": "false",
                "model.initialization.speciesGrid.enabled": "false",
                "model.initialization.saplings.lightFormula": "",
                "model.initialization.saplings.seedSourceWeight": "1.0",
            }
        )
    elif treatment == "legacy_height_only":
        base.update(
            {
                "model.initialization.heightGrid.enabled": "true",
                "model.initialization.heightGrid.legacyMode": "true",
                "model.initialization.speciesGrid.enabled": "false",
                "model.initialization.saplings.lightFormula": "",
                "model.initialization.saplings.seedSourceWeight": "1.0",
            }
        )
    elif treatment == "height_only":
        base.update(
            {
                "model.initialization.heightGrid.enabled": "true",
                "model.initialization.speciesGrid.enabled": "false",
            }
        )
    elif treatment == "species_only":
        base.update(
            {
                "model.initialization.heightGrid.enabled": "false",
                "model.initialization.speciesGrid.enabled": "true",
            }
        )
    elif treatment == "full_default":
        base.update(
            {
                "model.initialization.heightGrid.enabled": "true",
                "model.initialization.speciesGrid.enabled": "true",
            }
        )
    else:
        raise ValueError(f"Unknown treatment: {treatment}")
    return base


def make_specs(mode: str, sweep_name: str, replicates: int):
    """Build simulation run specs (deduplicated by parameter signature + seed) and evaluation views."""
    sim_jobs = {}  # (param_key, seed) -> job dict
    eval_views = []  # (meta_dict, param_key, seed)

    def register(group, treatment, sweep_param, sweep_val, scenario, seed, params):
        param_key = tuple(sorted(params.items()))
        job_id = (param_key, seed)
        if job_id not in sim_jobs:
            sim_jobs[job_id] = {
                "job_idx": len(sim_jobs),
                "seed": seed,
                "params": params,
            }
        eval_views.append(
            {
                "group": group,
                "treatment": treatment,
                "sweep_param": sweep_param,
                "sweep_val": str(sweep_val),
                "scenario": scenario,
                "seed": seed,
                "job_id": job_id,
            }
        )

    seeds = [12345 + 1000 * r for r in range(replicates)]

    if mode in ("core", "all"):
        for rep_idx, seed in enumerate(seeds):
            # Baseline only depends on seed; evaluate against all 5 scenarios' RS rasters
            base_params = build_base_treatment_params("well_fitting_gaps", "baseline_legacy")
            for sc in SCENARIOS:
                register("core", "baseline_legacy", "core", "baseline", sc, seed, base_params)
            for sc in SCENARIOS:
                for tr in ("legacy_height_only", "height_only", "species_only", "full_default"):
                    params = build_base_treatment_params(sc, tr)
                    register("core", tr, "core", tr, sc, seed, params)

    if mode in ("sweep", "all"):
        do_all = sweep_name == "all"

        if do_all or sweep_name == "species_weight":
            for sc in ("well_fitting_gaps", "heights_too_low", "species_off"):
                for w in (0.5, 0.8, 0.9, 0.95, 0.98, 1.0):
                    for seed in seeds:
                        p = build_base_treatment_params(sc, "full_default")
                        p["model.initialization.speciesGrid.weight"] = f"{w}"
                        register("sweep", f"sp_weight={w}", "species_weight", w, sc, seed, p)

        if do_all or sweep_name == "stocking_cap":
            for cap in (0.0, 0.8, 1.0, 1.2, 1.5, 2.0):
                for seed in seeds:
                    p = build_base_treatment_params("well_fitting_gaps", "full_default")
                    p["model.initialization.stockingCap"] = f"{cap}"
                    register("sweep", f"cap={cap}", "stocking_cap", cap, "well_fitting_gaps", seed, p)

        if do_all or sweep_name == "orphan":
            for norm in ("false", "true"):
                for seed in seeds:
                    p = build_base_treatment_params("species_off", "full_default")
                    p["model.initialization.speciesGrid.normalizeOrphanClasses"] = norm
                    register("sweep", f"orphan={norm}", "orphan", norm, "species_off", seed, p)

        if do_all or sweep_name == "canopy_formula":
            formulas = [
                ("flat_1", "1"),
                ("default_0.3_0.7", "polygon(x, 0.3,0, 0.7,1)"),
                ("steep_0.5_0.85", "polygon(x, 0.5,0, 0.85,1)"),
            ]
            for sc in ("well_fitting_gaps", "heights_too_high"):
                for label, expr in formulas:
                    for seed in seeds:
                        p = build_base_treatment_params(sc, "full_default")
                        p["model.initialization.speciesGrid.canopyWeightFormula"] = expr
                        register("sweep", f"canopy={label}", "canopy_formula", label, sc, seed, p)

        if do_all or sweep_name == "saplings":
            sap_cfgs = [
                ("legacy_sap_uncapped", "", "1.0", "0"),
                ("legacy_sap", "", "1.0", "10000"),
                ("light_only", "polygon(x, 0,0.05, 0.1,0.7, 0.4,1)", "1.0", "10000"),
                ("light_and_seed", "polygon(x, 0,0.05, 0.1,0.7, 0.4,1)", "0.45", "10000"),
            ]
            for label, lf, ssw, mrs in sap_cfgs:
                for seed in seeds:
                    p = build_base_treatment_params("well_fitting_gaps", "full_default")
                    p["model.initialization.saplings.lightFormula"] = lf
                    p["model.initialization.saplings.seedSourceWeight"] = ssw
                    p["model.initialization.saplings.maxRepresentedStems"] = mrs
                    register("sweep", f"sap={label}", "saplings", label, "well_fitting_gaps", seed, p)

    return list(sim_jobs.values()), eval_views


def run_ilandc_job(job, binary: Path, years: int, tmp_dir: Path):
    """Execute one ilandc simulation and return its SQLite DB path + parsed init log stats."""
    db_path = tmp_dir / f"sim_{job['job_idx']:04d}.sqlite"
    log_path = tmp_dir / f"sim_{job['job_idx']:04d}.log"
    lif_path = None
    js_path = None
    cmd = [
        str(binary),
        str(PROJECT_XML),
        str(years),
        f"system.database.out={db_path}",
        f"system.logging.logFile={log_path}",
        f"system.settings.randomSeed={job['seed']}",
    ]
    if job.get("dump_lif"):
        lif_path = tmp_dir / f"lif_{job['job_idx']:04d}.asc"
        js_path = tmp_dir / f"dump_lif_{job['job_idx']:04d}.js"
        js_path.write_text(f"function onAfterCreate() {{\n  Globals.gridToFile('lif', '{lif_path.as_posix()}');\n}}\n")
        cmd.append(f"system.javascript.fileName={js_path}")
    for k, v in job["params"].items():
        cmd.append(f"{k}={v}")

    t0 = time.monotonic()
    res = subprocess.run(cmd, cwd=str(REPO_ROOT), capture_output=True, text=True, check=False)
    elapsed_s = time.monotonic() - t0
    if res.returncode != 0 or not db_path.exists():
        raise RuntimeError(
            f"ilandc failed (rc={res.returncode}) for job {job['job_idx']}:\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )

    output_text = res.stdout + "\n" + res.stderr
    log_stats = {"sim_wall_s": elapsed_s, "init_trees_ms": math.nan, "init_saps_ms": math.nan, "log_fb_pct": 0.0}
    m = INIT_STD_RE.search(output_text)
    if m:
        log_stats["init_trees_ms"] = float(m.group(2))
        if m.group(7) is not None:
            log_stats["log_fb_pct"] = float(m.group(7))
    m_sap = INIT_SAP_RE.search(output_text)
    if m_sap:
        log_stats["init_saps_ms"] = float(m_sap.group(3))

    return {"db_path": db_path, "lif_path": lif_path, "js_path": js_path, "log_stats": log_stats}


def compute_metrics_for_subset(
    stand_filter,
    stand_map,
    rs_h,
    rs_sp,
    affinity,
    primary_class,
    y0_trees,
    y1_light,
    mort5_events,
    recruits_y5,
    recruits_y10,
    sap_rows,
):
    """Compute the 4 quantitative eval metrics either overall (stand_filter=None) or per stand."""
    # Filter trees and pixels to target stand scope
    if stand_filter is None:
        t0 = list(y0_trees.values())
        ids_scope = set(y0_trees.keys())
        pixels = [(gx, gy) for gy in range(20) for gx in range(40) if stand_map[gy][gx] > 0]
    else:
        t0 = [tr for tr in y0_trees.values() if tr["sid"] == stand_filter]
        ids_scope = {tr["id"] for tr in t0}
        pixels = [(gx, gy) for gy in range(20) for gx in range(40) if stand_map[gy][gx] == stand_filter]

    # --- 1. Year-1 Light Response ---
    lr_vals, lri_vals, stress_vals = [], [], []
    lr_intol = []
    for tid in ids_scope:
        if tid in y1_light:
            sp, lr, lri, stress = y1_light[tid]
            lr_vals.append(lr)
            lri_vals.append(lri)
            stress_vals.append(stress)
            if sp in INTOLERANT_SPECIES:
                lr_intol.append(lr)

    lr_sorted = sorted(lr_vals)
    stress_sorted = sorted(stress_vals)
    lr_intol_sorted = sorted(lr_intol)

    # --- 2. Early Mortality (Years 1..5) ---
    n0 = len(t0)
    ba0 = sum(tr["ba"] for tr in t0)
    n0_small = sum(1 for tr in t0 if tr["h"] < 12.0)
    n0_intol = sum(1 for tr in t0 if tr["sp"] in INTOLERANT_SPECIES)

    dead_scope = [y0_trees[tid] for tid in mort5_events if tid in ids_scope]
    n_dead = len(dead_scope)
    ba_dead = sum(tr["ba"] for tr in dead_scope)
    n_dead_small = sum(1 for tr in dead_scope if tr["h"] < 12.0)
    n_dead_intol = sum(1 for tr in dead_scope if tr["sp"] in INTOLERANT_SPECIES)

    # --- 3. Regeneration Success (Years 0, 5, 10) ---
    def sap_stats(yr):
        sub = [s for s in sap_rows[yr] if stand_filter is None or s["sid"] == stand_filter]
        cohorts = len(sub)
        stems = sum(s["n_rep"] for s in sub)
        h_mean = safe_mean([s["h"] for s in sub])
        in_gap_pct = (100.0 * sum(1 for s in sub if rs_h[s["gy"]][s["gx"]] < 2.0) / cohorts) if cohorts else math.nan
        intol_cohorts = sum(1 for s in sub if s["sp"] in INTOLERANT_SPECIES)
        return cohorts, stems, h_mean, in_gap_pct, intol_cohorts

    c0, st0, h0_s, sap_gap_y0, ci0 = sap_stats(0)
    c5, st5, h5_s, _, ci5 = sap_stats(5)
    c10, st10, h10_s, _, ci10 = sap_stats(10)

    rec5 = sum(1 for r in recruits_y5 if stand_filter is None or r["sid"] == stand_filter)
    rec10 = sum(1 for r in recruits_y10 if stand_filter is None or r["sid"] == stand_filter)
    rec10_intol = sum(1 for r in recruits_y10 if (stand_filter is None or r["sid"] == stand_filter) and r["sp"] in INTOLERANT_SPECIES)

    # --- 4. Fit with RS Input Data (Year 0) ---
    by_px = {}
    for tr in t0:
        by_px.setdefault((tr["gx"], tr["gy"]), []).append(tr)

    gap_pixels = [(gx, gy) for gx, gy in pixels if rs_h[gy][gx] < 2.0]
    forested_pixels = [(gx, gy) for gx, gy in pixels if rs_h[gy][gx] >= 2.0]

    gap_pres_pct = (
        100.0 * sum(1 for px in gap_pixels if len(by_px.get(px, ())) == 0) / len(gap_pixels)
        if gap_pixels
        else math.nan
    )

    h_err_sq, h_err_abs, h_bias_list, h_true_list, h_sim_list = [], [], [], [], []
    loads_forested = []
    px_true_cls, px_pred_cls = [], []

    for gx, gy in forested_pixels:
        htrue = rs_h[gy][gx]
        plist = by_px.get((gx, gy), ())
        hsim = max((tr["h"] for tr in plist), default=0.0)
        err = hsim - htrue
        h_err_sq.append(err * err)
        h_err_abs.append(abs(err))
        h_bias_list.append(err)
        h_true_list.append(htrue)
        h_sim_list.append(hsim)

        px_load = sum(reineke_load(tr["dbh"], tr["sp"]) for tr in plist)
        loads_forested.append(px_load)

        if plist and rs_sp[gy][gx] > 0:
            tallest = max(plist, key=lambda tr: tr["h"])
            if tallest["sp"] in primary_class:
                px_true_cls.append(rs_sp[gy][gx])
                px_pred_cls.append(primary_class[tallest["sp"]])

    # Tree-level upper canopy species agreement (trees >= 0.7 * h_rs on non-gap pixels)
    n_can, n_exact, n_sim, n_mis = 0, 0, 0, 0
    for tr in t0:
        htrue = rs_h[tr["gy"]][tr["gx"]]
        code = rs_sp[tr["gy"]][tr["gx"]]
        if htrue > 0.0 and code > 0 and tr["h"] >= 0.7 * htrue:
            aff = affinity.get((tr["sp"], code), 0.0)
            n_can += 1
            if aff >= 0.9:
                n_exact += 1
            elif aff >= 0.2:
                n_sim += 1
            else:
                n_mis += 1

    loads_sorted = sorted(loads_forested)
    l_mean = safe_mean(loads_forested)
    l_sd = safe_stdev(loads_forested)

    return {
        "n_trees_y0": n0,
        "lr_mean": safe_mean(lr_vals),
        "lr_p05": quantile(lr_sorted, 0.05),
        "lr_p10": quantile(lr_sorted, 0.10),
        "lr_lt01_pct": 100.0 * sum(1 for v in lr_vals if v < 0.1) / len(lr_vals) if lr_vals else math.nan,
        "lr_lt02_pct": 100.0 * sum(1 for v in lr_vals if v < 0.2) / len(lr_vals) if lr_vals else math.nan,
        "lri_mean": safe_mean(lri_vals),
        "stress_y1_mean": safe_mean(stress_vals),
        "stress_y1_p90": quantile(stress_sorted, 0.90),
        "lr_intol_mean": safe_mean(lr_intol),
        "lr_intol_lt02_pct": 100.0 * sum(1 for v in lr_intol if v < 0.2) / len(lr_intol) if lr_intol else math.nan,
        "lr_intol_p10": quantile(lr_intol_sorted, 0.10),
        "mort5_stem_pct": 100.0 * n_dead / n0 if n0 else math.nan,
        "mort5_ba_pct": 100.0 * ba_dead / ba0 if ba0 > 0 else math.nan,
        "mort5_small_pct": 100.0 * n_dead_small / n0_small if n0_small else math.nan,
        "mort5_intol_pct": 100.0 * n_dead_intol / n0_intol if n0_intol else math.nan,
        "sap_cohorts_y0": c0,
        "sap_cohorts_y5": c5,
        "sap_cohorts_y10": c10,
        "sap_stems_y0": st0,
        "sap_stems_y5": st5,
        "sap_stems_y10": st10,
        "sap_surv_y5_pct": 100.0 * c5 / c0 if c0 else math.nan,
        "sap_surv_y10_pct": 100.0 * c10 / c0 if c0 else math.nan,
        "sap_in_gap_y0_pct": sap_gap_y0,
        "sap_h_y0": h0_s,
        "sap_h_y5": h5_s,
        "sap_h_y10": h10_s,
        "sap_dh_y5": (h5_s - h0_s) if not (math.isnan(h5_s) or math.isnan(h0_s)) else math.nan,
        "sap_intol_cohorts_y5": ci5,
        "sap_intol_surv_y5_pct": 100.0 * ci5 / ci0 if ci0 else math.nan,
        "recruits_y5": rec5,
        "recruits_y10": rec10,
        "recruits_intol_y10": rec10_intol,
        "h_rmse": math.sqrt(safe_mean(h_err_sq)) if h_err_sq else math.nan,
        "h_mae": safe_mean(h_err_abs),
        "h_bias": safe_mean(h_bias_list),
        "h_corr": pearson_corr(h_true_list, h_sim_list),
        "gap_pres_pct": gap_pres_pct,
        "sp_exact_pct": 100.0 * n_exact / n_can if n_can else math.nan,
        "sp_similar_pct": 100.0 * n_sim / n_can if n_can else math.nan,
        "sp_mismatch_pct": 100.0 * n_mis / n_can if n_can else math.nan,
        "sp_kappa": cohens_kappa(px_true_cls, px_pred_cls),
        "load_mean": l_mean,
        "load_p95": quantile(loads_sorted, 0.95),
        "load_max": max(loads_forested) if loads_forested else math.nan,
        "load_cv": (l_sd / l_mean) if (l_mean and not math.isnan(l_sd) and l_mean > 0) else math.nan,
    }


def extract_db_snapshot(db_path: Path, stand_map):
    """Read SQLite simulation tables once into compact Python structures."""
    con = sqlite3.connect(str(db_path))
    cur = con.cursor()

    y0_trees = {}
    for tid, sp, x, y, dbh, h, ba in cur.execute(
        "SELECT id, species, x, y, dbh, height, basalArea FROM tree WHERE year=0"
    ):
        gx = max(0, min(39, int(x // 10)))
        gy = max(0, min(19, int(y // 10)))
        sid = stand_map[gy][gx]
        y0_trees[tid] = {"id": tid, "sid": sid, "sp": sp, "gx": gx, "gy": gy, "dbh": dbh, "h": h, "ba": ba}

    y1_light = {}
    for tid, sp, lr, lri, stress in cur.execute(
        "SELECT id, species, lightResponse, lri, stressIndex FROM tree WHERE year=1"
    ):
        if tid in y0_trees:
            y1_light[tid] = (sp, lr, lri, stress)
    # Include trees that died in year 1 (reason=0) to prevent survivor bias
    for tid, sp, lr, lri, stress in cur.execute(
        "SELECT id, species, lightResponse, lri, stressIndex FROM treeremoved WHERE year=1 AND reason=0"
    ):
        if tid in y0_trees and tid not in y1_light:
            y1_light[tid] = (sp, lr, lri, stress)

    mort5_events = {
        row[0]
        for row in cur.execute("SELECT id FROM treeremoved WHERE year BETWEEN 1 AND 5 AND reason=0")
        if row[0] in y0_trees
    }

    recruits_y5 = []
    recruited_cells_y5 = set()
    for tid, sp, x, y in cur.execute("SELECT id, species, x, y FROM tree WHERE year=5"):
        if tid not in y0_trees:
            gx = max(0, min(39, int(x // 10)))
            gy = max(0, min(19, int(y // 10)))
            lx = max(0, min(199, int(x // 2)))
            ly = max(0, min(99, int(y // 2)))
            recruits_y5.append({"sid": stand_map[gy][gx], "sp": sp})
            recruited_cells_y5.add((lx, ly, sp))
    for tid, sp, x, y in cur.execute("SELECT id, species, x, y FROM treeremoved WHERE year BETWEEN 1 AND 5"):
        if tid not in y0_trees:
            lx = max(0, min(199, int(x // 2)))
            ly = max(0, min(99, int(y // 2)))
            recruited_cells_y5.add((lx, ly, sp))

    recruits_y10 = []
    recruited_cells_y10 = set()
    for tid, sp, x, y in cur.execute("SELECT id, species, x, y FROM tree WHERE year=10"):
        if tid not in y0_trees:
            gx = max(0, min(39, int(x // 10)))
            gy = max(0, min(19, int(y // 10)))
            lx = max(0, min(199, int(x // 2)))
            ly = max(0, min(99, int(y // 2)))
            recruits_y10.append({"sid": stand_map[gy][gx], "sp": sp})
            recruited_cells_y10.add((lx, ly, sp))
    for tid, sp, x, y in cur.execute("SELECT id, species, x, y FROM treeremoved WHERE year BETWEEN 1 AND 10"):
        if tid not in y0_trees:
            lx = max(0, min(199, int(x // 2)))
            ly = max(0, min(99, int(y // 2)))
            recruited_cells_y10.add((lx, ly, sp))

    sap_rows = {0: [], 5: [], 10: []}
    for yr, ru, sp, pos, n_rep, h, age in cur.execute(
        "SELECT year, ru, species, position, n_represented, height, age FROM saplingdetail WHERE year IN (0, 5, 10)"
    ):
        ru_ix = ru % 4
        ru_iy = ru // 4
        cx = pos % 50
        cy = pos // 50
        lx = max(0, min(199, ru_ix * 50 + cx))
        ly = max(0, min(99, ru_iy * 50 + cy))
        gx = max(0, min(39, lx // 5))
        gy = max(0, min(19, ly // 5))
        sap_rows[yr].append(
            {"sid": stand_map[gy][gx], "sp": sp, "gx": gx, "gy": gy, "lx": lx, "ly": ly, "n_rep": n_rep, "h": h, "age": age}
        )

    con.close()
    return {
        "y0_trees": y0_trees,
        "y1_light": y1_light,
        "mort5_events": mort5_events,
        "recruits_y5": recruits_y5,
        "recruits_y10": recruits_y10,
        "recruited_cells_y5": recruited_cells_y5,
        "recruited_cells_y10": recruited_cells_y10,
        "sap_rows": sap_rows,
    }


def aggregate_rows(rows, group_cols, metric_cols):
    """Aggregate metric columns by mean across replicates."""
    buckets = {}
    for r in rows:
        key = tuple(r[c] for c in group_cols)
        buckets.setdefault(key, []).append(r)

    agg = []
    for key, grp in buckets.items():
        out = dict(zip(group_cols, key))
        out["n_reps"] = len(grp)
        for mc in metric_cols:
            out[mc] = safe_mean([g[mc] for g in grp])
        agg.append(out)
    return agg


def write_csv(path: Path, rows, fieldnames):
    with path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fieldnames)
        w.writeheader()
        for r in rows:
            fmt_row = {}
            for k in fieldnames:
                v = r.get(k, "")
                if isinstance(v, float):
                    fmt_row[k] = "" if math.isnan(v) else f"{v:.4f}"
                else:
                    fmt_row[k] = v
            w.writerow(fmt_row)


def fmt_val(v, digits=2):
    if v is None or (isinstance(v, float) and math.isnan(v)):
        return "—"
    return f"{v:.{digits}f}"


def generate_markdown_report(path: Path, core_agg, stand_agg, sweep_agg, eval_views, years: int, reps: int):
    lines = [
        "# Tree & Sapling Placement Evaluation Report",
        "",
        f"Evaluated on the uniform-montane 8 ha `bgd_mini` setup (6 contrasting stands, {years} simulation years, {reps} replicates per condition).",
        "",
        "## 1. Core Comparison Across RS Scenarios",
        "",
        "Metrics compare the legacy baseline (`baseline_legacy`, uniform random within stand + random saplings) and legacy rejection-sampling height grid (`legacy_height_only`, same new default `fitFormula`) against weighted height-only, species-only, and combined placement (`full_default`). All core treatments share `saplings.maxRepresentedStems = 10000` (equal initial sapling cohort counts) so regeneration differences reflect spatial placement alone.",
        "",
        "| Scenario | Treatment | Y1 LR `<0.2` (%) | Intol LR `<0.2` (%) | 5y Mort (%) | 5y Intol Mort (%) | Sap Surv Y5 (%) | Recruits Y10 | H RMSE (m) | Gap Pres (%) | Sp Exact (%) | Sp Kappa | Load P95 / Max |",
        "| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |",
    ]
    core_sorted = sorted(
        core_agg,
        key=lambda r: (SCENARIOS.index(r["scenario"]), TREATMENT_ORDER.index(r["treatment"])),
    )
    for r in core_sorted:
        lines.append(
            f"| `{r['scenario']}` | `{r['treatment']}` | "
            f"{fmt_val(r['lr_lt02_pct'], 1)} | {fmt_val(r['lr_intol_lt02_pct'], 1)} | "
            f"{fmt_val(r['mort5_stem_pct'], 1)} | {fmt_val(r['mort5_intol_pct'], 1)} | "
            f"{fmt_val(r['sap_surv_y5_pct'], 1)} | {fmt_val(r['recruits_y10'], 0)} | "
            f"{fmt_val(r['h_rmse'], 2)} | {fmt_val(r['gap_pres_pct'], 1)} | "
            f"{fmt_val(r['sp_exact_pct'], 1)} | {fmt_val(r['sp_kappa'], 2)} | "
            f"{fmt_val(r['load_p95'], 2)} / {fmt_val(r['load_max'], 2)} |"
        )

    lines.extend(
        [
            "",
            "## 2. Per-Stand Breakdown (`well_fitting_gaps`)",
            "",
            "| Stand | Structure | Treatment | Y1 LR `<0.2` (%) | 5y Mort (%) | Sap dH Y5 (m) | Recruits Y10 | H RMSE (m) | Gap Pres (%) | Sp Exact (%) | Load P95 |",
            "| :---: | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |",
        ]
    )
    stand_labels = {
        1: "1: Pure piab + 20% gaps",
        2: "2: piab/fasy mosaic",
        3: "3: 3-layer Plenterwald",
        4: "4: 6-sp + pioneers",
        5: "5: Bimodal dense poles",
        6: "6: Open + 50% gaps",
    }
    wg_stand = [r for r in stand_agg if r["scenario"] == "well_fitting_gaps"]
    wg_stand.sort(key=lambda r: (int(r["stand"]), TREATMENT_ORDER.index(r["treatment"])))
    for r in wg_stand:
        sid = int(r["stand"])
        lines.append(
            f"| {sid} | {stand_labels.get(sid, sid)} | `{r['treatment']}` | "
            f"{fmt_val(r['lr_lt02_pct'], 1)} | {fmt_val(r['mort5_stem_pct'], 1)} | "
            f"{fmt_val(r['sap_dh_y5'], 2)} | {fmt_val(r['recruits_y10'], 0)} | "
            f"{fmt_val(r['h_rmse'], 2)} | {fmt_val(r['gap_pres_pct'], 1)} | "
            f"{fmt_val(r['sp_exact_pct'], 1)} | {fmt_val(r['load_p95'], 2)} |"
        )

    if sweep_agg:
        lines.extend(
            [
                "",
                "## 3. Parameter Sweep Results",
                "",
                "| Sweep | Setting | Scenario | Y1 LR `<0.2` (%) | 5y Mort (%) | Sap Y0 | Recruits Y10 | H RMSE (m) | Gap Pres (%) | Sp Exact (%) | Load Max |",
                "| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |",
            ]
        )
        for r in sweep_agg:
            lines.append(
                f"| `{r['sweep_param']}` | `{r['sweep_val']}` | `{r['scenario']}` | "
                f"{fmt_val(r['lr_lt02_pct'], 1)} | {fmt_val(r['mort5_stem_pct'], 1)} | "
                f"{fmt_val(r['sap_cohorts_y0'], 0)} | {fmt_val(r['recruits_y10'], 0)} | "
                f"{fmt_val(r['h_rmse'], 2)} | "
                f"{fmt_val(r['gap_pres_pct'], 1)} | {fmt_val(r['sp_exact_pct'], 1)} | {fmt_val(r['load_max'], 2)} |"
            )

    path.write_text("\n".join(lines) + "\n")


def _pixel_grid_stats(snap, stand_map):
    """Aggregate Year-0 trees and saplings by 10 m pixel (gx, gy)."""
    pix_trees = {}
    for t in snap["y0_trees"].values():
        pix_trees.setdefault((t["gx"], t["gy"]), []).append(t)

    sap_counts = {}
    for s in snap["sap_rows"][0]:
        key = (s["gx"], s["gy"])
        sap_counts[key] = sap_counts.get(key, 0) + 1

    pix_h = {}
    pix_dbh = {}
    pix_load = {}
    pix_dom_sp = {}
    ny = len(stand_map)
    nx = len(stand_map[0])
    for gy in range(ny):
        for gx in range(nx):
            if stand_map[gy][gx] <= 0:
                continue
            pts = pix_trees.get((gx, gy), [])
            if pts:
                tallest = max(pts, key=lambda t: t["h"])
                pix_h[(gx, gy)] = tallest["h"]
                pix_dbh[(gx, gy)] = max(t["dbh"] for t in pts)
                pix_load[(gx, gy)] = sum(reineke_load(t["dbh"], t["sp"]) for t in pts)
                pix_dom_sp[(gx, gy)] = tallest["sp"]
            else:
                pix_h[(gx, gy)] = 0.0
                pix_dbh[(gx, gy)] = 0.0
                pix_load[(gx, gy)] = 0.0
                pix_dom_sp[(gx, gy)] = None
    return pix_h, pix_dbh, pix_load, pix_dom_sp, sap_counts


def make_diagnostic_plots(plot_dir: Path, diag_snaps, stand_map, rs_cache, affinity, primary_class, code_to_name):
    """Render replicate-0 spatial, height/load, species-by-height, and light/confusion diagnostics."""
    import matplotlib.pyplot as plt
    from matplotlib.collections import LineCollection
    from matplotlib.colors import BoundaryNorm, ListedColormap
    from matplotlib.patches import Patch

    species_order = ["piab", "fasy", "abal", "lade", "pisy", "acps", "bepe", "pice", "soau", "pimu"]
    sp_palette = {
        "piab": "#1b9e77",
        "fasy": "#d62728",
        "abal": "#0b5345",
        "lade": "#f39c12",
        "pisy": "#8c564b",
        "acps": "#9467bd",
        "bepe": "#17becf",
        "pice": "#1f77b4",
        "soau": "#e377c2",
        "pimu": "#7f7f7f",
    }
    ny, nx = len(stand_map), len(stand_map[0])
    pix_stats_cache = {}
    for k, snap in diag_snaps.items():
        pix_stats_cache[k] = _pixel_grid_stats(snap, stand_map)

    # ------------------------------------------------------------------
    # Diag 1: Height 1:1 scatter (color=max DBH) & Reineke load scatter (color=Stand)
    # ------------------------------------------------------------------
    cols_spec = [
        ("well_fitting_gaps", "baseline_legacy", "Legacy baseline\n(well_fitting_gaps)"),
        ("well_fitting_gaps", "legacy_height_only", "Legacy height_only\n(well_fitting_gaps)"),
        ("well_fitting_gaps", "full_default", "RS full_default\n(well_fitting_gaps)"),
        ("heights_too_low", "full_default", "RS full_default\n(heights_too_low, CHM 0.7x)"),
    ]
    if all((sc, tr) in diag_snaps for sc, tr, _ in cols_spec):
        fig, axes = plt.subplots(2, len(cols_spec), figsize=(16.8, 8.8), dpi=150)
        stand_cmap = plt.get_cmap("tab10")
        all_dbhs = [
            dbh
            for sc, tr, _ in cols_spec
            for dbh in pix_stats_cache[(sc, tr)][1].values()
            if dbh > 0
        ]
        max_dbh = max(all_dbhs) if all_dbhs else 55.0
        min_dbh = min(all_dbhs) if all_dbhs else 5.0
        max_rs_h = max(
            rs_cache[sc][0][gy][gx]
            for sc, _, _ in cols_spec
            for gy in range(ny)
            for gx in range(nx)
            if stand_map[gy][gx] > 0
        )
        max_real_h = max(
            max(pix_stats_cache[(sc, tr)][0].values()) for sc, tr, _ in cols_spec
        )
        max_h_lim = max(max_rs_h, max_real_h) + 2.0
        max_load_lim = max(
            max(pix_stats_cache[(sc, tr)][2].values()) for sc, tr, _ in cols_spec
        ) + 0.25

        last_sc = None
        for col_i, (sc, tr, col_title) in enumerate(cols_spec):
            snap = diag_snaps[(sc, tr)]
            rs_h, rs_sp = rs_cache[sc]
            pix_h, pix_dbh, pix_load, _, _ = pix_stats_cache[(sc, tr)]
            m_sub = compute_metrics_for_subset(
                None, stand_map, rs_h, rs_sp, affinity, primary_class,
                snap["y0_trees"], snap["y1_light"], snap["mort5_events"],
                snap["recruits_y5"], snap["recruits_y10"], snap["sap_rows"],
            )

            xs_f, ys_f, cs_f = [], [], []
            xs_g, ys_g = [], []
            xs_l, ys_l, ss_l = [], [], []

            for gy in range(ny):
                for gx in range(nx):
                    sid = stand_map[gy][gx]
                    if sid <= 0:
                        continue
                    rsh = rs_h[gy][gx]
                    rh = pix_h[(gx, gy)]
                    ld = pix_load[(gx, gy)]
                    dbh = pix_dbh[(gx, gy)]
                    xs_l.append(rsh)
                    ys_l.append(ld)
                    ss_l.append(sid)
                    if rh > 0:
                        xs_f.append(rsh)
                        ys_f.append(rh)
                        cs_f.append(dbh)
                    else:
                        xs_g.append(rsh)
                        ys_g.append(0.0)

            # Row 1: RS height vs Realized Max Height (color = max DBH)
            ax = axes[0, col_i]
            hx = [0.0, max_h_lim]
            ax.fill_between(
                [0.0, max_h_lim],
                [0.8 * v for v in [0.0, max_h_lim]],
                [min(max_h_lim, 1.1 * v) for v in [0.0, max_h_lim]],
                color="#27ae60",
                alpha=0.10,
                label="fitFormula=1 band (0.8-1.1x)",
            )
            ax.plot(hx, hx, "--", color="#2c3e50", lw=1.2, label="1:1")
            ax.plot([0.0, max_h_lim / 1.25], [0.0, max_h_lim], ":", color="#7f8c8d", lw=1.0, label="1.25x (w=0.1)")
            if xs_g:
                ax.scatter(xs_g, ys_g, s=16, facecolors="none", edgecolors="#7f8c8d", linewidths=0.8, alpha=0.65, zorder=2)
            last_sc = ax.scatter(
                xs_f, ys_f, c=cs_f, cmap="viridis", vmin=min_dbh, vmax=max_dbh,
                s=14, alpha=0.65, edgecolors="none", zorder=3,
            )
            gap_v = m_sub["gap_pres_pct"]
            gap_str = f", Gap={gap_v:.0f}%" if not math.isnan(gap_v) else ""
            ax.text(
                0.04, 0.95, f"RMSE={m_sub['h_rmse']:.2f} m, r={m_sub['h_corr']:.2f}{gap_str}",
                transform=ax.transAxes, va="top", fontsize=8,
                bbox=dict(boxstyle="round,pad=0.25", fc="white", ec="#cccccc", alpha=0.88),
            )
            ax.set_xlim(-1.0, max_h_lim)
            ax.set_ylim(-1.2, max_h_lim)
            ax.set_title(col_title, fontsize=10, fontweight="bold")
            ax.set_xlabel("RS Height (m)", fontsize=9)
            if col_i == 0:
                ax.set_ylabel("Realized Max Placed Height (m)", fontsize=9)
            ax.grid(alpha=0.25)

            # Row 2: RS height vs Pixel Reineke Load (color = Stand)
            ax2 = axes[1, col_i]
            for sid in range(1, 7):
                sx = [xv for xv, s in zip(xs_l, ss_l) if s == sid]
                sy = [yv for yv, s in zip(ys_l, ss_l) if s == sid]
                ax2.scatter(sx, sy, color=stand_cmap(sid - 1), s=14, alpha=0.58, edgecolors="none", label=f"Stand {sid}")
            # Binned mean load trend over forested RS pixels (rsh > 0)
            bin_x, bin_y = [], []
            for b in range(4, int(max_rs_h) + 1, 4):
                vals_b = [yv for xv, yv in zip(xs_l, ys_l) if b <= xv < b + 4 and xv > 0]
                if len(vals_b) >= 5:
                    bin_x.append(b + 2.0)
                    bin_y.append(safe_mean(vals_b))
            if bin_x:
                ax2.plot(bin_x, bin_y, "-o", color="#111111", lw=1.6, ms=3.5, zorder=5)
            ax2.axhline(1.0, color="#7f8c8d", ls=":", lw=1.1)
            ax2.axhline(1.2, color="#c0392b", ls="--", lw=1.2)
            ax2.text(
                0.04, 0.95,
                f"Mean={m_sub['load_mean']:.2f}, P95={m_sub['load_p95']:.2f}, Max={m_sub['load_max']:.2f}",
                transform=ax2.transAxes, va="top", fontsize=8,
                bbox=dict(boxstyle="round,pad=0.25", fc="white", ec="#cccccc", alpha=0.88),
            )
            ax2.set_xlim(-1.0, max_h_lim)
            ax2.set_ylim(-0.1, max_load_lim)
            ax2.set_xlabel("RS Height (m)", fontsize=9)
            if col_i == 0:
                ax2.set_ylabel("Pixel Reineke Load", fontsize=9)
            ax2.grid(alpha=0.25)

        fig.subplots_adjust(left=0.055, right=0.905, top=0.91, bottom=0.11, wspace=0.18, hspace=0.28)
        cbar_ax = fig.add_axes([0.92, 0.555, 0.015, 0.34])
        cbar = fig.colorbar(last_sc, cax=cbar_ax)
        cbar.set_label("Pixel Max DBH (cm)", fontsize=9)
        stand_handles = [
            plt.Line2D([0], [0], marker="o", linestyle="", color=stand_cmap(s - 1), markersize=6, label=f"Stand {s}")
            for s in range(1, 7)
        ]
        stand_handles.extend([
            plt.Line2D([0], [0], color="#c0392b", ls="--", lw=1.2, label="stockingCap (1.2)"),
            plt.Line2D([0], [0], color="#111111", lw=1.6, marker="o", ms=3.5, label="Binned mean"),
        ])
        fig.legend(handles=stand_handles, loc="lower center", bbox_to_anchor=(0.48, 0.015), ncol=8, fontsize=8.5, frameon=True)
        fig.savefig(plot_dir / "diag_height_and_load.png")
        plt.close(fig)

    # ------------------------------------------------------------------
    # Diag 2: Species maps — x = RS Species Class, y = Tree Height, color = species
    # ------------------------------------------------------------------
    sp_panels = [
        ("well_fitting_gaps", "baseline_legacy", "Legacy baseline (well_fitting_gaps)"),
        ("well_fitting_gaps", "full_default", "RS full_default (well_fitting_gaps)"),
        ("species_off", "full_default", "RS full_default (species_off: 40% noise + Oak)"),
    ]
    if all((sc, tr) in diag_snaps for sc, tr, _ in sp_panels):
        fig, axes = plt.subplots(1, 3, figsize=(15.0, 5.8), dpi=150, sharey=True)
        rng = random.Random(42)
        all_h = [t["h"] for sc, tr, _ in sp_panels for t in diag_snaps[(sc, tr)]["y0_trees"].values()]
        max_th = max(all_h) + 2.0 if all_h else 42.0

        for ax, (sc, tr, ptitle) in zip(axes, sp_panels):
            snap = diag_snaps[(sc, tr)]
            rs_h, rs_sp = rs_cache[sc]
            present_codes = sorted({
                rs_sp[gy][gx]
                for gy in range(ny)
                for gx in range(nx)
                if stand_map[gy][gx] > 0 and rs_sp[gy][gx] > 0
            })
            code_to_x = {c: idx for idx, c in enumerate(present_codes)}

            pts = []
            for t in snap["y0_trees"].values():
                code = rs_sp[t["gy"]][t["gx"]]
                if code not in code_to_x:
                    continue
                jit = rng.uniform(-0.34, 0.34)
                pts.append((code_to_x[code] + jit, t["h"], t["sp"]))
            rng.shuffle(pts)

            # Group by species for clean color assignment without repeated lookup overhead
            for sp in species_order:
                sub = [(px, py) for px, py, s in pts if s == sp]
                if not sub:
                    continue
                ax.scatter(
                    [p[0] for p in sub],
                    [p[1] for p in sub],
                    color=sp_palette[sp],
                    s=7,
                    alpha=0.45,
                    edgecolors="none",
                    rasterized=True,
                )

            m_sub = compute_metrics_for_subset(
                None, stand_map, rs_h, rs_sp, affinity, primary_class,
                snap["y0_trees"], snap["y1_light"], snap["mort5_events"],
                snap["recruits_y5"], snap["recruits_y10"], snap["sap_rows"],
            )
            ax.text(
                0.03, 0.96,
                f"Canopy exact={m_sub['sp_exact_pct']:.1f}%, k={m_sub['sp_kappa']:.2f}",
                transform=ax.transAxes, va="top", fontsize=8,
                bbox=dict(boxstyle="round,pad=0.25", fc="white", ec="#cccccc", alpha=0.88),
            )
            for idx in range(len(present_codes) - 1):
                ax.axvline(idx + 0.5, color="#dddddd", lw=0.7)
            ax.set_xticks(range(len(present_codes)))
            ax.set_xticklabels([code_to_name.get(c, str(c)) for c in present_codes], fontsize=8.5, rotation=22, ha="right")
            ax.set_xlim(-0.55, len(present_codes) - 0.45)
            ax.set_ylim(0.0, max_th)
            ax.set_title(ptitle, fontsize=9.5, fontweight="bold")
            ax.set_xlabel("RS Species Class", fontsize=9)
            ax.grid(axis="y", alpha=0.25)

        axes[0].set_ylabel("Placed Tree Height (m)", fontsize=9)
        sp_handles = [
            plt.Line2D([0], [0], marker="o", linestyle="", color=sp_palette[sp], markersize=6.5, label=sp)
            for sp in species_order
        ]
        fig.legend(handles=sp_handles, loc="upper center", bbox_to_anchor=(0.5, 0.99), ncol=10, fontsize=8.5, frameon=True)
        fig.subplots_adjust(left=0.05, right=0.985, top=0.84, bottom=0.16, wspace=0.06)
        fig.savefig(plot_dir / "diag_species_by_height.png")
        plt.close(fig)

    # ------------------------------------------------------------------
    # Diag 3: Spatial 10m maps on well_fitting_gaps (baseline vs full_default)
    # ------------------------------------------------------------------
    if ("well_fitting_gaps", "baseline_legacy") in diag_snaps and ("well_fitting_gaps", "full_default") in diag_snaps:
        rs_h, rs_sp = rs_cache["well_fitting_gaps"]
        base_stats = pix_stats_cache[("well_fitting_gaps", "baseline_legacy")]
        full_stats = pix_stats_cache[("well_fitting_gaps", "full_default")]

        # Build stand boundary segments in metric [0..400] x [0..200] coordinates
        boundary_segs = []
        for gy in range(ny):
            for gx in range(nx):
                s = stand_map[gy][gx]
                x0, y0 = gx * 10.0, gy * 10.0
                if gx + 1 < nx and stand_map[gy][gx + 1] != s:
                    boundary_segs.append([(x0 + 10.0, y0), (x0 + 10.0, y0 + 10.0)])
                if gy + 1 < ny and stand_map[gy + 1][gx] != s:
                    boundary_segs.append([(x0, y0 + 10.0), (x0 + 10.0, y0 + 10.0)])

        def draw_stand_borders(ax):
            if boundary_segs:
                ax.add_collection(LineCollection(boundary_segs, colors="#111111", linewidths=0.9, alpha=0.75))

        fig, axes = plt.subplots(2, 4, figsize=(15.5, 6.8), dpi=150)

        h_arr_rs = [[rs_h[gy][gx] if stand_map[gy][gx] > 0 else math.nan for gx in range(nx)] for gy in range(ny)]
        h_arr_base = [[base_stats[0].get((gx, gy), math.nan) for gx in range(nx)] for gy in range(ny)]
        h_arr_full = [[full_stats[0].get((gx, gy), math.nan) for gx in range(nx)] for gy in range(ny)]
        ld_arr_full = [[full_stats[2].get((gx, gy), math.nan) for gx in range(nx)] for gy in range(ny)]
        sap_arr_full = [[full_stats[4].get((gx, gy), 0) if stand_map[gy][gx] > 0 else math.nan for gx in range(nx)] for gy in range(ny)]

        max_map_h = max(max(full_stats[0].values()), max(base_stats[0].values()), 36.0)
        h_cmap = plt.get_cmap("YlGn").copy()
        h_cmap.set_under("#f7f7f7")

        for ax, arr, ttl in [
            (axes[0, 0], h_arr_rs, "RS Height Map (m)"),
            (axes[0, 1], h_arr_base, "Realized Max H — baseline"),
            (axes[0, 2], h_arr_full, "Realized Max H — full_default"),
        ]:
            im = ax.imshow(arr, origin="lower", extent=[0, 400, 0, 200], cmap=h_cmap, vmin=0.5, vmax=max_map_h, aspect="equal")
            draw_stand_borders(ax)
            ax.set_title(ttl, fontsize=9.5, fontweight="bold")
            fig.colorbar(im, ax=ax, fraction=0.025, pad=0.02)

        max_ld = max(2.2, max(full_stats[2].values()))
        im_ld = axes[0, 3].imshow(ld_arr_full, origin="lower", extent=[0, 400, 0, 200], cmap="magma_r", vmin=0.0, vmax=max_ld, aspect="equal")
        draw_stand_borders(axes[0, 3])
        axes[0, 3].set_title("Reineke Load — full_default", fontsize=9.5, fontweight="bold")
        fig.colorbar(im_ld, ax=axes[0, 3], fraction=0.025, pad=0.02)

        # Bottom row: RS species class & realized canopy species maps + saplings
        class_codes = sorted({rs_sp[gy][gx] for gy in range(ny) for gx in range(nx) if stand_map[gy][gx] > 0 and rs_sp[gy][gx] > 0})
        code_to_cat = {c: i + 1 for i, c in enumerate(class_codes)}
        class_cmap_colors = ["#f4f4f4"] + [
            sp_palette.get(next((sp for sp, pc in primary_class.items() if pc == c), "pimu"), "#888888")
            for c in class_codes
        ]
        rs_cat_arr = [[code_to_cat.get(rs_sp[gy][gx], 0) for gx in range(nx)] for gy in range(ny)]
        rs_cmap = ListedColormap(class_cmap_colors)
        rs_norm = BoundaryNorm(list(range(len(class_cmap_colors) + 1)), len(class_cmap_colors))
        axes[1, 0].imshow(rs_cat_arr, origin="lower", extent=[0, 400, 0, 200], cmap=rs_cmap, norm=rs_norm, interpolation="nearest", aspect="equal")
        draw_stand_borders(axes[1, 0])
        axes[1, 0].set_title("RS Species Class", fontsize=9.5, fontweight="bold")

        sp_to_cat = {sp: i + 1 for i, sp in enumerate(species_order)}
        sp_cmap = ListedColormap(["#f4f4f4"] + [sp_palette[sp] for sp in species_order])
        sp_norm = BoundaryNorm(list(range(len(species_order) + 2)), len(species_order) + 1)

        for ax, stats_obj, ttl in [
            (axes[1, 1], base_stats, "Canopy Species — baseline"),
            (axes[1, 2], full_stats, "Canopy Species — full_default"),
        ]:
            sp_arr = [[sp_to_cat.get(stats_obj[3].get((gx, gy)), 0) for gx in range(nx)] for gy in range(ny)]
            ax.imshow(sp_arr, origin="lower", extent=[0, 400, 0, 200], cmap=sp_cmap, norm=sp_norm, interpolation="nearest", aspect="equal")
            draw_stand_borders(ax)
            ax.set_title(ttl, fontsize=9.5, fontweight="bold")

        max_sap = max(1, max(full_stats[4].values(), default=1))
        im_sap = axes[1, 3].imshow(sap_arr_full, origin="lower", extent=[0, 400, 0, 200], cmap="Blues", vmin=0, vmax=max_sap, aspect="equal")
        draw_stand_borders(axes[1, 3])
        axes[1, 3].set_title("Y0 Sapling Cohorts / 10m px", fontsize=9.5, fontweight="bold")
        fig.colorbar(im_sap, ax=axes[1, 3], fraction=0.025, pad=0.02)

        for ax in axes.flat:
            ax.set_xticks([0, 200, 400])
            ax.set_yticks([0, 100, 200])
            ax.tick_params(labelsize=7.5)

        cat_handles = [Patch(facecolor="#f4f4f4", edgecolor="#999999", label="gap")]
        cat_handles.extend(Patch(facecolor=sp_palette[sp], edgecolor="none", label=sp) for sp in species_order)
        fig.legend(handles=cat_handles, loc="lower center", bbox_to_anchor=(0.5, 0.015), ncol=11, fontsize=8, frameon=True)
        fig.subplots_adjust(left=0.035, right=0.975, top=0.93, bottom=0.11, wspace=0.22, hspace=0.28)
        fig.savefig(plot_dir / "diag_spatial_maps.png")
        plt.close(fig)

    # ------------------------------------------------------------------
    # Diag 4: Year-1 Light Response ECDF & Canopy Confusion Matrix
    # ------------------------------------------------------------------
    ecdf_specs = [
        ("well_fitting_gaps", "baseline_legacy", "#7f8c8d", "baseline (legacy)"),
        ("well_fitting_gaps", "legacy_height_only", "#8e44ad", "legacy_height_only (gaps)"),
        ("well_fitting_closed", "full_default", "#2980b9", "full_default (closed)"),
        ("well_fitting_gaps", "full_default", "#27ae60", "full_default (gaps)"),
    ]
    if all((sc, tr) in diag_snaps for sc, tr, _, _ in ecdf_specs):
        fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(13.6, 5.2), dpi=150)

        for sc, tr, col, lbl in ecdf_specs:
            snap = diag_snaps[(sc, tr)]
            lrs_all = sorted(v[1] for v in snap["y1_light"].values())
            lrs_int = sorted(v[1] for v in snap["y1_light"].values() if v[0] in INTOLERANT_SPECIES)
            if lrs_all:
                ys = [100.0 * (i + 1) / len(lrs_all) for i in range(len(lrs_all))]
                ax1.step(lrs_all, ys, where="post", color=col, lw=1.8, ls="-", label=f"{lbl} — all")
            if lrs_int:
                ysi = [100.0 * (i + 1) / len(lrs_int) for i in range(len(lrs_int))]
                ax1.step(lrs_int, ysi, where="post", color=col, lw=1.8, ls="--", alpha=0.9, label=f"{lbl} — intol")

        ax1.axvline(0.2, color="#111111", ls=":", lw=1.1)
        ax1.text(0.215, 36.0, "LR = 0.2", fontsize=8, color="#111111")
        ax1.set_xlim(0.0, 1.0)
        ax1.set_ylim(0.0, 102.0)
        ax1.set_xlabel("Year-1 Light Response (0..1)", fontsize=9)
        ax1.set_ylabel("Cumulative Trees (%)", fontsize=9)
        ax1.set_title("Year-1 Light Response ECDF (solid=all, dashed=intolerant)", fontsize=9.5, fontweight="bold")
        ax1.grid(alpha=0.25)
        ax1.legend(loc="upper left", fontsize=8, frameon=True)

        # Panel 2: Upper-canopy species confusion matrix on well_fitting_gaps full_default
        rs_h, rs_sp = rs_cache["well_fitting_gaps"]
        snap_fg = diag_snaps[("well_fitting_gaps", "full_default")]
        present_codes = sorted({
            rs_sp[gy][gx]
            for gy in range(ny)
            for gx in range(nx)
            if stand_map[gy][gx] > 0 and rs_sp[gy][gx] > 0
        })
        counts = {}  # (sp, code) -> int
        sp_totals = {}
        for tid, t in snap_fg["y0_trees"].items():
            rsh = rs_h[t["gy"]][t["gx"]]
            code = rs_sp[t["gy"]][t["gx"]]
            if rsh > 0 and t["h"] >= 0.7 * rsh and code in present_codes:
                counts[(t["sp"], code)] = counts.get((t["sp"], code), 0) + 1
                sp_totals[t["sp"]] = sp_totals.get(t["sp"], 0) + 1

        active_sps = [sp for sp in species_order if sp_totals.get(sp, 0) > 0]
        mat = []
        for sp in active_sps:
            tot = sp_totals[sp]
            mat.append([100.0 * counts.get((sp, c), 0) / tot for c in present_codes])

        im_cm = ax2.imshow(mat, cmap="YlGnBu", vmin=0.0, vmax=100.0, aspect="auto")
        for r_i, sp in enumerate(active_sps):
            for c_i, _ in enumerate(present_codes):
                val = mat[r_i][c_i]
                if val >= 0.5:
                    ax2.text(
                        c_i, r_i, f"{val:.0f}%",
                        ha="center", va="center", fontsize=8,
                        color="white" if val > 55.0 else "#111111",
                    )
        ax2.set_xticks(range(len(present_codes)))
        ax2.set_xticklabels([code_to_name.get(c, str(c)) for c in present_codes], fontsize=8.5, rotation=22, ha="right")
        ax2.set_yticks(range(len(active_sps)))
        ax2.set_yticklabels([f"{sp} (n={sp_totals[sp]})" for sp in active_sps], fontsize=8.5)
        ax2.set_xlabel("RS Species Class on Landing Pixel", fontsize=9)
        ax2.set_ylabel("Initialized iLand Species (Upper Canopy)", fontsize=9)
        ax2.set_title("Upper-Canopy Species Assignment Matrix (well_fitting_gaps)", fontsize=9.5, fontweight="bold")
        cbar_cm = fig.colorbar(im_cm, ax=ax2, fraction=0.04, pad=0.02)
        cbar_cm.set_label("Row Share (%)", fontsize=8.5)

        fig.tight_layout()
        fig.savefig(plot_dir / "diag_light_and_confusion.png")
        plt.close(fig)

    # ------------------------------------------------------------------
    # Diag 5: 5-year mortality by Year-1 Light Response & canopy stratum
    # (density-controlled comparison on well_fitting_closed: zero gaps)
    # ------------------------------------------------------------------
    mort_specs = [
        ("well_fitting_closed", "baseline_legacy", "#7f8c8d", "Legacy baseline (no RS grids)"),
        ("well_fitting_closed", "legacy_height_only", "#8e44ad", "Legacy height_only (closed)"),
        ("well_fitting_closed", "height_only", "#2980b9", "New height_only (closed)"),
        ("well_fitting_closed", "full_default", "#27ae60", "New full_default: height + species (closed)"),
    ]
    if all((sc, tr) in diag_snaps for sc, tr, _, _ in mort_specs):
        lr_edges = [0.0, 0.1, 0.2, 0.3, 0.4, 0.6, 0.8, 1.0001]
        lr_labels = ["0-0.1", "0.1-0.2", "0.2-0.3", "0.3-0.4", "0.4-0.6", "0.6-0.8", "0.8-1.0"]
        lr_centers = [0.5 * (lr_edges[b] + min(1.0, lr_edges[b + 1])) for b in range(len(lr_labels))]
        stand_area_ha = {}
        for gy in range(ny):
            for gx in range(nx):
                sid = stand_map[gy][gx]
                if sid > 0:
                    stand_area_ha[sid] = stand_area_ha.get(sid, 0.0) + 0.01

        fig, axes = plt.subplots(2, 2, figsize=(14.0, 9.0), dpi=150)
        n_tr = len(mort_specs)
        bar_w = 0.20
        stratum_labels = ["Understory\n(<0.3 h_top)", "Midstory\n(0.3-0.7 h_top)", "Upper Canopy\n(>=0.7 h_top)"]
        summary_all = []
        summary_intol = []
        summary_load = []

        for t_i, (sc, tr, col, lbl) in enumerate(mort_specs):
            snap = diag_snaps[(sc, tr)]
            y0_trees = snap["y0_trees"]
            y1_light = snap["y1_light"]
            mort5 = snap["mort5_events"]
            short_lbl = {
                "baseline_legacy": "Legacy",
                "legacy_height_only": "Legacy+H",
                "height_only": "Height only",
                "full_default": "Full default",
            }[tr]

            # Compute dominant h_top per stand from this run's initial trees
            by_stand_h = {}
            for t in y0_trees.values():
                by_stand_h.setdefault(t["sid"], []).append(t["h"])
            stand_h_top = {}
            for sid, hs in by_stand_h.items():
                hs_sorted = sorted(hs, reverse=True)
                n_s = len(hs_sorted)
                k = max(1, min(n_s, int(round(min(100.0 * stand_area_ha.get(sid, 1.0), 0.2 * n_s)))))
                stand_h_top[sid] = sum(hs_sorted[:k]) / k

            n_all = len(y0_trees)
            n_intol = sum(1 for t in y0_trees.values() if t["sp"] in INTOLERANT_SPECIES)
            all_tot = [0] * len(lr_labels)
            all_died = [0] * len(lr_labels)
            intol_tot = [0] * len(lr_labels)
            intol_died = [0] * len(lr_labels)
            strat_tot = [0, 0, 0]
            strat_died = [0, 0, 0]

            for tid, t in y0_trees.items():
                died = tid in mort5
                lr_rec = y1_light.get(tid)
                if lr_rec is not None:
                    lr = max(0.0, min(1.0, lr_rec[1]))
                    b = next((i for i in range(len(lr_labels)) if lr_edges[i] <= lr < lr_edges[i + 1]), len(lr_labels) - 1)
                    all_tot[b] += 1
                    if died:
                        all_died[b] += 1
                    if t["sp"] in INTOLERANT_SPECIES:
                        intol_tot[b] += 1
                        if died:
                            intol_died[b] += 1

                htop = stand_h_top.get(t["sid"], 30.0)
                rel_h = t["h"] / htop if htop > 0 else 1.0
                st_idx = 0 if rel_h < 0.3 else (1 if rel_h < 0.7 else 2)
                strat_tot[st_idx] += 1
                if died:
                    strat_died[st_idx] += 1

            offs = [bi + (t_i - (n_tr - 1) / 2.0) * bar_w for bi in range(len(lr_labels))]
            all_share = [100.0 * d / n_all if n_all else 0.0 for d in all_died]
            intol_share = [100.0 * d / n_intol if n_intol else 0.0 for d in intol_died]
            tot_mort_pct = 100.0 * len(mort5) / n_all if n_all else 0.0
            intol_mort_pct = 100.0 * sum(intol_died) / n_intol if n_intol else 0.0
            summary_all.append(f"{short_lbl}: {tot_mort_pct:.1f}%")
            summary_intol.append(f"{short_lbl}: {intol_mort_pct:.1f}%")
            loads = sorted(pix_stats_cache[(sc, tr)][2].values())
            summary_load.append(f"{short_lbl}: P95={quantile(loads, 0.95):.2f}")

            axes[0, 0].bar(offs, all_share, width=bar_w, color=col, label=lbl)
            axes[0, 1].bar(offs, intol_share, width=bar_w, color=col, label=lbl)

            rate_x, rate_y = [], []
            for bi in range(len(lr_labels)):
                if all_tot[bi] >= 10:
                    rate_x.append(lr_centers[bi])
                    rate_y.append(100.0 * all_died[bi] / all_tot[bi])
            if rate_x:
                axes[1, 0].plot(rate_x, rate_y, "-o", color=col, lw=1.8, ms=4.5, label=lbl)

            st_offs = [si + (t_i - (n_tr - 1) / 2.0) * bar_w for si in range(3)]
            st_rates = [100.0 * strat_died[si] / strat_tot[si] if strat_tot[si] else 0.0 for si in range(3)]
            axes[1, 1].bar(st_offs, st_rates, width=bar_w, color=col, label=lbl)

        axes[0, 0].set_title("5-Year Deaths by Year-1 LR Bin (All Y0 Trees)", fontsize=9.5, fontweight="bold")
        axes[0, 0].set_ylabel("5-Year Deaths (% of All Y0 Trees)", fontsize=9)
        axes[0, 0].set_xticks(range(len(lr_labels)))
        axes[0, 0].set_xticklabels(lr_labels, fontsize=8.5)
        axes[0, 0].set_xlabel("Year-1 Light Response Bin", fontsize=9)
        axes[0, 0].axvline(1.5, color="#111111", ls=":", lw=1.0)
        axes[0, 0].text(
            0.97, 0.95, "Total 5y mort:\n" + "\n".join(summary_all),
            transform=axes[0, 0].transAxes, ha="right", va="top", fontsize=8,
            bbox=dict(boxstyle="round,pad=0.25", fc="white", ec="#cccccc", alpha=0.90),
        )
        axes[0, 0].grid(axis="y", alpha=0.25)

        axes[0, 1].set_title("5-Year Deaths by Year-1 LR Bin (Shade-Intolerant Species)", fontsize=9.5, fontweight="bold")
        axes[0, 1].set_ylabel("5-Year Deaths (% of Intolerant Y0 Trees)", fontsize=9)
        axes[0, 1].set_xticks(range(len(lr_labels)))
        axes[0, 1].set_xticklabels(lr_labels, fontsize=8.5)
        axes[0, 1].set_xlabel("Year-1 Light Response Bin", fontsize=9)
        axes[0, 1].axvline(1.5, color="#111111", ls=":", lw=1.0)
        axes[0, 1].text(
            0.97, 0.95, "Intolerant 5y mort:\n" + "\n".join(summary_intol),
            transform=axes[0, 1].transAxes, ha="right", va="top", fontsize=8,
            bbox=dict(boxstyle="round,pad=0.25", fc="white", ec="#cccccc", alpha=0.90),
        )
        axes[0, 1].grid(axis="y", alpha=0.25)

        axes[1, 0].set_title("5-Year Mortality Probability Given Year-1 LR", fontsize=9.5, fontweight="bold")
        axes[1, 0].set_ylabel("5-Year Mortality Rate in Bin (%)", fontsize=9)
        axes[1, 0].set_xlabel("Year-1 Light Response Bin Midpoint", fontsize=9)
        axes[1, 0].set_xlim(0.0, 1.0)
        axes[1, 0].set_ylim(0.0, 102.0)
        axes[1, 0].axvline(0.2, color="#111111", ls=":", lw=1.0)
        axes[1, 0].text(0.215, 92.0, "LR = 0.2", fontsize=8, color="#111111")
        axes[1, 0].grid(alpha=0.25)

        axes[1, 1].set_title("5-Year Mortality Rate by Vertical Canopy Stratum", fontsize=9.5, fontweight="bold")
        axes[1, 1].set_ylabel("5-Year Mortality Rate (%)", fontsize=9)
        axes[1, 1].set_xticks(range(3))
        axes[1, 1].set_xticklabels(stratum_labels, fontsize=8.5)
        axes[1, 1].set_xlabel("Initial Height Stratum Relative to Stand h_top", fontsize=9)
        axes[1, 1].text(
            0.97, 0.95, "No gaps (mean load=0.75):\n" + "\n".join(summary_load),
            transform=axes[1, 1].transAxes, ha="right", va="top", fontsize=8,
            bbox=dict(boxstyle="round,pad=0.25", fc="white", ec="#cccccc", alpha=0.90),
        )
        axes[1, 1].grid(axis="y", alpha=0.25)

        top_handles = [
            Patch(facecolor=col, edgecolor="none", label=lbl)
            for _, _, col, lbl in mort_specs
        ]
        fig.legend(handles=top_handles, loc="upper center", bbox_to_anchor=(0.5, 0.99), ncol=2, fontsize=9, frameon=True)
        fig.subplots_adjust(left=0.06, right=0.98, top=0.88, bottom=0.08, wspace=0.18, hspace=0.29)
        fig.savefig(plot_dir / "diag_mortality_by_lr.png")
        plt.close(fig)

    # ------------------------------------------------------------------
    # Diag 6: Sapling Year-0 2m LIF histogram stacked by Year-5 & Year-10 fate
    # ------------------------------------------------------------------
    sap_cols = [
        ("well_fitting_gaps", "baseline_legacy", "Legacy baseline\n(random saplings)"),
        ("well_fitting_closed", "full_default", "RS full_default\n(well_fitting_closed)"),
        ("well_fitting_gaps", "full_default", "RS full_default\n(well_fitting_gaps)"),
    ]
    if all((sc, tr) in diag_snaps and "lif_y0" in diag_snaps[(sc, tr)] for sc, tr, _ in sap_cols):
        fig, axes = plt.subplots(2, 3, figsize=(14.8, 8.6), dpi=150, sharex=True, sharey=True)
        bin_centers = [0.05 + 0.1 * b for b in range(10)]
        sap_fates = {}
        max_bin_total = 1

        for sc, tr, _ in sap_cols:
            snap = diag_snaps[(sc, tr)]
            lif_y0 = snap["lif_y0"]
            s0_list = snap["sap_rows"][0]
            sap_ages = {
                5: {(r["lx"], r["ly"], r["sp"]): r["age"] for r in snap["sap_rows"][5]},
                10: {(r["lx"], r["ly"], r["sp"]): r["age"] for r in snap["sap_rows"][10]},
            }
            rec_cells = {
                5: snap["recruited_cells_y5"],
                10: snap["recruited_cells_y10"],
            }
            col_data = {}
            lif0_vals = []
            for horizon in (5, 10):
                rec_cnt = [0] * 10
                surv_cnt = [0] * 10
                died_cnt = [0] * 10
                intol_tot = 0
                intol_rec = 0
                for s in s0_list:
                    lif0 = lif_y0[s["ly"]][s["lx"]]
                    if horizon == 5:
                        lif0_vals.append(lif0)
                    b = min(9, max(0, int(lif0 * 10.0)))
                    key = (s["lx"], s["ly"], s["sp"])
                    is_intol = s["sp"] in INTOLERANT_SPECIES
                    if is_intol:
                        intol_tot += 1
                    if key in rec_cells[horizon]:
                        rec_cnt[b] += 1
                        if is_intol:
                            intol_rec += 1
                    elif sap_ages[horizon].get(key) == s["age"] + horizon:
                        surv_cnt[b] += 1
                    else:
                        died_cnt[b] += 1
                max_bin_total = max(
                    max_bin_total,
                    max(rec_cnt[b] + surv_cnt[b] + died_cnt[b] for b in range(10)),
                )
                col_data[horizon] = {
                    "rec": rec_cnt,
                    "surv": surv_cnt,
                    "died": died_cnt,
                    "intol_tot": intol_tot,
                    "intol_rec": intol_rec,
                    "mean_lif0": safe_mean(lif0_vals) if lif0_vals else math.nan,
                }
            sap_fates[(sc, tr)] = col_data

        for col_i, (sc, tr, ctitle) in enumerate(sap_cols):
            for row_i, horizon in enumerate((5, 10)):
                ax = axes[row_i, col_i]
                d = sap_fates[(sc, tr)][horizon]
                rec, surv, died = d["rec"], d["surv"], d["died"]
                tot_c = sum(rec) + sum(surv) + sum(died)
                bot_died = [r + sv for r, sv in zip(rec, surv)]

                ax.bar(bin_centers, rec, width=0.082, color="#27ae60", label="Recruited (>4m)")
                ax.bar(bin_centers, surv, width=0.082, bottom=rec, color="#3498db", label="Survived (<4m)")
                ax.bar(bin_centers, died, width=0.082, bottom=bot_died, color="#e74c3c", alpha=0.88, label="Died")

                rec_pct = 100.0 * sum(rec) / tot_c if tot_c else 0.0
                surv_pct = 100.0 * sum(surv) / tot_c if tot_c else 0.0
                died_pct = 100.0 * sum(died) / tot_c if tot_c else 0.0
                irec_pct = 100.0 * d["intol_rec"] / d["intol_tot"] if d["intol_tot"] else 0.0
                if row_i == 0:
                    box_txt = (
                        f"n={tot_c}, mean LIF0={d['mean_lif0']:.2f}\n"
                        f"Rec={rec_pct:.1f}%, Surv={surv_pct:.1f}%, Died={died_pct:.1f}%"
                    )
                    ax.set_title(ctitle, fontsize=10, fontweight="bold")
                else:
                    box_txt = (
                        f"Rec={rec_pct:.1f}% ({sum(rec)}), Intol Rec={irec_pct:.1f}%\n"
                        f"Surv={surv_pct:.1f}%, Died={died_pct:.1f}%"
                    )
                    ax.set_xlabel("Year-0 2m Cell LIF (0=dark, 1=open gap)", fontsize=9)

                ax.text(
                    0.50, 0.96, box_txt,
                    transform=ax.transAxes, ha="center", va="top", fontsize=8,
                    bbox=dict(boxstyle="round,pad=0.25", fc="white", ec="#cccccc", alpha=0.90),
                )
                ax.set_xlim(0.0, 1.0)
                ax.set_ylim(0.0, max_bin_total * 1.24)
                ax.set_xticks([0.0, 0.2, 0.4, 0.6, 0.8, 1.0])
                ax.grid(axis="y", alpha=0.25)

        axes[0, 0].set_ylabel("Year 0 -> Year 5 Cohort Fate (count)", fontsize=9)
        axes[1, 0].set_ylabel("Year 0 -> Year 10 Cohort Fate (count)", fontsize=9)

        fate_handles = [
            Patch(facecolor="#27ae60", edgecolor="none", label="Recruited (>4m)"),
            Patch(facecolor="#3498db", edgecolor="none", label="Survived (<4m sapling)"),
            Patch(facecolor="#e74c3c", alpha=0.88, edgecolor="none", label="Died"),
        ]
        fig.legend(handles=fate_handles, loc="upper center", bbox_to_anchor=(0.5, 0.99), ncol=3, fontsize=9, frameon=True)
        fig.subplots_adjust(left=0.06, right=0.985, top=0.89, bottom=0.08, wspace=0.08, hspace=0.14)
        fig.savefig(plot_dir / "diag_sapling_fate_by_lif.png")
        plt.close(fig)


def make_plots(plot_dir: Path, core_agg, stand_agg, sweep_agg, diag_snaps=None, stand_map=None, rs_cache=None, affinity=None, primary_class=None, code_to_name=None):
    os.environ.setdefault("MPLCONFIGDIR", "/tmp/mpl_eval")
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except Exception as exc:
        print(f"Skipping plots (matplotlib unavailable: {exc})")
        return

    plot_dir.mkdir(parents=True, exist_ok=True)
    tr_colors = {
        "baseline_legacy": "#7f8c8d",
        "legacy_height_only": "#8e44ad",
        "height_only": "#2980b9",
        "species_only": "#d35400",
        "full_default": "#27ae60",
    }

    # Plot 1: 4 evaluation metrics across RS scenarios
    fig, axes = plt.subplots(2, 2, figsize=(12.5, 8.2), dpi=140)
    panels = [
        ("lr_lt02_pct", "Year-1 Trees with Light Response < 0.2 (%)", "Lower is less suppressed"),
        ("mort5_stem_pct", "5-Year Stem Mortality (%)", "Early crowding / shade death"),
        ("recruits_y10", "Recruited Saplings > 4m by Year 10", "Regeneration success"),
        ("h_rmse", "Year-0 Canopy Height RMSE vs RS (m)", "Spatial height fit"),
    ]
    x = list(range(len(SCENARIOS)))
    n_tr = len(TREATMENT_ORDER)
    width = 0.80 / n_tr
    lookup = {(r["scenario"], r["treatment"]): r for r in core_agg}

    for ax, (col, title, sub) in zip(axes.flat, panels):
        for idx, tr in enumerate(TREATMENT_ORDER):
            vals = [lookup.get((sc, tr), {}).get(col, math.nan) for sc in SCENARIOS]
            vals_clean = [0.0 if math.isnan(v) else v for v in vals]
            offs = [xi + (idx - (n_tr - 1) / 2.0) * width for xi in x]
            ax.bar(offs, vals_clean, width=width, label=tr, color=tr_colors[tr])
        ax.set_xticks(x)
        ax.set_xticklabels([s.replace("_", "\n") for s in SCENARIOS], fontsize=8)
        ax.set_title(f"{title}\n({sub})", fontsize=9)
        ax.grid(axis="y", alpha=0.3)
    handles, labels = axes[0, 0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="upper center", ncol=n_tr, fontsize=9, frameon=True)
    fig.tight_layout(rect=(0.0, 0.0, 1.0, 0.94))
    fig.savefig(plot_dir / "eval_core_scenarios.png")
    plt.close(fig)

    # Plot 2: Per-stand contrast on well_fitting_gaps
    wg = {(int(r["stand"]), r["treatment"]): r for r in stand_agg if r["scenario"] == "well_fitting_gaps"}
    fig, axes = plt.subplots(1, 3, figsize=(13.5, 4.2), dpi=140)
    stands = [1, 2, 3, 4, 5, 6]
    sx = list(range(len(stands)))
    for ax, (col, title) in zip(
        axes,
        [("lr_lt02_pct", "Year-1 LR < 0.2 (%)"), ("mort5_stem_pct", "5-Year Mortality (%)"), ("sp_exact_pct", "Canopy Species Exact (%)")],
    ):
        for idx, tr in enumerate(TREATMENT_ORDER):
            vals = [wg.get((st, tr), {}).get(col, math.nan) for st in stands]
            vals_clean = [0.0 if math.isnan(v) else v for v in vals]
            offs = [xi + (idx - (n_tr - 1) / 2.0) * width for xi in sx]
            ax.bar(offs, vals_clean, width=width, label=tr, color=tr_colors[tr])
        ax.set_xticks(sx)
        ax.set_xticklabels([f"Stand {s}" for s in stands], fontsize=8)
        ax.set_title(title, fontsize=9)
        ax.grid(axis="y", alpha=0.3)
    axes[0].legend(fontsize=7)
    fig.tight_layout()
    fig.savefig(plot_dir / "eval_by_stand.png")
    plt.close(fig)

    # Plot 3: speciesWeight sweep if available
    sp_sw = [r for r in sweep_agg if r["sweep_param"] == "species_weight"]
    if sp_sw:
        fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.5, 4.2), dpi=140)
        for sc in sorted({r["scenario"] for r in sp_sw}):
            sub = sorted([r for r in sp_sw if r["scenario"] == sc], key=lambda r: float(r["sweep_val"]))
            ws = [float(r["sweep_val"]) for r in sub]
            ax1.plot(ws, [r["h_rmse"] for r in sub], marker="o", label=sc)
            ax2.plot(ws, [r["sp_exact_pct"] for r in sub], marker="o", label=sc)
        ax1.set_title("speciesGrid.weight vs Height RMSE (m)")
        ax1.set_xlabel("speciesGrid.weight")
        ax1.set_ylabel("Height RMSE (m)")
        ax1.grid(alpha=0.3)
        ax1.legend(fontsize=8)
        ax2.set_title("speciesGrid.weight vs Canopy Species Exact (%)")
        ax2.set_xlabel("speciesGrid.weight")
        ax2.set_ylabel("Exact Match (%)")
        ax2.grid(alpha=0.3)
        fig.tight_layout()
        fig.savefig(plot_dir / "sweep_species_weight.png")
        plt.close(fig)

    if diag_snaps and stand_map and rs_cache and affinity is not None and primary_class is not None and code_to_name is not None:
        make_diagnostic_plots(plot_dir, diag_snaps, stand_map, rs_cache, affinity, primary_class, code_to_name)


def main():
    parser = argparse.ArgumentParser(description="Systematic evaluation of iLand tree & sapling initialization.")
    parser.add_argument("--mode", choices=["core", "sweep", "all"], default="core")
    parser.add_argument(
        "--sweep",
        choices=["species_weight", "stocking_cap", "orphan", "canopy_formula", "saplings", "all"],
        default="all",
    )
    parser.add_argument("--replicates", type=int, default=3)
    parser.add_argument("--years", type=int, default=10)
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    parser.add_argument("--plots", action="store_true")
    args = parser.parse_args()

    if not args.binary.exists():
        raise FileNotFoundError(f"ilandc binary not found: {args.binary}")

    OUTPUT_DIR.mkdir(parents=True, exist_ok=True)
    (EVAL_DIR / "temp").mkdir(parents=True, exist_ok=True)

    stand_map = read_asc_grid(STAND_GRID_PATH, int)
    affinity, primary_class, _, code_to_name = load_species_mapping(INIT_DIR / "species_mapping.csv")
    rs_cache = {
        sc: (
            read_asc_grid(INIT_DIR / f"rs_{sc}_height.asc", float),
            read_asc_grid(INIT_DIR / f"rs_{sc}_species.asc", int),
        )
        for sc in SCENARIOS
    }

    sim_jobs, eval_views = make_specs(args.mode, args.sweep, args.replicates)
    first_core_seed = min((ev["seed"] for ev in eval_views if ev["group"] == "core"), default=None)
    if args.plots and first_core_seed is not None:
        lif_targets = {
            ("well_fitting_gaps", "baseline_legacy"),
            ("well_fitting_closed", "full_default"),
            ("well_fitting_gaps", "full_default"),
            ("heights_too_low", "full_default"),
        }
        lif_job_ids = {
            ev["job_id"]
            for ev in eval_views
            if ev["group"] == "core" and ev["seed"] == first_core_seed and (ev["scenario"], ev["treatment"]) in lif_targets
        }
        for job in sim_jobs:
            if (tuple(sorted(job["params"].items())), job["seed"]) in lif_job_ids:
                job["dump_lif"] = True

    print(f"Running {len(sim_jobs)} unique ilandc simulations ({len(eval_views)} evaluation views) across {args.jobs} workers...")

    t_start = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="iland_eval_") as tmp_str:
        tmp_dir = Path(tmp_str)
        job_outputs = {}

        with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
            futs = {pool.submit(run_ilandc_job, job, args.binary, args.years, tmp_dir): job for job in sim_jobs}
            done_cnt = 0
            for fut in as_completed(futs):
                job = futs[fut]
                res = fut.result()
                snap = extract_db_snapshot(res["db_path"], stand_map)
                snap["log_stats"] = res["log_stats"]
                if res.get("lif_path") and res["lif_path"].exists():
                    snap["lif_y0"] = read_lif_world_grid(
                        res["lif_path"],
                        target_nx=len(stand_map[0]) * 5,
                        target_ny=len(stand_map) * 5,
                    )
                    res["lif_path"].unlink(missing_ok=True)
                if res.get("js_path"):
                    res["js_path"].unlink(missing_ok=True)
                # Delete temp sqlite immediately after extraction to minimize disk footprint
                res["db_path"].unlink(missing_ok=True)
                key = (tuple(sorted(job["params"].items())), job["seed"])
                job_outputs[key] = snap
                done_cnt += 1
                if done_cnt % 15 == 0 or done_cnt == len(sim_jobs):
                    print(f"  completed {done_cnt}/{len(sim_jobs)} runs ({time.monotonic() - t_start:.1f}s)")

    # Evaluate every view (overall + per stand) against its target RS ground truth
    overall_rows = []
    stand_rows = []
    first_core_seed = min((ev["seed"] for ev in eval_views if ev["group"] == "core"), default=None)
    diag_snaps = {}
    for ev in eval_views:
        snap = job_outputs[ev["job_id"]]
        if ev["group"] == "core" and ev["seed"] == first_core_seed:
            diag_snaps[(ev["scenario"], ev["treatment"])] = snap
        rs_h, rs_sp = rs_cache[ev["scenario"]]
        m_all = compute_metrics_for_subset(
            None,
            stand_map,
            rs_h,
            rs_sp,
            affinity,
            primary_class,
            snap["y0_trees"],
            snap["y1_light"],
            snap["mort5_events"],
            snap["recruits_y5"],
            snap["recruits_y10"],
            snap["sap_rows"],
        )
        row = {
            "group": ev["group"],
            "treatment": ev["treatment"],
            "sweep_param": ev["sweep_param"],
            "sweep_val": ev["sweep_val"],
            "scenario": ev["scenario"],
            "seed": ev["seed"],
            **snap["log_stats"],
            **m_all,
        }
        overall_rows.append(row)

        if ev["group"] == "core":
            for sid in range(1, 7):
                ms = compute_metrics_for_subset(
                    sid,
                    stand_map,
                    rs_h,
                    rs_sp,
                    affinity,
                    primary_class,
                    snap["y0_trees"],
                    snap["y1_light"],
                    snap["mort5_events"],
                    snap["recruits_y5"],
                    snap["recruits_y10"],
                    snap["sap_rows"],
                )
                stand_rows.append(
                    {
                        "scenario": ev["scenario"],
                        "treatment": ev["treatment"],
                        "seed": ev["seed"],
                        "stand": sid,
                        **ms,
                    }
                )

    metric_cols = [
        "n_trees_y0", "init_trees_ms", "init_saps_ms", "log_fb_pct",
        "lr_mean", "lr_p05", "lr_p10", "lr_lt01_pct", "lr_lt02_pct",
        "lri_mean", "stress_y1_mean", "stress_y1_p90",
        "lr_intol_mean", "lr_intol_lt02_pct", "lr_intol_p10",
        "mort5_stem_pct", "mort5_ba_pct", "mort5_small_pct", "mort5_intol_pct",
        "sap_cohorts_y0", "sap_cohorts_y5", "sap_cohorts_y10",
        "sap_stems_y0", "sap_stems_y5", "sap_stems_y10",
        "sap_surv_y5_pct", "sap_surv_y10_pct", "sap_in_gap_y0_pct",
        "sap_h_y0", "sap_h_y5", "sap_h_y10", "sap_dh_y5",
        "sap_intol_cohorts_y5", "sap_intol_surv_y5_pct",
        "recruits_y5", "recruits_y10", "recruits_intol_y10",
        "h_rmse", "h_mae", "h_bias", "h_corr", "gap_pres_pct",
        "sp_exact_pct", "sp_similar_pct", "sp_mismatch_pct", "sp_kappa",
        "load_mean", "load_p95", "load_max", "load_cv",
    ]
    stand_metric_cols = [c for c in metric_cols if c not in ("init_trees_ms", "init_saps_ms", "log_fb_pct")]

    core_rows = [r for r in overall_rows if r["group"] == "core"]
    sweep_rows = [r for r in overall_rows if r["group"] == "sweep"]

    core_agg = aggregate_rows(core_rows, ["scenario", "treatment"], metric_cols)
    stand_agg = aggregate_rows(stand_rows, ["scenario", "treatment", "stand"], stand_metric_cols)
    sweep_agg = aggregate_rows(sweep_rows, ["sweep_param", "sweep_val", "scenario"], metric_cols)

    meta_cols = ["group", "treatment", "sweep_param", "sweep_val", "scenario", "seed", "sim_wall_s"]
    write_csv(OUTPUT_DIR / "runs.csv", overall_rows, meta_cols + metric_cols)
    if core_agg:
        write_csv(OUTPUT_DIR / "summary_core.csv", core_agg, ["scenario", "treatment", "n_reps"] + metric_cols)
    if stand_agg:
        write_csv(OUTPUT_DIR / "summary_by_stand.csv", stand_agg, ["scenario", "treatment", "stand", "n_reps"] + stand_metric_cols)
    if sweep_agg:
        write_csv(OUTPUT_DIR / "summary_sweeps.csv", sweep_agg, ["sweep_param", "sweep_val", "scenario", "n_reps"] + metric_cols)

    generate_markdown_report(OUTPUT_DIR / "report.md", core_agg, stand_agg, sweep_agg, eval_views, args.years, args.replicates)

    if args.plots:
        make_plots(
            OUTPUT_DIR / "plots",
            core_agg,
            stand_agg,
            sweep_agg,
            diag_snaps=diag_snaps,
            stand_map=stand_map,
            rs_cache=rs_cache,
            affinity=affinity,
            primary_class=primary_class,
            code_to_name=code_to_name,
        )

    print(f"Done in {time.monotonic() - t_start:.1f}s. Report written to {OUTPUT_DIR / 'report.md'}.")


if __name__ == "__main__":
    main()
