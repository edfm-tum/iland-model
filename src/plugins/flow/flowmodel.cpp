#include "flowmodel.h"
#include "debugtimer.h"
#include "globalsettings.h"
#include "model.h"
#include "mapgrid.h"
#include <QtConcurrent/QtConcurrent>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace {
struct SimCell {
    int index;
    double flux;
    double z_delta;
    double altitude;
    int parents[8];
    int parent_count;
    double min_distance;
    double max_gamma;
    double sl_gamma;
    bool is_start;
};

struct UniqueNode {
    int grid_idx;
    int rev_parents[8];
    uint8_t rev_parent_count;
    int back_calc_val;
    double max_z_delta;
    double max_flux;
    double max_fp_gamma;
    double max_sl_gamma;
};
}

FlowModel::FlowModel() {}

bool FlowModel::setup(const Grid<float> *DEM, Grid<float> &FSI)
{
    mFSI = &FSI;

    mEnergy.setup(FSI.metricRect(), FSI.cellsize());
    mFlux.setup(FSI.metricRect(), FSI.cellsize());
    mDEM.setup(FSI.metricRect(), FSI.cellsize());
    mStockable.setup(FSI.metricRect(), FSI.cellsize());
    mEnergySum.setup(FSI.metricRect(), FSI.cellsize());
    mFpTravelAngle.setup(FSI.metricRect(), FSI.cellsize());
    mSlTravelAngle.setup(FSI.metricRect(), FSI.cellsize());
    mInfra.setup(FSI.metricRect(), FSI.cellsize());
    mBackCalc.setup(FSI.metricRect(), FSI.cellsize());
    mCount.setup(FSI.metricRect(), FSI.cellsize());

    // initialize output grids
    mEnergy.initialize(0.f);
    mFlux.initialize(0.f);
    mEnergySum.initialize(0.f);
    mFpTravelAngle.initialize(0.f);
    mSlTravelAngle.initialize(0.f);
    mInfra.initialize(0);
    mBackCalc.initialize(0);
    mCount.initialize(0);

    // copy elevation from DEM grid, ensuring exact match or nullValue out of bounds
    if (DEM) {
        if (DEM->count() == mDEM.count() && DEM->metricRect() == mDEM.metricRect()) {
            mDEM.copy(*DEM);
        } else {
            for (auto *p = mDEM.begin(); p != mDEM.end(); ++p) {
                auto pt = mDEM.cellCenterPoint(p);
                if (DEM->coordValid(pt))
                    *p = DEM->constValueAt(pt);
                else
                    *p = Grid<float>::nullValue();
            }
        }
    } else {
        mDEM.initialize(Grid<float>::nullValue());
    }

    // copy stockable area safely (skip if custom landscape differs from model heightGrid)
    mStockable.initialize(0);
    if (GlobalSettings::instance()->model() && GlobalSettings::instance()->model()->heightGrid()) {
        const auto &hg = GlobalSettings::instance()->model()->heightGrid();
        if (hg->count() == mStockable.count() && hg->metricRect() == mStockable.metricRect()) {
            for (int i = 0; i < hg->count(); ++i) {
                mStockable[i] = (*hg)[i].isValid() ? 1 : 0;
            }
        }
    }

    qDebug() << "*** Setup of Flow module  ***";
    qDebug() << "Landscape: " << mFSI->rectangle() << ", cellsize:" << mFSI->cellsize();

    return true;
}

void FlowModel::setInfrastructure(const Grid<int> &infra)
{
    mInfra.initialize(0);
    int total_cells = 0;
    if (infra.count() == mInfra.count() && infra.metricRect() == mInfra.metricRect()) {
        mInfra.copy(infra);
        for (int i = 0; i < mInfra.count(); ++i) {
            if (mInfra[i] > 0) total_cells++;
        }
        qDebug() << "FlowModel::setInfrastructure: direct copy. Count of infrastructure cells:" << total_cells;
    } else {
        for (int i = 0; i < mInfra.count(); ++i) {
            QPointF p = mInfra.cellCenterPoint(i);
            QPoint idx = infra.indexAt(p);
            if (infra.isIndexValid(idx)) {
                int val = infra.constValueAtIndex(idx);
                mInfra[i] = val;
                if (val > 0) total_cells++;
            }
        }
        qDebug() << "FlowModel::setInfrastructure: spatial copy (size mismatch). Count of infrastructure cells:" << total_cells;
    }
}

