#include "deadtree.h"

#include "exception.h"
#include "snag.h"
#include "species.h"
#include "stamp.h"
#include "tree.h"

DeadTree::DeadTree(const Tree *tree, double stem_fraction)
{
    mSpecies = tree->species();
    QPointF tree_pos = tree->position();
    mX = tree_pos.x();
    mY = tree_pos.y();
    mVolume = static_cast<float>(tree->volume() * stem_fraction);
    mInititalBiomass = static_cast<float>(tree->biomassStem() * stem_fraction);
    mBiomass = mInititalBiomass;
    mCrownRadius = tree->crownRadius();
    mDBH = tree->dbh();
    if (mInititalBiomass <= 0.)
        throw IException("DeadTree: invalid stem biomass of <=0!");
    // death reason:
    if (tree->isDead()) mDeathReason = 1; // mortality
    if (tree->isDeadBarkBeetle()) mDeathReason = 2;
    if (tree->isDeadWind()) {
        mDeathReason = 3;
        mIsStanding = false; // wind disturbed trees go to the ground immediately
    }
    if (tree->isDeadFire()) mDeathReason = 4;
    if (tree->isCutdown()) {
        mDeathReason = 5;
        mIsStanding = false; // drop down to the ground immediately
    }
}

DeadTree DeadTree::createInitialized(const Species *species, double x, double y,
                                   double dbh, double height, double remainingFrac,
                                   bool standing, int yearsStanding, int yearsDowned,
                                   std::uint8_t reason)
{
    if (!species || dbh <= 0. || height <= 0. || remainingFrac <= 0. || remainingFrac > 1.0)
        throw IException("DeadTree::createInitialized: invalid parameters!");

    DeadTree dt;
    dt.mSpecies = species;
    dt.mX = static_cast<float>(x);
    dt.mY = static_cast<float>(y);
    dt.mDBH = static_cast<float>(dbh);
    dt.mVolume = static_cast<float>(species->volumeFactor() * dbh * dbh * height * 0.0001);
    dt.mInititalBiomass = static_cast<float>(species->biomassStem(dbh));
    if (dt.mInititalBiomass <= 0.)
        throw IException("DeadTree::createInitialized: invalid stem biomass of <=0!");
    dt.mBiomass = static_cast<float>(dt.mInititalBiomass * remainingFrac);
    const Stamp *st = species->stamp(static_cast<float>(dbh), static_cast<float>(height));
    dt.mCrownRadius = st ? st->crownRadius() : 0.f;
    dt.mIsStanding = standing;
    dt.mDeathReason = reason;
    dt.mYearsStandingDead = static_cast<short int>(yearsStanding);
    dt.mYearsDowned = static_cast<short int>(yearsDowned);
    dt.updateDecayClass();
    return dt;
}

void DeadTree::setDowned()
{
    mIsStanding = false;
    if (mYearsStandingDead == 0 && mYearsDowned == 0)
        mYearsDowned = 1;
}

bool DeadTree::calculate(double climate_factor, CNPair &rFlux_to_atmosphere, CNPair &rFlux_to_refr)
{
    if (!species())
        return false;

    if (mYearsStandingDead == 0 && mYearsDowned == 0 && !isStanding()) {
        // special case: snags start as downed -> immediately transfer all biomass to DWD pools
        rFlux_to_refr.C += mBiomass * biomassCFraction;
        rFlux_to_refr.N += mInititalBiomass * biomassCFraction / species()->cnWood();
    }

    if (isStanding()) {
        mYearsStandingDead++;
        calculateSnag(climate_factor, rFlux_to_atmosphere, rFlux_to_refr);
    } else {
        // lying deadwood
        mYearsDowned++;
        return calculateDWD(climate_factor, rFlux_to_atmosphere, rFlux_to_refr);
    }
    return true;
}

void DeadTree::calculateSnag(double climate_factor_re, CNPair &rFlux_to_atmosphere, CNPair &rFlux_to_refr)
{

    // update biomass, use decomposition rate for snags
    double decay_factor = model_exp(-species()->snagKsw() * climate_factor_re);
    rFlux_to_atmosphere.C += mBiomass * (1. - decay_factor) * biomassCFraction;
    mBiomass *= decay_factor;

    updateDecayClass();

    // calculate probability of falling down
    double p_fall;
    p_fall = log(2.) / ( species()->snagHalflife() / climate_factor_re );

    // transfer to DWD?
    if (drandom() < p_fall) {
        mIsStanding = false;
        // explict transfer of biomass to DWD pool of the soil
        // Important for tracking biomass and carbon balance:
        // the "real" tracking of DWD biomass is in the soil pools (Yr). Upon falling, biomass
        // is transffered to Yr (and also reported in carbon outputs).
        // here we continue to track individual DWD pieces, but that does *not* affect
        // carbon pools and is only for tracking decay classes!
        rFlux_to_refr.C += mBiomass * biomassCFraction;
        rFlux_to_refr.N += mInititalBiomass * biomassCFraction / species()->cnWood();
    }
}

bool DeadTree::calculateDWD(double climate_factor_re, CNPair &rFlux_to_atmosphere, CNPair &rFlux_to_refr)
{
    Q_UNUSED(rFlux_to_atmosphere)
    Q_UNUSED(rFlux_to_refr)
    // Downed deadwood biomass/carbon is tracked in Soil::mYR once downed;
    // keep updating mBiomass here only to track decay classes (drop out < 5%).
    if (!species())
        return false;

    double decay_factor = exp(-species()->snagKyr() * climate_factor_re);
    mBiomass *= decay_factor;

    updateDecayClass();

    // drop out?
    if (proportionBiomass() < 0.05) {
        // set ptr to 0 -> mark to be cleared
        mSpecies = nullptr;
        return false;
    }
    return true;
}

void DeadTree::updateDecayClass()
{
    double remaining = proportionBiomass();
    mDecayClass = 5;
    auto thresholds = Snag::decayClassThresholds();
    if (remaining > thresholds[0]) mDecayClass = 4;
    if (remaining > thresholds[1]) mDecayClass = 3;
    if (remaining > thresholds[2]) mDecayClass = 2;
    if (remaining > thresholds[3]) mDecayClass = 1;
    //if (mDecayClass == 5)
    //    mVolume = 0.;
}
