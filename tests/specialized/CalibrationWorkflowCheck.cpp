#include <CalibrationBridge.hpp>
#include <SlicingBackend.hpp>
#include <SlicingConfigDB.hpp>
#include <SliceSettingsBridge.hpp>
#include <SlicingPreviewBridge.hpp>
#include <SliceOutputRecord.hpp>
#include <DBRelationsRegistration.hpp>
#include <InteractionRegistration.hpp>
#include "PrinterSwitchTestSupport.hpp"
#include <PrintBedDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include <DocumentManager.hpp>
#include <TaskStateNotifier.hpp>
#include <QGuiApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSet>
#include <QtQml/QQmlExtensionPlugin>
#include <miniz.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>

using namespace GeoPlatform;
Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)
namespace {
void require(bool ok, const QString& message) { if(!ok) throw std::runtime_error(message.toStdString()); }
QByteArray read(const QString& path) { QFile f(path);require(f.open(QIODevice::ReadOnly),"read "+path);return f.readAll(); }
void wait(CalibrationBridge* bridge,QSignalSpy& completion,int previous) {
    QElapsedTimer elapsed;elapsed.start();
    while(completion.count()==previous && elapsed.elapsed()<90000)QTest::qWait(10);
    require(completion.count()==previous+1,"calibration completion timeout: "+bridge->error());
    require(!bridge->busy()&&!TaskStateNotifier::instance()->isBusy(),"worker/task notifier did not finish");
}
using FiberTrials = std::map<std::uint64_t, std::vector<const libslicer::ToolpathSegment*>>;
FiberTrials poweredFiberTrials(const libslicer::ToolpathPreview& preview)
{
    FiberTrials powered;
    for (const auto& segment : preview.segments) {
        using D = libslicer::ToolpathDepositionKind;
        if (segment.deposition == D::ContinuousFiberPowered)
            powered[segment.fiber_occurrence].push_back(&segment);
        if (segment.deposition == D::ContinuousFiberPassive)
            require(segment.fiber_feed_delta_mm == 0, "passive fiber gained a powered feed command");
    }
    return powered;
}

void verifyRadiusLabelSupport(const libslicer::ToolpathPreview& preview, const std::array<double, 2>& labelRows)
{
    using D = libslicer::ToolpathDepositionKind;
    // The base plate is a rectangle with a chamfer at its lower-left
    // corner. Project the deposited beads onto its five outward normals.
    const double diagonal = std::sqrt(0.5);
    const std::array<std::pair<double, double>, 5> normals{{{-1,0},{1,0},{0,-1},{0,1},{-diagonal,-diagonal}}};
    std::array<double, 5> baseEdges;
    baseEdges.fill(-std::numeric_limits<double>::infinity());
    double platformLeft = std::numeric_limits<double>::infinity();
    const auto outward = [](const libslicer::ToolpathSegment& s, double x, double y) {
        return std::max(x * s.start_mm.x + y * s.start_mm.y, x * s.end_mm.x + y * s.end_mm.y) +
            s.width_mm / 2;
    };
    for (const auto& segment : preview.segments) {
        if (segment.deposition != D::Thermoplastic) continue;
        if (segment.layer_index == 0)
            for (std::size_t i = 0; i < normals.size(); ++i)
                baseEdges[i] = std::max(baseEdges[i], outward(segment, normals[i].first, normals[i].second));
        if (segment.layer_index == 2)
            platformLeft = std::min(platformLeft, -outward(segment, -1, 0));
    }
    require(std::isfinite(baseEdges.front()) && std::isfinite(platformLeft),
        "could not locate the sliced foundation and raised platform");
    std::array<bool, 2> printedLabels{};
    for (const auto& segment : preview.segments) {
        if (segment.deposition != D::Thermoplastic || segment.layer_index != 1 ||
            outward(segment, 1, 0) >= platformLeft) continue;
        for (std::size_t i = 0; i < normals.size(); ++i)
            require(outward(segment, normals[i].first, normals[i].second) + 0.05 < baseEdges[i],
                "sliced label extrusion extends past the supporting first layer");
        const double lower = std::min(segment.start_mm.y, segment.end_mm.y) - segment.width_mm / 2;
        const double upper = std::max(segment.start_mm.y, segment.end_mm.y) + segment.width_mm / 2;
        for (std::size_t i = 0; i < labelRows.size(); ++i)
            printedLabels[i] = printedLabels[i] || (lower <= labelRows[i] && upper >= labelRows[i]);
    }
    require(std::all_of(printedLabels.begin(), printedLabels.end(), [](bool printed) { return printed; }),
        "one or more test lines have no printed numeric label");
}

void verifyRadiusSweep(const QString& path, const std::array<double, 2>& radii, double groupSpacing)
{
    const auto code = read(path);
    require(code.count(";CALIBRATION_FIBER_SAMPLE ") == 2 && code.count(";FIBER_CUT\n") == 2,
        "radius sweep did not cut once per radius");
    const auto parsed = SlicingBackend::instance().loadGCodePreview({path.toStdString()});
    require(bool(parsed) && parsed.preview, "cannot read the radius sweep G-code");
    const auto trials = poweredFiberTrials(*parsed.preview);
    require(trials.size() == radii.size(), "radius G-code must contain one trial per radius");
    std::array<double, 2> labelRows;
    double previousOuterEdge = 0;
    std::size_t index = 0;
    const double halfTurn = std::acos(-1.0);
    for (const auto& [occurrence, segments] : trials) {
        const double radius = radii[index];
        const auto& entry = *segments.front();
        const auto& exit = *segments.back();
        const double entryY = entry.start_mm.y, exitY = exit.end_mm.y;
        labelRows[index] = entryY;
        if (index > 0) {
            const double actual = entryY - entry.width_mm / 2 - previousOuterEdge;
            require(std::abs(actual - groupSpacing) < 0.001,
                QStringLiteral("radius sweep spacing is %1 mm, expected %2 mm").arg(actual).arg(groupSpacing));
        }
        previousOuterEdge = exitY + exit.width_mm / 2;
        float right = entry.start_mm.x;
        for (const auto* s : segments)
            right = std::max({right, s->start_mm.x, s->end_mm.x});
        const double centerX = right - radius, centerY = entryY + radius;
        double deviation = 0, reverseAngle = 0, previousAngle = 0;
        for (const auto* s : segments) {
            for (const auto& point : {s->start_mm, s->end_mm}) {
                const double distance = point.x < centerX ?
                    std::min(std::abs(point.y - entryY), std::abs(point.y - exitY)) :
                    std::abs(std::hypot(point.x - centerX, point.y - centerY) - radius);
                deviation = std::max(deviation, distance);
                const double angle = point.x < centerX && point.y > centerY ? halfTurn :
                    std::clamp(std::atan2(point.x - centerX, centerY - point.y), 0., halfTurn);
                reverseAngle += std::max(0., previousAngle - angle);
                previousAngle = angle;
            }
        }
        require(std::abs(exitY - entryY - 2 * radius) < 0.001 &&
            centerX - entry.start_mm.x > 5 && centerX - exit.end_mm.x > 5 &&
            deviation < 0.002 && reverseAngle < 0.005,
            "radius trial does not trace one 180 degree semicircle with two tangent legs");
        ++index;
    }
    verifyRadiusLabelSupport(*parsed.preview, labelRows);
}

void verifyTurnFeedOnNormalSlice(const QTemporaryDir& dir)
{
    auto& backend = SlicingBackend::instance();
    require(bool(backend.applyConfigPatch({
        {"generate_reinforced_perimeters","0"}, {"generate_reinforced_infills","1"},
        {"reinforced_infill_pattern","rectilinear"}, {"reinforced_infill_density","80%"},
        {"fiber_infill_angle_sequence","0"}, {"fiber_infill_layer_interval","1"},
        {"fiber_infill_bend_radius","0.5"}})), "prepare production rounded infill");
    libslicer::SliceVolumeInput volume;
    volume.vertices = {{100,100,0},{160,100,0},{160,140,0},{100,140,0},
                       {100,100,3},{160,100,3},{160,140,3},{100,140,3}};
    volume.triangles = {{0,2,1},{0,3,2},{4,5,6},{4,6,7},{0,1,5},{0,5,4},
                        {1,2,6},{1,6,5},{2,3,7},{2,7,6},{3,0,4},{3,4,7}};
    libslicer::SliceObjectInput object;
    object.name = "Rectilinear fiber turn";
    object.volumes.push_back(std::move(volume));
    libslicer::SliceRequest request;
    request.config = *backend.configSnapshot();
    request.objects.push_back(std::move(object));
    request.output_gcode_path = dir.filePath("production-turn.gcode").toStdString();
    const auto result = backend.slice(request);
    QStringList diagnostics;
    for (const auto& diagnostic : result.diagnostics)
        diagnostics.append(QString::fromStdString(diagnostic.message));
    require(bool(result) && result.preview, "normal fiber slice failed: " + diagnostics.join("\n"));
    double curvedLength = 0, straightLength = 0;
    for (const auto& segment : result.preview->segments) {
        if (segment.deposition != libslicer::ToolpathDepositionKind::ContinuousFiberPowered ||
            segment.extrusion_role != libslicer::ToolpathExtrusionRole::ContinuousFiberInfill)
            continue;
        const double dx = std::abs(double(segment.end_mm.x) - segment.start_mm.x);
        const double dy = std::abs(double(segment.end_mm.y) - segment.start_mm.y);
        const double length = std::hypot(dx, dy);
        if (length < 0.002) continue;
        const double feedRatio = segment.fiber_feed_delta_mm / length;
        if (dx > 0.001 && dy > 0.001 && std::abs(feedRatio - 1.1) < 0.01)
            curvedLength += length;
        if ((dx < 0.0001 || dy < 0.0001) && std::abs(feedRatio - 1.0) < 0.01)
            straightLength += length;
    }
    require(curvedLength > 2 && straightLength > 20,
        "normal rectilinear infill did not use the adopted turn multiplier and original straight feed");
}

void fiberVfaWorkflow(CalibrationBridge* bridge, SlicingPreviewBridge* preview,
    QSignalSpy& completion, const QTemporaryDir& dir)
{
    using D = libslicer::ToolpathDepositionKind;
    for (const auto* radius : {"0", "1.49", "5.01"})
        require(!bridge->parameterForm(19, {{"radius",radius}}).value("fiberCanSlice").toBool(),
            "VFA accepted invalid radius");
    for (const auto& [alternate, radius] : std::array<std::pair<bool,double>,3>{{{true,4},{false,4},{true,1.5}}}) {
        const auto form = bridge->parameterForm(19, {{"radius",QString::number(radius)}, {"start","6"}, {"end","8"},
            {"step","2"}, {"band_height","0.52"}, {"alternate_layers",alternate}});
        require(form.value("fiberCanSlice").toBool(), form.value("error").toString());
        const int before = completion.count();
        require(bridge->prepare(form.value("values").toMap()), bridge->error());
        wait(bridge,completion,before);
        require(bridge->state()=="ready" && preview->geometryAvailable(), bridge->error());
        const auto path=dir.filePath(QString("vfa-%1-%2.gcode").arg(alternate?"alternate":"mixed").arg(radius));
        require(preview->exportCurrentPrintOutputAs("gcode",path),"export VFA");
        const auto code=read(path);
        const auto parsed=SlicingBackend::instance().loadGCodePreview({path.toStdString()});
        require(bool(parsed)&&parsed.preview,"parse VFA G-code");
        std::map<unsigned,std::pair<bool,bool>> layers;
        std::map<unsigned,std::set<std::uint64_t>> occurrences;
        std::map<unsigned,float> speeds;
        std::map<unsigned,std::vector<const libslicer::ToolpathSegment*>> deposited;
        for (const auto& segment : parsed.preview->segments) {
            if (segment.deposition == D::Thermoplastic) layers[segment.layer_index].first=true;
            if (segment.deposition == D::ContinuousFiberPowered || segment.deposition == D::ContinuousFiberPassive) {
                layers[segment.layer_index].second=true;
                occurrences[segment.layer_index].insert(segment.fiber_occurrence);
                if(segment.fiber_phase == libslicer::ToolpathFiberPhase::Powered ||
                    segment.fiber_phase == libslicer::ToolpathFiberPhase::Tail)
                    deposited[segment.layer_index].push_back(&segment);
                if(segment.deposition == D::ContinuousFiberPowered)
                    speeds[segment.layer_index]=std::max(speeds[segment.layer_index],segment.nominal_speed_mm_s);
            }
        }
        require(layers.size()==9 && layers[0].first && !layers[0].second,"VFA layer count or foundation");
        for(unsigned i=1;i<9;++i) {
            const bool fiber=!alternate || i%2==1;
            require(layers[i].second==fiber && layers[i].first==(!alternate || !fiber),
                QString("VFA incorrect material at layer %1").arg(i));
            if(fiber) {
                require(occurrences[i].size()==1,"VFA fiber occurrence count");
                require(std::abs(speeds[i]-(i<=4?6:8))<.02,"VFA deposition speed band");
                const auto& track=deposited.at(i);
                const auto& seam=track.front()->start_mm;
                const auto& end=track.back()->end_mm;
                require(std::hypot(end.x-seam.x,end.y-seam.y)<.01 && std::abs(end.z-seam.z)<.001,
                    QString("VFA deposited path is not closed: layer %1 seam %2,%3,%4 end %5,%6,%7 phases %8/%9").arg(i)
                        .arg(seam.x).arg(seam.y).arg(seam.z).arg(end.x).arg(end.y).arg(end.z)
                        .arg(int(track.front()->fiber_phase)).arg(int(track.back()->fiber_phase)));
                double tail=0, xmax=-std::numeric_limits<double>::infinity();
                for(const auto* segment : track) {
                    xmax=std::max({xmax,double(segment->start_mm.x),double(segment->end_mm.x)});
                    if(segment->deposition==D::ContinuousFiberPassive) {
                        require(segment->fiber_feed_delta_mm==0,"VFA passive tail has powered feed");
                        tail+=segment->deposited_path_length_mm;
                    }
                }
                require(std::abs(tail-23)<.04,"VFA passive tail does not equal cut-to-contact");
                double low=std::numeric_limits<double>::infinity(), high=-low;
                for(const auto* segment : track)
                    for(const auto& point : {segment->start_mm,segment->end_mm})
                        if(point.x>=xmax-radius-.01) {
                            low=std::min(low,double(point.y));
                            high=std::max(high,double(point.y));
                        }
                require(std::abs((high-low)/2-radius)<.025,"VFA actual return radius does not match form");
            }
        }
        const int count=alternate?4:8;
        require(code.count(";FIBER_CUT\n")==count && code.count(";FIBER_LANDING_BEGIN\n")==count &&
            code.count(";CALIBRATION_FIBER_SAMPLE ")==count,"VFA CUT/landing count");
        std::cout<<"VFA "<<(alternate?"alternating":"mixed")<<" R="<<radius<<" mm passed with "<<count
            <<" fiber layers, 6/8 mm/s deposition speeds, 23 mm passive tails and closed seams.\n";
    }
}

void fiberLoopWorkflow(CalibrationBridge* bridge, SlicingPreviewBridge* preview,
    QSignalSpy& completion, const QTemporaryDir& dir)
{
    constexpr std::array<double, 3> radii{15, 12, 9};
    auto& backend = SlicingBackend::instance();
    const auto active = backend.activeProfileSnapshot();
    const auto form = bridge->parameterForm(18);
    const auto fields = form.value("fields").toList();
    require(form.value("fiberCanSlice").toBool() && fields.size() == 3 &&
        fields[0].toMap().value("key") == "start" && fields[1].toMap().value("key") == "end" &&
        fields[2].toMap().value("key") == "step" && form.value("fiberSampleCount").toInt() == int(radii.size()),
        form.value("error").toString());
    const std::array<QVariantMap, 7> invalid{{
        {{"start","8"}}, {{"end","0.54"},{"step","0.5"}}, {{"start","300"}},
        {{"step","0"}}, {{"step","0.001"}}, {{"start","90"},{"end","70"},{"step","10"}},
        {{"step","0.0001"}}}};
    for (const auto& values : invalid)
        require(!bridge->parameterForm(18, values).value("fiberCanSlice").toBool(),
            "closed loop accepted an infeasible radius range");
    const auto unaligned = bridge->parameterForm(18, {{"end", "9.1"}});
    require(unaligned.value("fiberCanSlice").toBool() && unaligned.value("fiberSampleCount").toInt() == 2,
        "closed loop must stop on the last whole step inside the radius interval");

    const int previous = completion.count();
    require(bridge->prepare(form.value("values").toMap()), bridge->error());
    wait(bridge, completion, previous);
    require(bridge->state() == "ready" && preview->geometryAvailable(), bridge->error());
    const auto path = dir.filePath("fiber-closed-loop.gcode");
    require(preview->exportCurrentPrintOutputAs("gcode", path), "export closed loop");
    const auto code = read(path);
    require(code.count(";CALIBRATION_FIBER_SAMPLE ") == int(radii.size()) && code.count(";FIBER_CUT\n") == int(radii.size()) &&
        code.count(";FIBER_PREFEED_BEGIN\n") == int(radii.size()) && code.count(";FIBER_LANDING_BEGIN\n") == int(radii.size()),
        "loop must execute one prefeed, landing and CUT");
    const auto parsed = backend.loadGCodePreview({path.toStdString()});
    require(bool(parsed) && parsed.preview && parsed.preview->layers.size() == 4,
        "loop must print on a single layer over the three-layer base");

    using Phase = libslicer::ToolpathFiberPhase;
    using Deposition = libslicer::ToolpathDepositionKind;
    FiberTrials trials;
    for (const auto& segment : parsed.preview->segments) {
        if (segment.fiber_occurrence)
            trials[segment.fiber_occurrence].push_back(&segment);
        else
            require(segment.deposition != Deposition::ContinuousFiberPowered &&
                segment.deposition != Deposition::ContinuousFiberPassive, "fiber deposition connects separate trials");
    }
    require(trials.size() == radii.size(), "each radius needs an independent occurrence");
    std::size_t index = 0;
    double previousUpper = -std::numeric_limits<double>::infinity();
    for (const auto& [occurrence, segments] : trials) {
        const double radius = radii[index++];
        const libslicer::ToolpathSegment* landing = nullptr;
        const libslicer::ToolpathSegment* first = nullptr;
        const libslicer::ToolpathSegment* last = nullptr;
        double sweep = 0, passive = 0, finish = 0;
        for (const auto* pointer : segments) {
            const auto& segment = *pointer;
            if (segment.fiber_phase == Phase::Landing) {
                landing = &segment;
                continue; // Preloaded descent has its own XY/Z route and phase.
            }
            if (segment.fiber_phase == Phase::Finish) {
                require(segment.deposition == Deposition::None && segment.fiber_feed_delta_mm == 0,
                    "loop finish has deposition or feed");
                finish += std::hypot(segment.end_mm.x - segment.start_mm.x, segment.end_mm.y - segment.start_mm.y);
            }
            if (segment.deposition != Deposition::ContinuousFiberPowered &&
                segment.deposition != Deposition::ContinuousFiberPassive)
                continue;
            if (!first) first = &segment;
            last = &segment;
            const double cx = first->start_mm.x + radius;
            const double cy = first->start_mm.y;
            for (const auto& point : {segment.start_mm, segment.end_mm})
                require(std::abs(std::hypot(point.x - cx, point.y - cy) - radius) < 0.01 &&
                    std::abs(point.z - first->start_mm.z) < 0.0001, "loop radius or layer Z changed");
            const double angle = std::remainder(std::atan2(segment.end_mm.y - cy, segment.end_mm.x - cx) -
                std::atan2(segment.start_mm.y - cy, segment.start_mm.x - cx), 2 * std::acos(-1.));
            require(angle > -0.0001, "loop reversed direction");
            sweep += angle;
            if (segment.deposition == Deposition::ContinuousFiberPassive) {
                require(segment.fiber_feed_delta_mm == 0, "passive tail has powered feed");
                passive += segment.deposited_path_length_mm;
            }
        }
        const auto samePoint = [](const auto& a, const auto& b) {
            return std::hypot(a.x - b.x, a.y - b.y) < 0.001 && std::abs(a.z - b.z) < 0.0001;
        };
        require(landing && first && last && samePoint(landing->end_mm, first->start_mm) &&
            samePoint(first->start_mm, last->end_mm) && !samePoint(landing->start_mm, landing->end_mm),
            "loop does not close at the completed landing XYZ");
        const auto config = backend.configSnapshot();
        const double tail = std::stod(config->value("fiber_cut_to_contact_length").value());
        const double overlap = std::stod(config->value("fiber_finish_overlap_length").value());
        require(std::abs(sweep - 2 * std::acos(-1.)) < 0.001 && std::abs(passive - tail) < 0.02 &&
            std::abs(finish - overlap) < 0.02, "loop sweep, passive distance or finish distance is incorrect");
        const double lower = first->start_mm.y - radius;
        require(lower > previousUpper + 2.9, "loop rows overlap or changed order");
        previousUpper = first->start_mm.y + radius;
    }
    const auto after = backend.activeProfileSnapshot();
    require(active && after && active->revision == after->revision && active->config.values() == after->config.values(),
        "loop calibration changed the active configuration");
}

void fiberTurnWorkflow(CalibrationBridge* bridge, SlicingPreviewBridge* preview,
    QSignalSpy& completion, const QTemporaryDir& dir)
{
    auto& backend = SlicingBackend::instance();
    const auto currentMultiplier = [&] {
        return backend.configSnapshot()->value("fiber_infill_turn_feed_multiplier").value_or("");
    };
    const auto prepare = [&](const QVariantMap& values, int expectedLines) {
        const auto form = bridge->parameterForm(values.value("mode").toInt(), values);
        require(form.value("fiberCanSlice").toBool() &&
            form.value("fiberSampleCount").toInt() == expectedLines, form.value("error").toString());
        const auto previous = completion.count();
        require(bridge->prepare(form.value("values").toMap()), bridge->error());
        wait(bridge, completion, previous);
        require(bridge->state() == "ready" && preview->geometryAvailable(), bridge->error());
    };
    const auto defaultRadius = bridge->parameterForm(16);
    const auto defaultFlow = bridge->parameterForm(17);
    require(defaultRadius.value("fiberSampleCount").toInt() == 6 &&
        defaultFlow.value("fiberSampleCount").toInt() == 5, "default turn sweeps need one line per value");
    require(!defaultFlow.value("values").toMap().contains("repeats"),
        "turn flow form must not expose repetitions");
    const auto radiusDefaults = defaultRadius.value("values").toMap();
    require(radiusDefaults.value("group_spacing") == "3" && !radiusDefaults.contains("turn_angle") &&
        !radiusDefaults.contains("turn_pitch") && !radiusDefaults.contains("repeats"),
        "radius form must expose spacing and a single fixed semicircle per radius");
    require(!bridge->parameterForm(16, {{"group_spacing","-1"}}).value("fiberCanSlice").toBool() &&
        !bridge->parameterForm(16, {{"end","0"}}).value("fiberCanSlice").toBool(),
        "radius form accepted negative spacing or a zero radius");
    prepare({{"mode",14},{"start","1"},{"end","2"},{"step","1"}}, 2);
    prepare({{"mode",15},{"start","245"},{"end","240"},{"step","5"}}, 2);
    // Seed the active process explicitly: the selected production preset may
    // inherit the turn multiplier rather than carry a concrete override.
    require(bool(backend.applyConfigPatch({{"enable_arc_fitting","0"},
        {"fiber_infill_turn_feed_multiplier","1"}})), "set the linearized arc and active process fixture");
    require(currentMultiplier() == "1", "active process fixture did not retain its initial turn multiplier");
    const QVariantMap radius{{"mode",16},{"start","0.8"},{"end","0.6"},{"step","0.2"}};
    prepare(radius, 2);
    const QString defaultRadiusPath = dir.filePath("fiber-turn-radius-default.gcode");
    require(preview->exportCurrentPrintOutputAs("gcode", defaultRadiusPath), "export default radius sweep");
    verifyRadiusSweep(defaultRadiusPath, {0.8, 0.6}, 3);

    auto customRadius = radius;
    customRadius["start"] = "0.825";
    customRadius["end"] = "0.375";
    customRadius["step"] = "0.45";
    customRadius["group_spacing"] = "4.25";
    prepare(customRadius, 2);
    const QString customRadiusPath = dir.filePath("fiber-turn-radius-custom.gcode");
    require(preview->exportCurrentPrintOutputAs("gcode", customRadiusPath), "export custom radius sweep");
    verifyRadiusSweep(customRadiusPath, {0.825, 0.375}, 4.25);

    const QVariantMap flow{{"mode",17},{"start","90"},{"end","110"},{"step","20"},
        {"fixed_radius","0.75"},{"turn_pitch","2.4"}};
    auto invalid = flow;
    invalid["turn_pitch"] = "1.4";
    require(!bridge->parameterForm(17, invalid).value("fiberCanSlice").toBool(),
        "turn flow accepted a return pitch smaller than the bend diameter");
    prepare(flow, 2);
    const QString flowPath = dir.filePath("fiber-turn-flow.gcode");
    require(preview->exportCurrentPrintOutputAs("gcode", flowPath) &&
        preview->exportCurrentPrintOutputAs("gcode-3mf", dir.filePath("fiber-turn-flow.gcode.3mf")),
        "export fiber turn flow outputs");
    const auto flowCode = read(flowPath);
    require(flowCode.count(";CALIBRATION_FIBER_SAMPLE ") == 2 && flowCode.count(";FIBER_CUT\n") == 2,
        "turn flow sweep did not cut once per multiplier");
    const auto parsed = backend.loadGCodePreview({flowPath.toStdString()});
    require(bool(parsed) && parsed.preview && parsed.preview->layers.size() == 4,
        "cannot read the emitted fiber turn flow G-code");
    const auto powered = poweredFiberTrials(*parsed.preview);
    require(powered.size() == 2, "flow G-code must contain one trial per multiplier");
    int flowTrial = 0;
    for (const auto& [occurrence, segments] : powered) {
        float right = segments.front()->start_mm.x;
        for (const auto* s : segments) right = std::max({right, s->start_mm.x, s->end_mm.x});
        const double tangent = right - 0.75;
        double arcFeed = 0, arcLength = 0, lineFeed = 0, lineLength = 0;
        for (const auto* s : segments) {
            const double dx = double(s->end_mm.x) - s->start_mm.x;
            const double dy = double(s->end_mm.y) - s->start_mm.y;
            const double length = std::hypot(dx, dy);
            if (!length) continue;
            if (s->start_mm.x >= tangent - 0.0001 && s->end_mm.x >= tangent - 0.0001 &&
                std::abs(dx) > 0.000001 && std::abs(dy) > 0.000001) {
                arcFeed += s->fiber_feed_delta_mm;
                arcLength += length;
            } else {
                lineFeed += s->fiber_feed_delta_mm;
                lineLength += length;
            }
        }
        const double expected = flowTrial++ == 0 ? 0.9 : 1.1;
        require(arcLength > 2 && lineLength > 30, "flow trial is missing rounded or straight travel");
        require(std::abs(lineFeed / lineLength - 1.0) < 0.001 &&
            std::abs(arcFeed / arcLength - expected) < 0.001,
            "flow multiplier affected straight feed or did not reach the linearized arcs");
    }
    auto choices = bridge->resultContext().value("turnSamples").toList();
    require(choices.size() == 2 && choices[1].toMap().value("label") == "110 %",
        "result choices do not match the printed markers");
    auto chosen = choices[1].toMap();
    chosen["observed"] = true;
    const auto beforeObservation = backend.activeProfileSnapshot();
    require(bool(beforeObservation), "turn flow needs an active profile");
    require(bridge->acceptResult(chosen), bridge->error());
    const auto afterObservation = backend.activeProfileSnapshot();
    require(afterObservation && afterObservation->revision == beforeObservation->revision &&
        beforeObservation->config.values() == afterObservation->config.values() &&
        currentMultiplier() == "1" && preview->canExportPrintOutput("gcode"),
        "saving the observation changed the active process");
    const auto record = bridge->recordPath();
    const auto observed = QJsonDocument::fromJson(read(record)).object();
    require(observed.value("applied").isBool() && !observed.value("applied").toBool() &&
        observed.value("processValue").toDouble() == 1.1, "turn observation record is missing or already applied");
    chosen["applyToProcess"] = true;
    require(bridge->acceptResult(chosen), bridge->error());
    const auto saved = QJsonDocument::fromJson(read(record)).object();
    require(saved.value("processKey") == "fiber_infill_turn_feed_multiplier" &&
        saved.value("processValue").toDouble() == 1.1 && saved.value("applied").toBool() &&
        currentMultiplier() == "1.1" && !preview->canExportPrintOutput("gcode"),
        "applying turn flow did not update only the active process and invalidate the old output");
    QFile::remove(record);
    verifyTurnFeedOnNormalSlice(dir);
    std::cout << "Fiber turn calibration: four-layer samples, executed radius and E, independent CUT, export, and active process adoption passed.\n";
}
void forms(CalibrationBridge* bridge) {
    auto view=bridge->parameterForm(3);
    require(view.value("error").toString().isEmpty(),"load library form");
    auto values=view.value("values").toMap();
    require(values.value("end")=="0.1"&&values.value("step")=="0.002"&&!values.value("print_numbers").toBool(),"library PA defaults lost in QML projection");
    view=bridge->updateParameter("pa_method","2");values=view.value("values").toMap();
    require(values.value("mode")==2&&values.value("end")=="0.08"&&values.value("print_numbers").toBool(),"PA method event not delegated to library");
    view=bridge->updateParameter("extruder_type","1");values=view.value("values").toMap();
    require(values.value("end")=="1.0"&&values.value("step")=="0.05","Bowden event not delegated to library");
    bridge->parameterForm(6);bridge->updateParameter("start","231");
    require(bridge->validateParameterForm().value("error").toString().isEmpty(),"native numeric input was unexpectedly rounded");
    view=bridge->updateParameter("start","231",true);
    require(view.value("values").toMap().value("start")=="230","temperature focus event not delegated to library");
    view=bridge->updateParameter("end","152",true);
    require(view.value("values").toMap().value("end")=="155"&&!view.value("warnings").toStringList().isEmpty(),"temperature range warning lost in transport");
    bridge->parameterForm(1);bridge->updateParameter("step","");
    require(!bridge->validateParameterForm().value("error").toString().isEmpty(),"incomplete text accepted");
    view=bridge->parameterForm(5);
    require(view.value("canRefine").toBool(),"flow refinement metadata missing");
    view=bridge->updateParameter("next_pass","");
    require(view.value("values").toMap().value("flow_type")=="3"&&!view.value("canRefine").toBool(),"flow refinement event not delegated to library");
}
QVariantMap sample(CalibrationBridge* bridge, const QString& label) {
    for (const auto& item : bridge->flowSamples()) {
        auto value=item.toMap();
        if(value.value("label").toString()==label) {value.insert("observed",true);return value;}
    }
    QStringList labels;
    for (const auto& item : bridge->flowSamples()) labels << item.toMap().value("label").toString();
    throw std::runtime_error(("missing flow sample "+label+"; available: "+labels.join(", ")).toStdString());
}
QVariant evaluate(QObject* object, const QString& code) {
    QQmlExpression expression(qmlContext(object),object,code);
    const auto result=expression.evaluate();
    require(!expression.hasError(),expression.error().toString());
    return result;
}
QObject* control(QObject* root,const QString& name) {
    QList<QObject*> pending{root};QSet<QObject*> visited;
    while(!pending.isEmpty()) {
        auto* object=pending.takeLast();
        if(!object||visited.contains(object))continue;
        visited.insert(object);
        if(object->objectName()==name)return object;
        pending.append(object->children());
        if(auto* item=qobject_cast<QQuickItem*>(object))
            for(auto* child:item->childItems())pending.append(child);
        if(auto* content=object->property("contentItem").value<QObject*>())pending.append(content);
    }
    return nullptr;
}
std::unique_ptr<QQmlEngine> flowParameterControls() {
    qmlRegisterSingletonType<CalibrationBridge>("GeoPlatform",1,0,"CalibrationBridge",&CalibrationBridge::create);
    qmlRegisterSingletonType<SliceSettingsBridge>("GeoPlatform",1,0,"SliceSettingsBridge",&SliceSettingsBridge::create);
    qmlRegisterSingletonType<TaskStateNotifier>("GeoPlatform",1,0,"TaskStateNotifier",&TaskStateNotifier::create);
    qmlRegisterSingletonType(QUrl::fromLocalFile(QStringLiteral(CALIBRATION_QML_ROOT "/global/PrintWorkspaceStyle.qml")),
        "GeoPlatform",1,0,"PrintWorkspaceStyle");
    auto engine=std::make_unique<QQmlEngine>();
    engine->addImportPath(QStringLiteral(CALIBRATION_IMPORTS));
    QQmlComponent component(engine.get(),QUrl::fromLocalFile(QStringLiteral(CALIBRATION_QML_ROOT "/components/CalibrationPanel.qml")));
    require(component.isReady(),component.errorString());
    QQuickWindow window;
    window.setGeometry(0,0,1100,850);
    std::unique_ptr<QObject> object(component.create());
    require(bool(object),component.errorString());
    auto* panel=qobject_cast<QQuickItem*>(object.get());
    require(panel!=nullptr,"production calibration panel did not create an Item");
    panel->setParentItem(window.contentItem());panel->setSize(window.size());
    window.show();QTest::qWait(30);
    evaluate(panel,"open(5)");QTest::qWait(30);
    auto* choice=qobject_cast<QQuickItem*>(control(panel,"calibrationChoice_flow_filament_slot"));
    require(choice&&choice->property("currentIndex").toInt()==0,
        "default flow material control did not display slot 1; found="+QString::number(choice!=nullptr)+
        " index="+(choice?choice->property("currentIndex").toString():"missing")+
        " form="+evaluate(panel,"JSON.stringify(form)").toString());
    require(evaluate(panel,"String(form.flow_filament_slot)").toString()=="0","default flow form did not submit slot 1");
    auto* popup=choice->property("popup").value<QObject*>();
    require(popup&&QMetaObject::invokeMethod(popup,"open"),"cannot open production material ComboBox popup");
    QTest::qWait(150);
    auto* delegate=qobject_cast<QQuickItem*>(evaluate(choice,"popup.contentItem.itemAtIndex(1)").value<QObject*>());
    require(delegate!=nullptr,"second material delegate was not instantiated");
    require(delegate->property("text").toString().startsWith("2"),"second material delegate did not show its slot number");
    QTest::mouseClick(&window,Qt::LeftButton,Qt::NoModifier,
        delegate->mapToScene(QPointF(delegate->width()/2,delegate->height()/2)).toPoint());
    QTest::qWait(30);
    require(choice->property("currentIndex").toInt()==1&&evaluate(panel,"String(form.flow_filament_slot)").toString()=="1"&&
        evaluate(panel,"context.slot").toInt()==1,"mouse-selected material display and submitted form diverged");
    auto* parameters=control(panel,"calibrationParametersPopup");
    require(parameters&&QMetaObject::invokeMethod(parameters,"close"),"cannot close production calibration parameter popup");
    QTest::qWait(30);evaluate(panel,"open(5)");QTest::qWait(30);
    require(control(panel,"calibrationChoice_flow_filament_slot")==choice,"reopening did not exercise a reused field control");
    require(choice->property("currentIndex").toInt()==0&&evaluate(panel,"String(form.flow_filament_slot)").toString()=="0"&&
        evaluate(panel,"context.slot").toInt()==0,"reopened material control retained slot 2 while submitting slot 1");
    require(QMetaObject::invokeMethod(parameters,"close"),"cannot close reopened calibration parameter popup");
    window.hide();
    std::cout<<"Production calibration QML: mouse-selected material slot and reopened library form stay consistent.\n";
    return engine;
}
void verifyProjectPresetDisplay(SliceSettingsBridge& settings, const std::vector<std::string>& ids,
                                const libslicer::ConfigSnapshot& config) {
    const auto filamentSlots = settings.filamentSlots();
    require(filamentSlots.size() == 2, "two projected material slots");
    const auto normal = filamentSlots.at(0).toMap();
    const auto generated = filamentSlots.at(1).toMap();
    const auto original = QString::fromStdString(ids.at(0));
    const auto storedId = QString::fromStdString(ids.at(1));
    const auto display = original + "(GeoPlatform active project.3mf)";
    require(normal.value("presetName").toString() == original, "a regular material label changed");
    require(generated.value("presetId").toString() == storedId &&
            generated.value("presetName").toString() == display, "generated material ID or display label");
    const auto choices = generated.value("compatiblePresets").toList();
    require(std::any_of(choices.begin(), choices.end(), [&](const QVariant& item) {
        const auto choice = item.toMap();
        return choice.value("id").toString() == storedId && choice.value("name").toString() == display;
    }), "generated material choice lost its stable ID or display label");

    auto& backend = SlicingBackend::instance();
    const auto view = backend.activeConfigView();
    require(bool(view), "active material slots are unavailable");
    const auto projections = DocumentManager::instance()->getDBInstancesByType(TypeID::SLICING_CONFIG_DB);
    require(projections.size() == 1, "document slicing configuration projection");
    const auto db = std::dynamic_pointer_cast<SlicingConfigDB>(projections.front());
    require(db && db->getFilaments().size() == 2 && db->getFilaments().at(1).presetId == ids.at(1) &&
            db->getFilaments().at(1).presetName == ids.at(1), "document database acquired the display label");

    QTemporaryDir fixtures;
    require(fixtures.isValid(), "temporary 3MF and custom preset directory");
    auto mesh = std::make_shared<libslicer::ProjectMesh>();
    mesh->vertices = {{0,0,0},{10,0,0},{0,10,0},{0,0,10}};
    mesh->triangles = {{0,2,1},{0,1,3},{0,3,2},{1,2,3}};
    libslicer::ProjectPart part;
    part.mesh = mesh;
    libslicer::ProjectObject object;
    object.name = "Project preset test";
    object.default_filament_slot = 1;
    object.parts.push_back(part);
    object.instances.emplace_back();
    libslicer::ProjectWriteRequest request;
    request.path = fixtures.filePath("project.3mf").toStdString();
    request.config = config;
    request.scene.objects.push_back(std::move(object));
    require(bool(backend.writeProject(request)), "export generated project material to 3MF");
    mz_zip_archive archive{};
    require(mz_zip_reader_init_file(&archive, request.path.c_str(), 0), "open exported 3MF archive");
    size_t size = 0;
    auto* bytes = mz_zip_reader_extract_file_to_heap(&archive, "Metadata/project_settings.config", &size, 0);
    const auto projectSettings =
        QJsonDocument::fromJson(QByteArray(static_cast<const char*>(bytes), qsizetype(size))).object();
    mz_free(bytes);
    mz_zip_reader_end(&archive);
    const auto exportedIds = projectSettings.value("filament_settings_id").toArray();
    require(exportedIds.size() == 2 && exportedIds.at(1).toString() == storedId,
            "3MF embedded filament ID used the display label");

    libslicer::ProjectReadRequest reopen;
    reopen.path = request.path;
    reopen.mode = libslicer::ProjectReadMode::Project;
    const auto reloaded = backend.readProject(reopen);
    require(reloaded && reloaded.configuration.valid(), "read back the exported 3MF");
    // Project import adds the actual filename to unmatched embedded material IDs.
    auto importedIds = ids;
    importedIds.at(1) += "(project.3mf)";
    const auto& readIds = reloaded.configuration.view().selection.filament_preset_ids;
    require(readIds == importedIds, "project import did not retain the raw material ID: " +
            QString::fromStdString(readIds.size() == 2 ? readIds.at(1) : std::string{}));

    libslicer::LibraryOptions options;
    options.user_preset_directory = fixtures.filePath("user").toStdString();
    auto library = libslicer::Library::open(options, libslicer::PresetLoadingMode::OnDemand);
    require(bool(library), "isolated custom material library");
    libslicer::ConfigSelection selection;
    selection.machine_model_id = view->selection.machine_model_id;
    selection.machine_variant_id = view->selection.machine_variant_id;
    selection.printer_preset_id = view->selection.printer_preset_id;
    selection.process_preset_id = view->selection.process_preset_id;
    selection.filament_preset_ids = {ids.front()};
    require(bool(library->activate_config(selection)), "activate ordinary material for a user preset");
    const auto active = library->active_config();
    require(active && active->valid(), "isolated active configuration");
    const auto saved = library->save_preset(active->revision, libslicer::PrinterSwitchPreset::Filament,
        libslicer::PresetSaveMode::SaveAs, ids.at(1), 0);
    require(bool(saved), "save a user material with the same literal name");
    require(std::any_of(saved.view.compatible_filaments.begin(), saved.view.compatible_filaments.end(),
        [&](const libslicer::PresetOption& option) { return option.id == ids.at(1) && option.name == ids.at(1); }),
        "a same-name user preset was relabeled");
    std::cout << "Project material display, stable DB/3MF IDs and same-name user preset passed.\n";
}

void flowWorkflow(CalibrationBridge* bridge, SliceSettingsBridge* settings, QSignalSpy& completion,
    std::unique_ptr<QQmlEngine>& qmlLifetime) {
    auto& backend=SlicingBackend::instance();
    const auto initial=backend.activeProfileSnapshot();require(bool(initial),"initial flow context");
    require(bool(backend.resizeFilamentSlots(2)),"add a second material on the shared AD5X tool");
    require(bool(backend.applyConfigPatch({{"filament_flow_ratio","1.1,0.98"},{"printable_area","0x0,320x0,320x320,0x320"},
        {"top_surface_filament_id","1"},{"sparse_infill_filament_id","1"},{"enable_support","1"}})),"prepare conflicting feature/support configuration");
    require(settings->refreshActiveConfig(),"refresh two material scene");
    const auto configured=backend.activeProfileSnapshot();
    require(configured&&configured->selection.filament_preset_ids.size()==2&&
        configured->selection.filament_preset_ids[0]==configured->selection.filament_preset_ids[1],
        "shared-tool fixture must include the same material preset in two distinct slots");
    qmlLifetime=flowParameterControls();
    const QVariantMap coarse{{"mode",5},{"flow_type","0"},{"flow_pattern","1"},{"flow_filament_slot","1"}};
    auto previous=completion.count();require(bridge->prepare(coarse),bridge->error());wait(bridge,completion,previous);
    require(bridge->state()=="ready",bridge->error());
    const auto afterPrepare=backend.activeProfileSnapshot();
    require(afterPrepare&&afterPrepare->revision==configured->revision&&afterPrepare->config.values()==configured->config.values(),
        "flow preparation changed the active configuration");
    require(!bridge->canContinueRefinement()&&!bridge->refinementForm().value("error").toString().isEmpty(),
        "unaccepted coarse result permitted refinement");
    require(bridge->resultContext().value("slot").toInt()==1,"flow target was projected as slot 1");
    auto chosen=sample(bridge,"5");
    require(chosen.value("selectable").toBool()&&std::abs(chosen.value("baseline").toDouble()-.98)<1e-6&&
        std::abs(chosen.value("candidate").toDouble()-1.029)<1e-6,
        "coarse sample computation: "+QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(chosen)).toJson(QJsonDocument::Compact)));
    auto forged=chosen;forged["taskId"]="other-task";require(!bridge->acceptResult(forged),"foreign task sample accepted");
    forged=chosen;forged["objectIndex"]=999999;require(!bridge->acceptResult(forged),"foreign object sample accepted");
    forged=chosen;forged["plateIndex"]=1;require(!bridge->acceptResult(forged),"foreign plate sample accepted");
    require(!bridge->acceptResult({{"observed",true},{"value","1.5"}}),"flow value-only input was trusted");
    forged=chosen;forged["observed"]=false;require(!bridge->acceptResult(forged),"unobserved flow accepted");
    // The candidate must come from the selected sample, regardless of numeric UI input.
    chosen.insert("value","99");chosen.insert("finalRatio",99.0);
    const auto revision=backend.activeProfileSnapshot()->revision;
    require(bridge->acceptResult(chosen),bridge->error());
    require(!bridge->configurationValid()&&bridge->canContinueRefinement(),"successful apply lost refinement eligibility");
    const auto applied=backend.activeProfileSnapshot();require(applied&&applied->revision>revision,"flow apply revision");
    require(QString::fromStdString(applied->config.value("filament_flow_ratio").value())=="1.1,1.029","flow changed the wrong slot");
    const auto record=QJsonDocument::fromJson(read(bridge->recordPath())).object();
    require(record.value("materialSlot").toInt()==1&&record.value("sampleLabel").toString()=="5"&&record.value("applied").toBool(),"flow observation identity");
    require(record.value("configurationRevision").toInteger()==qint64(revision)&&
        record.value("appliedRevision").toInteger()==qint64(applied->revision),"record claimed an incorrect atomic apply revision");
    // Orca's project preset loader splits an edited secondary slot when both
    // slots started from the same preset. Only the target slot gets a copy.
    auto expectedPresets=configured->selection.filament_preset_ids;
    require(record.value("materialPreset").toString().toStdString()==expectedPresets[1],"flow record lost the original preset");
    expectedPresets[1]+="(GPlatform active project.3mf)";
    require(applied->selection.filament_preset_ids==expectedPresets,
        "flow acceptance did not isolate the edit to the target material slot");
    verifyProjectPresetDisplay(*settings, expectedPresets, applied->config);
    require(!bridge->acceptResult(chosen)&&backend.activeProfileSnapshot()->revision==applied->revision,"sample applied twice");
    require(!SlicingPreviewBridge::instance()->printOutputReady()&&
        !SlicingPreviewBridge::instance()->canExportPrintOutput("gcode")&&
        !SlicingPreviewBridge::instance()->canExportPrintOutput("gcode-3mf"),
        "old calibration output remained printable/exportable after apply");
    auto refinement=bridge->refinementForm();
    auto values=refinement.value("values").toMap();
    require(refinement.value("error").toString().isEmpty()&&values.value("flow_type")=="1"&&values.value("flow_pattern")=="1"&&
        values.value("flow_filament_slot")=="1"&&values.value("flow_baseline_ratio")=="1.029","refinement did not preserve target/pattern/new baseline");
    require(bridge->refinementForm().value("values").toMap()==values,"reopening refinement advanced the pass twice");
    QFile::remove(bridge->recordPath());
    previous=completion.count();require(bridge->prepare(values),bridge->error());wait(bridge,completion,previous);
    require(bridge->state()=="ready",bridge->error());
    chosen=sample(bridge,"-1");
    require(std::abs(chosen.value("baseline").toDouble()-1.029)<1e-6&&std::abs(chosen.value("candidate").toDouble()-1.01871)<1e-6,
        "fine sample used the old coarse baseline: "+QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(chosen)).toJson(QJsonDocument::Compact)));

    // A real filesystem failure must leave the task and configuration usable.
    const auto records=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/calibration";
    const auto savedRecords=records+"-test-backup";
    require(QDir().rename(records,savedRecords),"stage record directory failure");
    {QFile blocker(records);require(blocker.open(QIODevice::WriteOnly),"block record directory");}
    require(!bridge->acceptResult(chosen)&&backend.activeProfileSnapshot()->revision==applied->revision,"record failure changed configuration");
    require(bridge->configurationValid()&&SlicingPreviewBridge::instance()->printOutputReady()&&
        bridge->recordPath().isEmpty()&&!bridge->canContinueRefinement(),
        "initial record failure discarded the usable task or claimed refinement eligibility");
    require(QFile::remove(records)&&QDir().rename(savedRecords,records),"restore record directory");
    require(bridge->acceptResult(chosen),bridge->error());
    require(!bridge->canContinueRefinement(),"fine pass incorrectly offers another refinement");
    require(QString::fromStdString(backend.configSnapshot()->value("filament_flow_ratio").value())=="1.1,1.01871","fine apply touched another material");
    require(backend.activeProfileSnapshot()->selection.filament_preset_ids==expectedPresets,
        "fine apply did not reuse the target slot's project preset");
    QFile::remove(bridge->recordPath());

    // Cancellation/retry uses the same target, then external editing revokes continuation.
    const auto beforeCancellation=SlicingPreviewBridge::instance()->currentOutput();
    previous=completion.count();require(bridge->prepare(coarse),bridge->error());bridge->cancel();wait(bridge,completion,previous);
    require(bridge->state()=="cancelled"&&SlicingPreviewBridge::instance()->currentOutput()==beforeCancellation&&
        !bridge->canContinueRefinement(),"flow cancellation published a result or enabled refinement");
    previous=completion.count();require(bridge->retry(),"retry flow task");wait(bridge,completion,previous);
    require(bridge->state()=="ready",bridge->error());
    require(bridge->acceptResult(sample(bridge,"0")),bridge->error());
    require(bridge->canContinueRefinement(),"zero sample apply did not permit refinement");
    const auto acceptedRevision=backend.activeProfileSnapshot()->revision;
    const auto edit=backend.applyConfigPatchIfRevision(acceptedRevision,{{"layer_height","0.22"}});
    const auto edited=backend.activeProfileSnapshot();
    require(bool(edit)&&edited&&edit.appliedRevision==edited->revision&&edit.appliedRevision>acceptedRevision,
        "atomic process edit returned the wrong revision");
    // A direct backend edit has no UI notification yet: the action entry must still reject it.
    require(!bridge->refinementForm().value("error").toString().isEmpty()&&!bridge->canContinueRefinement(),
        "refinement trusted its cached eligibility after an unnotified configuration edit");
    const auto guard=backend.applyConfigPatchIfRevision(acceptedRevision,{{"filament_flow_ratio","1,1"}});
    require(!guard&&guard.appliedRevision==0&&backend.activeProfileSnapshot()->revision==edited->revision&&
        backend.configSnapshot()->values()==edited->config.values(),"stale revision patch was accepted or altered configuration");
    require(settings->refreshActiveConfig(),"external change notification");
    require(!bridge->canContinueRefinement()&&!bridge->refinementForm().value("error").toString().isEmpty(),"stale task early return retained refinement");
    QFile::remove(bridge->recordPath());bridge->clear();
    require(settings->selectFilamentPresetForSlot(1, QString::fromStdString(expectedPresets.at(1))),
        "select generated material using its stored ID");
    require(backend.activeProfileSnapshot()->selection.filament_preset_ids == expectedPresets,
        "selecting the generated material changed the persisted ID");
    // Both logical slots use the same physical tool. PA must preserve their
    // independent material identities when producing paths and adopting a result.
    auto* preview = SlicingPreviewBridge::instance();
    const auto beforePA = backend.activeProfileSnapshot();
    require(bool(beforePA),"two-material PA fixture");
    const auto firstPA = QString::fromStdString(beforePA->config.value("pressure_advance").value()).section(',',0,0);
    for (const auto& [mode, slot] : std::array<std::pair<int,int>,4>{{{3,0},{3,1},{1,1},{2,1}}}) {
        const QVariantMap input{{"mode",mode},{"pa_filament_slot",QString::number(slot)},
            {"start","0"},{"end","0.006"},{"step","0.002"}};
        auto form = bridge->parameterForm(mode,input);
        require(form.value("context").toMap().value("slot").toInt()==slot,"PA form lost the selected material");
        previous=completion.count();require(bridge->prepare(form.value("values").toMap()),bridge->error());
        wait(bridge,completion,previous);
        require(bridge->state()=="ready",bridge->error());
        require(bridge->resultContext().value("slot").toInt()==slot,"PA result lost the selected material");
        const auto code=read(preview->printOutputPath());
        require(code.contains("SET_PRESSURE_ADVANCE") &&
            code.contains("; outer_wall_filament_id = "+QByteArray::number(slot+1)+"\n") &&
            !code.contains(";FIBER_BEGIN"),"PA generated incorrect material configuration or commands");
        const auto parsed = backend.loadGCodePreview({preview->printOutputPath().toStdString()});
        require(bool(parsed) && parsed.preview,"PA output preview missing");
        require(std::any_of(parsed.preview->segments.begin(), parsed.preview->segments.end(), [&](const auto& segment) {
            return segment.deposition == libslicer::ToolpathDepositionKind::Thermoplastic && segment.filament_id == slot;
        }),"PA output did not extrude the selected material");
        require(backend.activeProfileSnapshot()->config.values()==beforePA->config.values(),"PA changed the active profile");
    }
    require(bridge->acceptResult({{"value","0.005"},{"observed",true},{"enablePressureAdvance",true}}),bridge->error());
    const auto paValues = QString::fromStdString(backend.configSnapshot()->value("pressure_advance").value()).split(',');
    require(paValues.size()==2 && paValues[0]==firstPA && std::abs(paValues[1].toDouble()-.005)<1e-8,
        "PA result changed the wrong material slot");
    const auto paRecord=QJsonDocument::fromJson(read(bridge->recordPath())).object();
    require(paRecord.value("materialSlot").toInt()==1 && paRecord.contains("physicalTool") &&
        paRecord.contains("logicalExtruder"),"PA record lost its material tool binding");
    std::cout<<"PA: selected both shared-tool material slots, executed tower/line/pattern on the chosen slot, applied only slot 2.\n";
    QFile::remove(bridge->recordPath());bridge->clear();
    require(bool(backend.resizeFilamentSlots(1)),"restore one material");
    std::vector<std::pair<std::string,std::string>> restore;
    for(const auto* key:{"filament_flow_ratio","printable_area","top_surface_filament_id","sparse_infill_filament_id","enable_support","layer_height"})
        restore.emplace_back(key,initial->config.value(key).value());
    require(bool(backend.applyConfigPatch(restore))&&settings->refreshActiveConfig(),"restore initial calibration settings");
    std::cout<<"Constructed shared-tool flow scene: coarse/fine selection, exact target apply, stale output, cancellation/retry and revision guards passed.\n";
}
}
int main(int argc,char** argv) {
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc,argv);
    // Match the application's single-engine lifetime, including the later PA cases.
    std::unique_ptr<QQmlEngine> qmlLifetime;
    QTemporaryDir dir;
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("GeoPlatformCalibrationTests");
    QCoreApplication::setApplicationName("CalibrationWorkflow");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
    try {
        require(dir.isValid(),"temporary directory");
        qputenv("GEOPLATFORM_CONFIG_ROOT", dir.path().toUtf8());
        DBRelations::registerModule();
        GeoPlatform::Interaction::registerModule();
        auto definition=trans::TransDB::create<PrintBedTemplateDB>();
        auto bed=trans::TransDB::create<PrintBedDB>();
        require(bool(bed) && bool(definition),"print bed");
        bed->setTemplateDBId(definition->getDBInstanceID());
        auto* settings=SliceSettingsBridge::instance();
        require(PrinterSwitchTestSupport::selectMachine("Flashforge AD5X","0.4"),"test machine configuration");
        auto* bridge=CalibrationBridge::instance();
        auto* preview=SlicingPreviewBridge::instance();
        require(bridge->available(),"calibration backend unavailable");
        forms(bridge);
        QSignalSpy completion(bridge,&CalibrationBridge::completed);
        flowWorkflow(bridge,settings,completion,qmlLifetime);
        completion.clear();
        int heartbeats=0;
        QTimer heartbeat;heartbeat.setInterval(1);QObject::connect(&heartbeat,&QTimer::timeout,[&]{++heartbeats;});heartbeat.start();
        const QVariantMap line{{"mode",1},{"start","0"},{"end","0.07"},{"step","0.01"},{"print_numbers",true}};
        require(bridge->prepare(line),bridge->error());
        require(bridge->busy(),"prepare did not start asynchronously");
        wait(bridge,completion,0);
        require(bridge->state()=="ready",bridge->message()+" "+bridge->error());
        require(heartbeats>0,"GUI event loop blocked during calibration");
        require(bridge->previewActive()&&bridge->plates().size()==1&&bridge->selectedPlate()==0,"calibration output identity");
        require(preview->geometryAvailable()&&preview->printOutputReady(),"actual native toolpath preview/output missing");
        require(!preview->canResliceCurrentModel(),"calibration incorrectly allowed ordinary mesh reslice");
        require(!bridge->selectPlate(-1)&&!bridge->selectPlate(1),"invalid plate index accepted");
        const auto original=preview->printOutputPath();
        const auto exported=dir.filePath("calibration.gcode");
        require(preview->exportCurrentPrintOutputAs("gcode",exported),"export current calibration plate");
        require(read(exported)==read(original),"export changed calibration G-code");
        require(preview->canExportPrintOutput("gcode-3mf"),"calibration package not generated");
        require(preview->exportCurrentPrintOutputAs("gcode-3mf",dir.filePath("calibration.gcode.3mf")),"export calibration package");
        require(!bridge->acceptResult({{"value","0.035"},{"observed",false}}),"unobserved result accepted");
        require(bridge->acceptResult({{"value","0.035"},{"observed",true},{"enablePressureAdvance",true}}),bridge->error());
        const auto active=SlicingBackend::instance().configSnapshot();
        require(active&&std::abs(QString::fromStdString(active->value("pressure_advance").value_or("")).section(',',0,0).toDouble()-.035)<1e-8,"result wrote the wrong PA value");
        require(QFile::exists(bridge->recordPath()),"observation record not saved");
        require(!bridge->configurationValid()&&!preview->canExportPrintOutput("gcode")&&!preview->printOutputReady(),"changed calibration configuration still exportable/sendable");
        require(!preview->exportCurrentPrintOutputAs("gcode",dir.filePath("stale.gcode")),"stale output escaped export boundary");
        QFile::remove(bridge->recordPath());

        // Active production presets pack differently from Config::defaults().
        // Use enough combinations to exercise multiple native arranged plates.
        const auto patch=SlicingBackend::instance().applyConfigPatch({{"printable_area","0x0,100x0,100x100,0x100"},{"gcode_flavor","klipper"}});
        require(bool(patch),"small plate configuration");
        require(settings->refreshActiveConfig(),"refresh small plate");
        std::cout<<"Small plate snapshot: "<<SlicingBackend::instance().configSnapshot()->value("printable_area").value_or("missing")<<'\n';
        const QVariantMap pattern{{"mode",2},{"start","0"},{"end","0.1"},{"step","0.01"},{"print_numbers",true},{"speeds","60,80,100,120"},{"accelerations","1000,1500,2000,2500"}};
        int completed=completion.count();
        require(bridge->prepare(pattern),bridge->error());wait(bridge,completion,completed);
        require(bridge->state()=="ready",bridge->error());
        std::cout<<"Native PA Pattern returned "<<bridge->plates().size()<<" plate(s)\n";
        require(bridge->plates().size()>1,"multi-plate fixture did not produce multiple native plates");
        int objects=0;for(const auto& p:bridge->plates())objects+=p.toMap().value("objects").toInt();
        require(objects==16,"native PA Pattern speed/acceleration combinations changed");
        const auto firstPlate=preview->printOutputPath();
        const auto firstBytes=read(firstPlate);
        completed=completion.count();require(bridge->selectPlate(int(bridge->plates().size())-1),"select last plate");wait(bridge,completion,completed);
        require(bridge->selectedPlate()==bridge->plates().size()-1&&preview->printOutputPath()!=firstPlate,"last plate did not replace current output");
        completed=completion.count();require(bridge->selectPlate(0),"return to first plate");wait(bridge,completion,completed);
        require(preview->printOutputPath()==firstPlate&&read(firstPlate)==firstBytes,"switching plates regenerated or changed the native output");
        require(bool(SlicingBackend::instance().applyConfigPatch({{"printable_area",active->value("printable_area").value()}})),"restore normal bed size");
        require(settings->refreshActiveConfig(),"refresh normal bed size");
        const auto previous=preview->currentOutput();
        completed=completion.count();require(bridge->prepare(line),"start cancellation test");bridge->cancel();
        require(bridge->busy()&&bridge->state()=="cancelling","cancel request was treated as completion");
        wait(bridge,completion,completed);
        require(bridge->state()=="cancelled"&&preview->currentOutput()==previous,"cancelled task published a partial result");
        completed=completion.count();require(bridge->retry(),"retry cancelled native task");wait(bridge,completion,completed);
        require(bridge->state()=="ready",bridge->error());
        auto invalid=line;invalid["step"]="0";
        completed=completion.count();require(!bridge->prepare(invalid),"library preflight accepted an invalid range");
        require(completion.count()==completed&&!bridge->busy()&&!bridge->error().isEmpty(),"preflight created a task or lost its diagnostics");

        // Exercise the production dual-material configuration too. Plater's
        // embedded preset loader can leave a shorter filament_self_index than
        // filament_extruder_variant; packaging must repair metadata without
        // changing the active material configuration or calibration G-code.
        require(bool(qmlLifetime), "calibration QML engine unavailable");
        auto switchWindow = PrinterSwitchTestSupport::ensureWindow(*qmlLifetime);
        const auto decision = PrinterSwitchTestSupport::observeDecisions(settings,
            [](const QVariantMap&) { PrinterSwitchTestSupport::resolvePrinterSwitch("discard"); });
        const bool selected = PrinterSwitchTestSupport::selectMachine("CFSYS Alpha500 Printer", "0.4");
        QElapsedTimer machineWait; machineWait.start();
        while (selected && machineWait.elapsed() < 15000 &&
               (settings->machinePreparationPending() ||
                settings->selectedMachineModelId() != QStringLiteral("CFSYS Alpha500 Printer")))
            QTest::qWait(10);
        QObject::disconnect(decision);
        require(selected && !settings->machinePreparationPending() &&
                settings->selectedMachineModelId() == QStringLiteral("CFSYS Alpha500 Printer"),
                "CFSYS test machine did not finish switching");
        require(settings->filamentSlots().size()==2,"CFSYS material slots");
        require(settings->selectFilamentPresetForSlot(0,"CFSYS CIRON"),"CFSYS resin material");
        require(settings->selectFilamentPresetForSlot(1,"CFSYS CCF"),"CFSYS fiber material");
        require(settings->selectProcessPreset("CCF&CIRON @CFSYS"),"CFSYS fiber process");
        const auto dualProfile=SlicingBackend::instance().activeProfileSnapshot();
        require(dualProfile&&dualProfile->selection.filament_preset_ids.size()==2,"CFSYS dual-material fixture");
        const auto paForm = bridge->parameterForm(3);
        QVariantList paChoices;
        for (const auto& item : paForm.value("fields").toList()) {
            const auto field = item.toMap();
            if (field.value("key") == "pa_filament_slot") paChoices = field.value("choices").toList();
        }
        require(paChoices.size()==1 && paChoices.front().toMap().value("value")=="0",
            "PA offered the dedicated CCF slot for thermoplastic calibration");
        auto smallLine=line;smallLine["end"]="0.03";
        completed=completion.count();require(bridge->prepare(smallLine),bridge->error());wait(bridge,completion,completed);
        require(bridge->state()=="ready",bridge->error());
        require(preview->geometryAvailable()&&preview->canExportPrintOutput("gcode-3mf"),"CFSYS calibration preview/package");
        require(preview->exportCurrentPrintOutputAs("gcode-3mf",dir.filePath("dual-material.gcode.3mf")),"CFSYS calibration package export");
        const auto checkPressureAdvance = [&] {
            const auto code = read(preview->printOutputPath());
            require(code.contains("; generate_reinforced_perimeters = 0\n") &&
                code.contains("; generate_reinforced_infills = 0\n"),
                "PA calibration did not disable reinforcement in its effective configuration");
            require(!code.contains(";FIBER_BEGIN") && !code.contains(";FIBER_CUT") &&
                !code.contains(";TYPE:Continuous fiber") && code.contains("SET_PRESSURE_ADVANCE"),
                "PA calibration emitted fiber paths or lost PA commands");
        };
        checkPressureAdvance();
        const auto afterPackaging=SlicingBackend::instance().activeProfileSnapshot();
        require(afterPackaging&&afterPackaging->revision==dualProfile->revision&&afterPackaging->config.values()==dualProfile->config.values(),"packaging changed active calibration configuration");

        auto& backend = SlicingBackend::instance();
        const QVariantMap tower{{"mode",3},{"start","0"},{"end","0.006"},{"step","0.002"}};
        for (const auto* reinforcement : {"1","0"}) {
            require(bool(backend.applyConfigPatch({{"generate_reinforced_perimeters",reinforcement},
                {"generate_reinforced_infills",reinforcement}})) && settings->refreshActiveConfig(),
                "prepare PA reinforcement fixture");
            const auto before = backend.activeProfileSnapshot();
            require(before && before->config.value("generate_reinforced_perimeters") == reinforcement &&
                before->config.value("generate_reinforced_infills") == reinforcement,
                "PA reinforcement fixture snapshot mismatch");
            completed=completion.count();
            require(bridge->prepare(tower),bridge->error());wait(bridge,completion,completed);
            require(bridge->state()=="ready",bridge->error());
            checkPressureAdvance();
            const auto code = read(preview->printOutputPath());
            require(code.contains(";TYPE:Outer wall") && code.contains(";TYPE:Inner wall") &&
                code.contains("SET_PRESSURE_ADVANCE ADVANCE=0.006"),
                "PA tower lost the thermoplastic walls or PA sweep");
            const auto after = backend.activeProfileSnapshot();
            require(after && after->revision == before->revision && after->config.values() == before->config.values(),
                "PA calibration changed the active printing configuration");
        }
        require(bool(backend.applyConfigPatch({{"generate_reinforced_perimeters","1"},
            {"generate_reinforced_infills","1"}})) && settings->refreshActiveConfig(),
            "restore fiber process after PA tower");
        const QVariantMap fiberProfilePattern{{"mode",2},{"start","0"},{"end","0.006"},{"step","0.002"}};
        completed=completion.count();
        require(bridge->prepare(fiberProfilePattern),bridge->error());wait(bridge,completion,completed);
        require(bridge->state()=="ready",bridge->error());
        checkPressureAdvance();
        std::cout<<"PA: Alpha500 offered only CIRON, emitted no fiber with reinforcement on/off and preserved the active process.\n";
        fiberVfaWorkflow(bridge, preview, completion, dir);
        fiberLoopWorkflow(bridge, preview, completion, dir);
        fiberTurnWorkflow(bridge, preview, completion, dir);
        preview->clearPreview();bridge->clear();
        require(QFile::exists(exported),"clearing calibration deleted user export");
        bridge->shutdown();
        std::cout<<"Calibration forms, responsive native prepare/slice, real multi-plate selection, export/package, cancellation/retry, result application and stale-output guards passed.\n";
        return 0;
    } catch(const std::exception& e) {
        CalibrationBridge::instance()->shutdown();
        std::cerr<<e.what()<<'\n';return 1;
    }
}
