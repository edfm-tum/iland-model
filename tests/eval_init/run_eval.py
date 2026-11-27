#!/usr/bin/env python3
"""Systematic evaluation workbench for iLand tree and sapling placement."""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import csv
import math
import os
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

TREATMENT_ORDER = ["baseline_legacy", "height_only", "species_only", "full_default"]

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


def load_species_mapping(path: Path):
    """Load CSV affinity matrix and derive primary RS class code per iLand species."""
    rows = list(csv.reader(path.read_text().splitlines()))
    header = [h.strip() for h in rows[0]]
    sp_col = next((i for i, h in enumerate(header) if h.lower() == "species"), 0)
    class_cols = [i for i in range(len(header)) if i != sp_col]

    code_row = next(r for r in rows[1:] if r and r[sp_col].strip().lower() in ("code", "_code"))
    col_codes = [int(code_row[c].strip()) for c in class_cols]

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
    return affinity, primary_class, col_codes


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
        "model.initialization.heightGrid.fitFormula": "polygon(x, 0,0, 0.8,1, 1.1,1, 1.25,0)",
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
                "model.initialization.saplings.maxRepresentedStems": "0",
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
                for tr in ("height_only", "species_only", "full_default"):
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
                ("legacy_sap", "", "1.0", "0"),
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
    cmd = [
        str(binary),
        str(PROJECT_XML),
        str(years),
        f"system.database.out={db_path}",
        f"system.logging.logFile={log_path}",
        f"system.settings.randomSeed={job['seed']}",
    ]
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

    return {"db_path": db_path, "log_stats": log_stats}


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
    for tid, sp, x, y in cur.execute("SELECT id, species, x, y FROM tree WHERE year=5"):
        if tid not in y0_trees:
            gx = max(0, min(39, int(x // 10)))
            gy = max(0, min(19, int(y // 10)))
            recruits_y5.append({"sid": stand_map[gy][gx], "sp": sp})

    recruits_y10 = []
    for tid, sp, x, y in cur.execute("SELECT id, species, x, y FROM tree WHERE year=10"):
        if tid not in y0_trees:
            gx = max(0, min(39, int(x // 10)))
            gy = max(0, min(19, int(y // 10)))
            recruits_y10.append({"sid": stand_map[gy][gx], "sp": sp})

    sap_rows = {0: [], 5: [], 10: []}
    for yr, ru, sp, pos, n_rep, h in cur.execute(
        "SELECT year, ru, species, position, n_represented, height FROM saplingdetail WHERE year IN (0, 5, 10)"
    ):
        ru_ix = ru % 4
        ru_iy = ru // 4
        cx = pos % 50
        cy = pos // 50
        gx = max(0, min(39, ru_ix * 10 + cx // 5))
        gy = max(0, min(19, ru_iy * 10 + cy // 5))
        sap_rows[yr].append({"sid": stand_map[gy][gx], "sp": sp, "gx": gx, "gy": gy, "n_rep": n_rep, "h": h})

    con.close()
    return {
        "y0_trees": y0_trees,
        "y1_light": y1_light,
        "mort5_events": mort5_events,
        "recruits_y5": recruits_y5,
        "recruits_y10": recruits_y10,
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
        "Metrics compare the legacy baseline (`baseline_legacy`, uniform random within stand + random saplings) against height-only, species-only, and combined placement (`full_default`).",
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
                "| Sweep | Setting | Scenario | Y1 LR `<0.2` (%) | 5y Mort (%) | Recruits Y10 | H RMSE (m) | Gap Pres (%) | Sp Exact (%) | Load Max |",
                "| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |",
            ]
        )
        for r in sweep_agg:
            lines.append(
                f"| `{r['sweep_param']}` | `{r['sweep_val']}` | `{r['scenario']}` | "
                f"{fmt_val(r['lr_lt02_pct'], 1)} | {fmt_val(r['mort5_stem_pct'], 1)} | "
                f"{fmt_val(r['recruits_y10'], 0)} | {fmt_val(r['h_rmse'], 2)} | "
                f"{fmt_val(r['gap_pres_pct'], 1)} | {fmt_val(r['sp_exact_pct'], 1)} | {fmt_val(r['load_max'], 2)} |"
            )

    path.write_text("\n".join(lines) + "\n")


def make_plots(plot_dir: Path, core_agg, stand_agg, sweep_agg):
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
        "height_only": "#2980b9",
        "species_only": "#d35400",
        "full_default": "#27ae60",
    }

    # Plot 1: 4 evaluation metrics across RS scenarios
    fig, axes = plt.subplots(2, 2, figsize=(12, 8), dpi=140)
    panels = [
        ("lr_lt02_pct", "Year-1 Trees with Light Response < 0.2 (%)", "Lower is less suppressed"),
        ("mort5_stem_pct", "5-Year Stem Mortality (%)", "Early crowding / shade death"),
        ("recruits_y10", "Recruited Saplings > 4m by Year 10", "Regeneration success"),
        ("h_rmse", "Year-0 Canopy Height RMSE vs RS (m)", "Spatial height fit"),
    ]
    x = list(range(len(SCENARIOS)))
    width = 0.19
    lookup = {(r["scenario"], r["treatment"]): r for r in core_agg}

    for ax, (col, title, sub) in zip(axes.flat, panels):
        for idx, tr in enumerate(TREATMENT_ORDER):
            vals = [lookup.get((sc, tr), {}).get(col, math.nan) for sc in SCENARIOS]
            vals_clean = [0.0 if math.isnan(v) else v for v in vals]
            offs = [xi + (idx - 1.5) * width for xi in x]
            ax.bar(offs, vals_clean, width=width, label=tr, color=tr_colors[tr])
        ax.set_xticks(x)
        ax.set_xticklabels([s.replace("_", "\n") for s in SCENARIOS], fontsize=8)
        ax.set_title(f"{title}\n({sub})", fontsize=9)
        ax.grid(axis="y", alpha=0.3)
    handles, labels = axes[0, 0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="upper center", ncol=4, fontsize=9, frameon=True)
    fig.tight_layout(rect=(0.0, 0.0, 1.0, 0.94))
    fig.savefig(plot_dir / "eval_core_scenarios.png")
    plt.close(fig)

    # Plot 2: Per-stand contrast on well_fitting_gaps
    wg = {(int(r["stand"]), r["treatment"]): r for r in stand_agg if r["scenario"] == "well_fitting_gaps"}
    fig, axes = plt.subplots(1, 3, figsize=(13, 4.2), dpi=140)
    stands = [1, 2, 3, 4, 5, 6]
    sx = list(range(len(stands)))
    for ax, (col, title) in zip(
        axes,
        [("lr_lt02_pct", "Year-1 LR < 0.2 (%)"), ("mort5_stem_pct", "5-Year Mortality (%)"), ("sp_exact_pct", "Canopy Species Exact (%)")],
    ):
        for idx, tr in enumerate(TREATMENT_ORDER):
            vals = [wg.get((st, tr), {}).get(col, math.nan) for st in stands]
            vals_clean = [0.0 if math.isnan(v) else v for v in vals]
            offs = [xi + (idx - 1.5) * width for xi in sx]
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
    affinity, primary_class, _ = load_species_mapping(INIT_DIR / "species_mapping.csv")
    rs_cache = {
        sc: (
            read_asc_grid(INIT_DIR / f"rs_{sc}_height.asc", float),
            read_asc_grid(INIT_DIR / f"rs_{sc}_species.asc", int),
        )
        for sc in SCENARIOS
    }

    sim_jobs, eval_views = make_specs(args.mode, args.sweep, args.replicates)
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
    for ev in eval_views:
        snap = job_outputs[ev["job_id"]]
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
        make_plots(OUTPUT_DIR / "plots", core_agg, stand_agg, sweep_agg)

    print(f"Done in {time.monotonic() - t_start:.1f}s. Report written to {OUTPUT_DIR / 'report.md'}.")


if __name__ == "__main__":
    main()