void FlowModel::setStartArea(QPointF point)
{
    mStartIndices.clear();
    QPoint idx = mFSI->indexAt(point);
    if (mFSI->isIndexValid(idx)) {
        mStartIndices.append(mFSI->index(idx));
    }
}

void FlowModel::setStartArea(QRectF rectangle)
{
    mStartIndices.clear();
    QPoint p_min = mFSI->indexAt(rectangle.topLeft());
    QPoint p_max = mFSI->indexAt(rectangle.bottomRight());
    mFSI->validate(p_min);
    mFSI->validate(p_max);
    for (int y = qMin(p_min.y(), p_max.y()); y <= qMax(p_min.y(), p_max.y()); ++y) {
        for (int x = qMin(p_min.x(), p_max.x()); x <= qMax(p_min.x(), p_max.x()); ++x) {
            if (mFSI->isIndexValid(x, y)) {
                mStartIndices.append(mFSI->index(x, y));
            }
        }
    }
}

void FlowModel::setStartArea(int standId, Grid<double>* src_grid)
{
    mStartIndices.clear();

    // if provided, use the custom grid
    if (src_grid) {
        if (src_grid->isEmpty())
            throw IException(QString("FlowModule: setStartArea for grid failed: Grid is not valid or loaded."));
        if (src_grid->metricRect() != dem().metricRect())
            throw IException(QString("FlowModule: setStartArea for grid failed: Grid has a invalid extent."));
        for (int idx = 0;idx < src_grid->count(); ++idx) {
            if (src_grid->valueAtIndex(idx) == standId) {
                mStartIndices.append(idx);
            }
        }
        return;

    }
    // use the internal stand grid
    const MapGrid *standGrid = GlobalSettings::instance()->model()->standGrid();
    if (!standGrid || !standGrid->isValid()) {
        throw IException(QString("FlowModule: setStartArea for stand %1 failed: Stand Grid is not valid or loaded.").arg(standId));
    }
    const QList<int> indices = standGrid->gridIndices(standId);
    for (int idx : indices) {
        if (mFSI->isIndexValid(mFSI->indexOf(idx))) {
            mStartIndices.append(idx);
        }
    }
}

bool FlowModel::run(const QString &type, int experimentId)
{
    mLastType = type;
    mLastExperiment = experimentId;
    qDebug() << "Flow Model running for" << type << "with starting cells count:" << mStartIndices.size();

    DebugTimer t("flow");
    // Sort starting cells by elevation descending to match Python flowpy logic
    std::sort(mStartIndices.begin(), mStartIndices.end(), [this](int a, int b) {
        return mDEM[a] > mDEM[b];
    });

    // Reset output grids
    mEnergy.initialize(0.f);
    mFlux.initialize(0.f);
    mEnergySum.initialize(0.f);
    mFpTravelAngle.initialize(0.f);
    mSlTravelAngle.initialize(0.f);
    mBackCalc.initialize(0);
    mCount.initialize(0);

    std::vector<double> energySumAcc(mDEM.count(), 0.0);

    auto runStart = [this, &energySumAcc](int startIdx) {
        // Preview mode: skip start cells already reached by a previous downhill path
        if (mParams.preview_mode) {
            std::lock_guard<std::mutex> lock(mOutputMutex);
            if (mEnergy[startIdx] > 0.0f) {
                return;
            }
        }

        runSingleStartCell(startIdx, energySumAcc);
    };

    // Run simulations concurrently using ThreadRunner (respects global settings), or sequentially standalone
    if (GlobalSettings::instance()->model()) {
        GlobalSettings::instance()->model()->threadExec().run(runStart, mStartIndices);
    } else {
        for (int startIdx : mStartIndices) {
            runStart(startIdx);
        }
    }

    for (int i = 0; i < mEnergySum.count(); ++i) {
        mEnergySum[i] = static_cast<float>(energySumAcc[i]);
    }

    double time_ms = t.elapsed();
    double px_per_s = mStartIndices.size() / (time_ms > 0 ? time_ms : 1) * 1000.;
    qDebug() << "Flow Model finished simulation, " << px_per_s << " starting cells/s.";
    return true;
}

