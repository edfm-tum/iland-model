/********************************************************************************************
**    iLand - an individual based forest landscape and disturbance model
**    https://iland-model.org
**    Copyright (C) 2009-  Werner Rammer, Rupert Seidl
**
**    This program is free software: you can redistribute it and/or modify
**    it under the terms of the GNU General Public License as published by
**    the Free Software Foundation, either version 3 of the License, or
**    (at your option) any later version.
**
**    This program is distributed in the hope that it will be useful,
**    but WITHOUT ANY WARRANTY; without even the implied warranty of
**    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**    GNU General Public License for more details.
**
**    You should have received a copy of the GNU General Public License
**    along with this program.  If not, see <http://www.gnu.org/licenses/>.
********************************************************************************************/
#include "abestandremovalout.h"
#include "globalsettings.h"

#include "forestmanagementengine.h"
#include "fmstand.h"
#include "fmunit.h"
#include "scheduler.h"
#include "species.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace ABE {

ABEStandRemovalOut::ABEStandRemovalOut()
{
    setName("Annual harvests on stand level.", "abeStandRemoval");
    setDescription("This output provides details about realized timber harvests on stand level. " \
                   "The timber is provided as standing timber per hectare. The total harvest on the stand is the sum of thinning and final.\n" \
                   "Note: If multiple activities are executed in the same year, then only the name of the last activity appears in the output.");
    columns() << OutputColumn::year()
              << OutputColumn("unitid", "unique identifier of the planning unit", OutString)
              << OutputColumn("standid", "unique identifier of the forest stand", OutInteger)
              << OutputColumn("area", "total area of the forest stand (ha)", OutDouble)
              << OutputColumn("age", "absolute stand age at the time of the activity (yrs)", OutDouble)
              << OutputColumn("activity", "name of the management activity that is executed", OutString)
              << OutputColumn("volumeAfter", "standing timber volume after the harvest operation (m3/ha)", OutDouble)
              << OutputColumn("volumeThinning", "removed timber volume due to thinning, m3/ha", OutDouble)
              << OutputColumn("volumeFinal", "removed timber volume due to final harvests (regeneration cuts), m3/ha", OutDouble)
              << OutputColumn("volumeSalvaged", "removed timber volume due to salvaging (m3/ha)", OutDouble)
              << OutputColumn("volumeDisturbed", "disturbed trees on the stand, m3/ha. Note: all killed trees are recorded here,also those trees that are not salvaged (due to size and other constraints)", OutDouble);
}

void ABEStandRemovalOut::exec()
{
    for (const FMStand *stand : ForestManagementEngine::instance()->standList()) {
        if (stand->totalHarvest()>0. ||
            stand->disturbedTimber()>0. ||
            stand->lastExecution() == ForestManagementEngine::instance()->currentYear()) {
            *this << currentYear();
            *this << stand->unit()->id() << stand->id() << stand->area() << stand->lastExecutionAge();
            *this << (stand->lastExecutedActivity()?stand->lastExecutedActivity()->name():QString());
            *this << qRound(stand->volume()*100.)/100. << stand->totalThinningHarvest() / stand->area() //  thinning alone
                                     << (stand->totalHarvest() - stand->totalThinningHarvest() - stand->salvagedTimber() ) / stand->area() // final harvests
                                     << stand->salvagedTimber() / stand->area() // salvaged timber
                                     << stand->disturbedTimber() / stand->area();  // disturbed trees on the stand (salvaged + not salvaged)

            writeRow();
        }
    }
}

void ABEStandRemovalOut::setup()
{

}

ABEStandRemovalDetailOut::ABEStandRemovalDetailOut()
{
    setName("Detailed annual harvests on stand level by species and diameter class.", "abeStandRemovalDetail");
    setDescription("This output provides realized annual timber harvests per stand polygon, species, and harvest type " \
                   "(regular harvest 'H' and salvage harvest 'S'). Counts and volumes are reported per hectare of stand area. " \
                   "The seven diameter-class columns hold harvested volume within each 10 cm DBH class and sum to the total harvested volume.");
    columns() << OutputColumn::year()
              << OutputColumn("standid", "unique identifier of the forest stand", OutInteger)
              << OutputColumn("area", "total area of the forest stand (ha)", OutDouble)
              << OutputColumn::species()
              << OutputColumn("type", "harvest type: 'H' regular harvest, 'S' salvage harvest", OutString)
              << OutputColumn("count", "number of harvested trees (N/ha)", OutDouble)
              << OutputColumn("vol_0_10", "harvested timber volume of trees with dbh < 10 cm (m3/ha)", OutDouble)
              << OutputColumn("vol_10_20", "harvested timber volume of trees with 10 <= dbh < 20 cm (m3/ha)", OutDouble)
              << OutputColumn("vol_20_30", "harvested timber volume of trees with 20 <= dbh < 30 cm (m3/ha)", OutDouble)
              << OutputColumn("vol_30_40", "harvested timber volume of trees with 30 <= dbh < 40 cm (m3/ha)", OutDouble)
              << OutputColumn("vol_40_50", "harvested timber volume of trees with 40 <= dbh < 50 cm (m3/ha)", OutDouble)
              << OutputColumn("vol_50_60", "harvested timber volume of trees with 50 <= dbh < 60 cm (m3/ha)", OutDouble)
              << OutputColumn("vol_60plus", "harvested timber volume of trees with dbh >= 60 cm (m3/ha)", OutDouble);
}

void ABEStandRemovalDetailOut::exec()
{
    const auto &details = ForestManagementEngine::instance()->harvestDetails();
    if (details.empty())
        return;

    using EntryPtr = const std::pair<const HarvestDetailKey, HarvestDetailData> *;
    std::vector<EntryPtr> rows;
    rows.reserve(details.size());
    for (const auto &kv : details) {
        if (kv.second.count > 0 && kv.second.stand && kv.second.species && kv.second.stand->area() > 0.)
            rows.push_back(&kv);
    }

    std::sort(rows.begin(), rows.end(), [](EntryPtr a, EntryPtr b) {
        if (a->first.standId != b->first.standId)
            return a->first.standId < b->first.standId;
        const QString &spA = a->second.species->id();
        const QString &spB = b->second.species->id();
        if (spA != spB)
            return spA < spB;
        return static_cast<uint8_t>(a->first.type) < static_cast<uint8_t>(b->first.type);
    });

    const int year = currentYear();
    for (EntryPtr row : rows) {
        const HarvestDetailKey &key = row->first;
        const HarvestDetailData &data = row->second;
        const double area = data.stand->area();
        const double inv_area = 1.0 / area;

        *this << year
              << key.standId
              << area
              << data.species->id()
              << (key.type == HarvestType::Harvest ? QStringLiteral("H") : QStringLiteral("S"))
              << static_cast<double>(data.count) * inv_area;
        for (int c = 0; c < HarvestDetailData::NDbhClasses; ++c)
            *this << data.volumeByDbh[c] * inv_area;
        writeRow();
    }
}

void ABEStandRemovalDetailOut::setup()
{

}




} // namespace
