# Stand & Sapling Initialization Evaluation Workbench

Standalone systematic benchmark for `StandLoader` spatial placement (`heightGrid`, `speciesGrid`, `stockingCap`, and Phase 2 `saplings.*`) built on the 8 ha `tests/fixtures/bgd_mini/` grid under a uniform mild montane climate (`gis/environment_uniform.txt`).

## Stands & RS Scenarios

* **6 contrasting stands** (`init/init_trees.csv`, `init/init_saplings.csv`):
  1. Pure `piab`, high density with 20% gaps (stocking cap & gap preservation).
  2. Two-species `piab`/`fasy` mosaic at moderate density (spatial segregation & seed source).
  3. Three-layer Plenterwald (`abal`, `fasy`, `piab`, `acps`) at high density (`canopyWeightFormula` & vertical stratification).
  4. Six-species mix with pioneers (`bepe`, `lade`, `pisy`) and sparse legacy `fasy` (shade-intolerant light response & 5-year mortality).
  5. Bimodal dense `piab`/`lade` poles + sparse emergents (tallest-first binning & high stem density).
  6. Low-density open stand (`piab`, `lade`, `pice`) with 50% gaps and heavy regeneration (sapling light/seed placement & recruitment).
* **5 synthetic 10 m RS grid scenarios** (`generate_inputs.py`): `well_fitting_gaps`, `well_fitting_closed`, `heights_too_low`, `heights_too_high`, `species_off`.

## Running Evaluations

```bash
# Regenerate inputs (already committed in init/)
python3 tests/eval_init/generate_inputs.py

# Core comparison (baseline_legacy, height_only, species_only, full_default) across all 5 scenarios
python3 tests/eval_init/run_eval.py --mode core --replicates 3 --plots

# Full comparison + parameter sweeps (species_weight, stocking_cap, orphan, canopy_formula, saplings)
python3 tests/eval_init/run_eval.py --mode all --replicates 3 --plots
```

Results are written to `tests/eval_init/output/` (gitignored): `runs.csv`, `summary_core.csv`, `summary_by_stand.csv`, `summary_sweeps.csv`, `report.md`, and `plots/*.png`.