void FlowModel::runSingleStartCell(int startIdx, std::vector<double> &energySumAcc)
{
    int sizeX = mDEM.sizeX();
    int sizeY = mDEM.sizeY();
    double cellsize = static_cast<double>(mDEM.cellsize());

    auto isDemValid = [this](float elev) -> bool {
        return !mDEM.isNull(elev) && std::isfinite(elev) && elev > -9999.0f;
    };

    auto isNeighborhoodValid = [this, sizeX, sizeY, &isDemValid](int cellIdx, int *ng_indices, double *ng_elevations) -> bool {
        int cx = cellIdx % sizeX;
        int cy = cellIdx / sizeX;
        if (cx <= 0 || cx >= sizeX - 1 || cy <= 0 || cy >= sizeY - 1) {
            return false;
        }
        int count = 0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                int n_idx = (cy + dy) * sizeX + (cx + dx);
                float elev = mDEM[n_idx];
                if (!isDemValid(elev)) {
                    return false;
                }
                if (ng_indices) ng_indices[count] = n_idx;
                if (ng_elevations) ng_elevations[count] = static_cast<double>(elev);
                count++;
            }
        }
        return true;
    };

    if (!isNeighborhoodValid(startIdx, nullptr, nullptr)) {
        return;
    }

    std::vector<SimCell> cell_list;
    cell_list.reserve(500);

    std::vector<UniqueNode> unique_nodes;
    unique_nodes.reserve(256);

    // thread_local index maps avoid re-allocating memory in concurrent loops
    thread_local static std::vector<int> cell_list_index_map;
    thread_local static std::vector<int> grid_to_node;
    if (cell_list_index_map.size() != (size_t)mDEM.count()) {
        cell_list_index_map.assign(mDEM.count(), -1);
    }
    if (grid_to_node.size() != (size_t)mDEM.count()) {
        grid_to_node.assign(mDEM.count(), -1);
    }

    auto getOrCreateNode = [this, &unique_nodes](int gridIdx) -> int {
        int nid = grid_to_node[gridIdx];
        if (nid >= 0) {
            return nid;
        }
        nid = static_cast<int>(unique_nodes.size());
        UniqueNode node;
        node.grid_idx = gridIdx;
        node.rev_parent_count = 0;
        node.back_calc_val = std::max(0, mInfra[gridIdx]);
        node.max_z_delta = 0.0;
        node.max_flux = 0.0;
        node.max_fp_gamma = 0.0;
        node.max_sl_gamma = 0.0;
        unique_nodes.push_back(node);
        grid_to_node[gridIdx] = nid;
        return nid;
    };

    auto addRevEdge = [&unique_nodes](int childNode, int parentNode) {
        UniqueNode &un = unique_nodes[childNode];
        for (uint8_t p = 0; p < un.rev_parent_count; ++p) {
            if (un.rev_parents[p] == parentNode) {
                return;
            }
        }
        if (un.rev_parent_count < 8) {
            un.rev_parents[un.rev_parent_count++] = parentNode;
        }
    };

    // Create and add the initial cell
    SimCell start_cell;
    start_cell.index = startIdx;
    start_cell.flux = 1.0;
    start_cell.z_delta = 0.0;
    start_cell.altitude = static_cast<double>(mDEM[startIdx]);
    start_cell.parent_count = 0;
    start_cell.min_distance = 0.0;
    start_cell.max_gamma = 0.0;
    start_cell.sl_gamma = 0.0;
    start_cell.is_start = true;

    cell_list.push_back(start_cell);
    cell_list_index_map[startIdx] = 0;
    getOrCreateNode(startIdx);

    const double sqrt2 = std::sqrt(2.0);
    const double ds[9] = { sqrt2, 1.0, sqrt2,
                           1.0,   0.0, 1.0,
                           sqrt2, 1.0, sqrt2 };
    const double ds_beta[9] = { sqrt2, 1.0, sqrt2,
                                1.0,   1.0, 1.0,
                                sqrt2, 1.0, sqrt2 };
    constexpr double kG = 9.81;
    const double rad_per_deg = M_PI / 180.0;
    const double deg_per_rad = 180.0 / M_PI;
    const double start_alt = start_cell.altitude;
    const int start_x = startIdx % sizeX;
    const int start_y = startIdx / sizeX;

    size_t idx = 0;
    while (idx < cell_list.size()) {
        int cell_grid_idx = cell_list[idx].index;
        int cell_node = grid_to_node[cell_grid_idx];

        int ng_indices[9];
        double ng_elevations[9];
        if (!isNeighborhoodValid(cell_grid_idx, ng_indices, ng_elevations)) {
            idx++;
            continue;
        }

        // Calculate travel angles if not start cell
        if (!cell_list[idx].is_start && cell_list[idx].parent_count > 0) {
            double min_dist = std::numeric_limits<double>::max();
            const int cx = cell_grid_idx % sizeX;
            const int cy = cell_grid_idx / sizeX;
            for (int p = 0; p < cell_list[idx].parent_count; ++p) {
                const SimCell &parent = cell_list[cell_list[idx].parents[p]];
                double dx = static_cast<double>(std::abs((parent.index % sizeX) - cx));
                double dy = static_cast<double>(std::abs((parent.index / sizeX) - cy));
                double d = std::sqrt(dx * dx + dy * dy) * cellsize + parent.min_distance;
                if (d < min_dist) {
                    min_dist = d;
                }
            }
            cell_list[idx].min_distance = min_dist;
            double dh = start_alt - cell_list[idx].altitude;
            cell_list[idx].max_gamma = (min_dist > 0.0) ? (std::atan(dh / min_dist) * deg_per_rad) : 0.0;

            // Straight-line travel angle
            double dx_sl = static_cast<double>(std::abs(start_x - cx));
            double dy_sl = static_cast<double>(std::abs(start_y - cy));
            double ds_sl = std::sqrt(dx_sl * dx_sl + dy_sl * dy_sl) * cellsize;
            cell_list[idx].sl_gamma = (ds_sl > 0.0) ? (std::atan(dh / ds_sl) * deg_per_rad) : 0.0;
        }

        const bool cell_is_start = cell_list[idx].is_start;
        const double cell_z_delta = cell_list[idx].z_delta;

        // 1. calc_z_delta()
        double z_delta_ng[9];
        double altitude = ng_elevations[4]; // focal cell
        double forest = mFSI ? static_cast<double>((*mFSI)[cell_grid_idx]) : 0.0;
        double alpha_calc = static_cast<double>(mParams.alpha);

        if (!cell_is_start && mParams.forest_friction_enabled && forest > 0.0) {
            double v_fr = static_cast<double>(mParams.no_friction_effect_v);
            double no_friction_effect_zdelta = (v_fr * v_fr) / (2.0 * kG);
            if (no_friction_effect_zdelta > 0.0 && cell_z_delta < no_friction_effect_zdelta) {
                double rest = static_cast<double>(mParams.max_added_friction_forest) * forest;
                double min_fr = static_cast<double>(mParams.min_added_friction_forest);
                double slope = -(rest - min_fr) / no_friction_effect_zdelta;
                double friction = slope * cell_z_delta + rest;
                if (friction < min_fr) {
                    friction = min_fr;
                }
                alpha_calc += std::max(0.0, friction);
            } else {
                alpha_calc += static_cast<double>(mParams.min_added_friction_forest);
            }
        }
        double tan_alpha = std::tan(alpha_calc * rad_per_deg);

        for (int i = 0; i < 9; ++i) {
            double z_gamma = altitude - ng_elevations[i];
            double z_alpha = ds[i] * cellsize * tan_alpha;
            double val = cell_z_delta + z_gamma - z_alpha;
            if (val < 0.0) val = 0.0;
            if (val > static_cast<double>(mParams.max_z_delta)) val = static_cast<double>(mParams.max_z_delta);
            z_delta_ng[i] = val;
        }

        // 2. calc_persistence()
        double persistence[9] = {0.0};
        bool no_flow[9] = {true, true, true,
                           true, true, true,
                           true, true, true};
        no_flow[4] = false; // no flow to self

        if (cell_is_start || cell_list[idx].parent_count == 0) {
            for (int i = 0; i < 9; ++i) {
                persistence[i] = 1.0;
            }
        } else {
            bool parent_is_start = false;
            for (int p = 0; p < cell_list[idx].parent_count; ++p) {
                if (cell_list[cell_list[idx].parents[p]].is_start) {
                    parent_is_start = true;
                    break;
                }
            }
            if (parent_is_start) {
                for (int i = 0; i < 9; ++i) {
                    persistence[i] = 1.0;
                }
            } else {
                const int cx = cell_grid_idx % sizeX;
                const int cy = cell_grid_idx / sizeX;
                for (int p = 0; p < cell_list[idx].parent_count; ++p) {
                    const SimCell &parent = cell_list[cell_list[idx].parents[p]];
                    int dx = (parent.index % sizeX) - cx;
                    int dy = (parent.index / sizeX) - cy;

                    int p_row = dy + 1;
                    int p_col = dx + 1;
                    if (p_row >= 0 && p_row < 3 && p_col >= 0 && p_col < 3) {
                        no_flow[p_row * 3 + p_col] = false;
                    }

                    double maxweight = parent.z_delta;

                    if (dx == -1 && dy == -1) {
                        persistence[8] += maxweight; // NE
                        persistence[7] += 0.707 * maxweight; // N
                        persistence[5] += 0.707 * maxweight; // E
                    } else if (dx == -1 && dy == 0) {
                        persistence[5] += maxweight; // E
                        persistence[8] += 0.707 * maxweight; // NE
                        persistence[2] += 0.707 * maxweight; // SE
                    } else if (dx == -1 && dy == 1) {
                        persistence[2] += maxweight; // SE
                        persistence[1] += 0.707 * maxweight; // S
                        persistence[5] += 0.707 * maxweight; // E
                    } else if (dx == 0 && dy == -1) {
                        persistence[7] += maxweight; // N
                        persistence[6] += 0.707 * maxweight; // NW
                        persistence[8] += 0.707 * maxweight; // NE
                    } else if (dx == 0 && dy == 1) {
                        persistence[1] += maxweight; // S
                        persistence[0] += 0.707 * maxweight; // SW
                        persistence[2] += 0.707 * maxweight; // SE
                    } else if (dx == 1 && dy == -1) {
                        persistence[6] += maxweight; // NW
                        persistence[3] += 0.707 * maxweight; // W
                        persistence[7] += 0.707 * maxweight; // N
                    } else if (dx == 1 && dy == 0) {
                        persistence[3] += maxweight; // W
                        persistence[0] += 0.707 * maxweight; // SW
                        persistence[6] += 0.707 * maxweight; // NW
                    } else if (dx == 1 && dy == 1) {
                        persistence[0] += maxweight; // SW
                        persistence[1] += 0.707 * maxweight; // S
                        persistence[3] += 0.707 * maxweight; // W
                    }
                }
            }
        }

        for (int i = 0; i < 9; ++i) {
            if (!no_flow[i]) {
                persistence[i] = 0.0;
            }
        }

        // 3. calc_tanbeta()
        double tan_beta[9] = {0.0};
        double sum_tan_beta = 0.0;

        for (int i = 0; i < 9; ++i) {
            if (i == 4) continue;
            if (z_delta_ng[i] <= 0.0) continue;
            if (persistence[i] <= 0.0) continue;

            double slope_angle = std::atan((altitude - ng_elevations[i]) / (ds_beta[i] * cellsize));
            double beta = slope_angle + M_PI / 2.0;
            tan_beta[i] = std::tan(beta / 2.0);
            sum_tan_beta += tan_beta[i];
        }

        // 4. calc_distribution()
        double r_t[9] = {0.0};
        if (sum_tan_beta > 0.0) {
            double sum_rt_exp = 0.0;
            double rt_exp[9] = {0.0};
            double exp_param = static_cast<double>(mParams.exp);
            for (int i = 0; i < 9; ++i) {
                if (tan_beta[i] > 0.0) {
                    rt_exp[i] = std::pow(tan_beta[i], exp_param);
                    sum_rt_exp += rt_exp[i];
                }
            }
            if (sum_rt_exp > 0.0) {
                for (int i = 0; i < 9; ++i) {
                    r_t[i] = rt_exp[i] / sum_rt_exp;
                }
            }
        }

        // Detrainment (applied only on non-start forested cells when enabled)
        double active_flux = cell_list[idx].flux;
        if (!cell_is_start && mParams.forest_detrainment_enabled && forest > 0.0) {
            double v_de = static_cast<double>(mParams.no_detrainment_effect_v);
            double no_detrain_zdelta = (v_de * v_de) / (2.0 * kG);
            double min_de = static_cast<double>(mParams.min_added_detrainment_forest);
            double detrainment = 0.0;
            if (no_detrain_zdelta > 0.0 && cell_z_delta < no_detrain_zdelta) {
                double rest = static_cast<double>(mParams.max_added_detrainment_forest) * forest;
                double slope = -(rest - min_de) / no_detrain_zdelta;
                detrainment = slope * cell_z_delta + rest;
                if (detrainment < min_de) {
                    detrainment = min_de;
                }
                detrainment = std::max(0.0, detrainment);
            } else {
                detrainment = std::max(0.0, min_de);
            }
            active_flux = std::max(static_cast<double>(mParams.flux_threshold), active_flux - detrainment);
            cell_list[idx].flux = active_flux;
        }

        // Record per-path maxima for this pixel before pushing targets
        {
            UniqueNode &un = unique_nodes[cell_node];
            un.max_z_delta = std::max(un.max_z_delta, cell_z_delta);
            un.max_flux = std::max(un.max_flux, active_flux);
            un.max_fp_gamma = std::max(un.max_fp_gamma, cell_list[idx].max_gamma);
            un.max_sl_gamma = std::max(un.max_sl_gamma, cell_list[idx].sl_gamma);
        }

        double dist[9] = {0.0};
        double sum_pers_rt = 0.0;
        for (int i = 0; i < 9; ++i) {
            sum_pers_rt += persistence[i] * r_t[i];
        }

        if (sum_pers_rt > 0.0) {
            for (int i = 0; i < 9; ++i) {
                dist[i] = (persistence[i] * r_t[i]) / sum_pers_rt * active_flux;
            }
        }

        // Apply threshold and corrected flux conservation (matching com4FlowPy >= threshold)
        double threshold = static_cast<double>(mParams.flux_threshold);
        int count_alive = 0;
        double mass_to_distribute = 0.0;
        for (int i = 0; i < 9; ++i) {
            if (dist[i] >= threshold) {
                count_alive++;
            } else if (dist[i] > 0.0) {
                mass_to_distribute += dist[i];
            }
        }

        if (mass_to_distribute > 0.0 && count_alive > 0) {
            double extra = mass_to_distribute / count_alive;
            for (int i = 0; i < 9; ++i) {
                if (dist[i] >= threshold) {
                    dist[i] += extra;
                } else {
                    dist[i] = 0.0;
                }
            }
        }

        double sum_dist = 0.0;
        for (int i = 0; i < 9; ++i) sum_dist += dist[i];
        if (sum_dist != active_flux && count_alive > 0) {
            double extra = (active_flux - sum_dist) / count_alive;
            for (int i = 0; i < 9; ++i) {
                if (dist[i] >= threshold) {
                    dist[i] += extra;
                }
            }
        }

        // Generate target cells
        struct TargetNeighbor {
            int index;
            double dist;
            double z_delta;
            double elevation;
        };

        std::vector<TargetNeighbor> targets;
        targets.reserve(8);
        for (int i = 0; i < 9; ++i) {
            if (i == 4) continue;
            if (dist[i] >= threshold) {
                targets.push_back({ng_indices[i], dist[i], z_delta_ng[i], ng_elevations[i]});
            }
        }

        // Sort targets deterministically ascending by (z_delta, dist, row, col)
        std::sort(targets.begin(), targets.end(), [sizeX](const TargetNeighbor &a, const TargetNeighbor &b) {
            if (a.z_delta != b.z_delta) return a.z_delta < b.z_delta;
            if (a.dist != b.dist) return a.dist < b.dist;
            int ay = a.index / sizeX, by = b.index / sizeX;
            if (ay != by) return ay < by;
            return (a.index % sizeX) < (b.index % sizeX);
        });

        for (const auto &target : targets) {
            int pos = cell_list_index_map[target.index];
            if (pos >= (int)idx) {
                SimCell &target_cell = cell_list[pos];
                target_cell.flux += target.dist;
                bool parent_exists = false;
                for (int p = 0; p < target_cell.parent_count; ++p) {
                    if (target_cell.parents[p] == (int)idx) {
                        parent_exists = true;
                        break;
                    }
                }
                if (!parent_exists && target_cell.parent_count < 8) {
                    target_cell.parents[target_cell.parent_count++] = (int)idx;
                }
                if (target.z_delta > target_cell.z_delta) {
                    target_cell.z_delta = target.z_delta;
                }
                int child_node = grid_to_node[target.index];
                addRevEdge(child_node, cell_node);
            } else {
                if (!isNeighborhoodValid(target.index, nullptr, nullptr)) {
                    continue;
                }
                int child_node = getOrCreateNode(target.index);
                addRevEdge(child_node, cell_node);

                SimCell new_cell;
                new_cell.index = target.index;
                new_cell.flux = target.dist;
                new_cell.z_delta = target.z_delta;
                new_cell.altitude = target.elevation;
                new_cell.parents[0] = (int)idx;
                new_cell.parent_count = 1;
                new_cell.min_distance = 0.0;
                new_cell.max_gamma = 0.0;
                new_cell.sl_gamma = 0.0;
                new_cell.is_start = false;

                cell_list.push_back(new_cell);
                cell_list_index_map[target.index] = static_cast<int>(cell_list.size()) - 1;
            }
        }

        idx++;
    }

    // Back-calculation on coordinate-merged directed graph (matching com4FlowPy)
    std::vector<std::pair<int, int>> infra_seeds;
    for (int ni = 0; ni < static_cast<int>(unique_nodes.size()); ++ni) {
        if (unique_nodes[ni].back_calc_val > 0) {
            infra_seeds.push_back({unique_nodes[ni].back_calc_val, ni});
        }
    }
    if (!infra_seeds.empty()) {
        std::sort(infra_seeds.begin(), infra_seeds.end(), [](const auto &a, const auto &b) {
            return a.first > b.first;
        });
        std::vector<int> visit_gen(unique_nodes.size(), 0);
        std::vector<int> dfs_stack;
        dfs_stack.reserve(unique_nodes.size());
        int gen = 0;
        for (const auto &seed : infra_seeds) {
            int val = seed.first;
            int start_node = seed.second;
            if (unique_nodes[start_node].back_calc_val > val) {
                continue;
            }
            gen++;
            dfs_stack.clear();
            dfs_stack.push_back(start_node);
            while (!dfs_stack.empty()) {
                int u = dfs_stack.back();
                dfs_stack.pop_back();
                if (visit_gen[u] == gen) {
                    continue;
                }
                if (u != start_node && unique_nodes[u].back_calc_val >= val) {
                    continue;
                }
                unique_nodes[u].back_calc_val = std::max(unique_nodes[u].back_calc_val, val);
                visit_gen[u] = gen;
                const UniqueNode &un = unique_nodes[u];
                for (uint8_t p = 0; p < un.rev_parent_count; ++p) {
                    dfs_stack.push_back(un.rev_parents[p]);
                }
            }
        }
    }

    // Reset thread-local index lookup maps for visited pixels
    for (const auto &node : unique_nodes) {
        cell_list_index_map[node.grid_idx] = -1;
        grid_to_node[node.grid_idx] = -1;
    }

    // Write-back reduction phase under output lock (once per unique pixel per start cell)
    std::lock_guard<std::mutex> lock(mOutputMutex);
    for (const auto &node : unique_nodes) {
        int gidx = node.grid_idx;
        mEnergy[gidx] = std::max(mEnergy[gidx], static_cast<float>(node.max_z_delta));
        mFlux[gidx] = std::max(mFlux[gidx], static_cast<float>(node.max_flux));
        mCount[gidx]++;
        energySumAcc[gidx] += node.max_z_delta;
        mFpTravelAngle[gidx] = std::max(mFpTravelAngle[gidx], static_cast<float>(node.max_fp_gamma));
        mSlTravelAngle[gidx] = std::max(mSlTravelAngle[gidx], static_cast<float>(node.max_sl_gamma));
        mBackCalc[gidx] = std::max(mBackCalc[gidx], node.back_calc_val);
    }
}
