#include "ManualSupportOrcaScaffold.hpp"
#include "ModelSurfaceColorCodec.hpp"
#include "SurfaceColorRenderProjection.hpp"

#include <QCoreApplication>
#include <algorithm>
#include <iostream>
#include <set>

namespace {
int fail(const char* message) {
    std::cerr << message << std::endl;
    return 1;
}

std::set<ManualSupportOrcaScaffold::FacetLabelId> labelsOf(
    const ManualSupportOrcaScaffold& engine) {
    std::set<ManualSupportOrcaScaffold::FacetLabelId> labels;
    for (const auto& leaf : engine.collect_leaf_triangles()) labels.insert(leaf.state);
    return labels;
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    const std::vector<QVector3D> vertices{
        {0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 1}};
    const std::vector<std::array<int, 3>> triangles{
        {0, 1, 2}, {1, 3, 2}, {1, 4, 3}};
    const std::vector<std::array<int, 3>> neighbors{
        {1, -1, -1}, {0, 2, -1}, {1, -1, -1}};
    const std::vector<QVector3D> normals{
        {0, 0, 1}, {0, 0, 1}, {-1, 0, 0}};

    ManualSupportOrcaScaffold fill;
    fill.load_mesh(vertices, triangles, neighbors, normals);
    if (!fill.paint_fill(0, {0.2f, 0.2f, 0.0f}, 2, 30.0f, true))
        return fail("smart fill did not paint");
    const auto filledLeaves = fill.collect_leaf_triangles();
    if (filledLeaves.size() != 2 || labelsOf(fill) != std::set<std::uint32_t>{2})
        return fail("smart fill crossed the configured normal-angle boundary");
    if (!fill.paint_triangle(2, {1.0f, 0.2f, 0.2f}, 3) ||
        labelsOf(fill) != std::set<std::uint32_t>({2, 3}))
        return fail("triangle tool did not update the pointed facet");

    ManualSupportOrcaScaffold height;
    height.load_mesh(
        {{0, 0, 0}, {1, 0, 0}, {0, 1, 0},
         {0, 0, 1}, {1, 0, 1}, {0, 1, 1}},
        {{0, 1, 2}, {3, 4, 5}},
        {{-1, -1, -1}, {-1, -1, -1}},
        {{0, 0, 1}, {0, 0, 1}});
    if (!height.paint_height_range(0.0f, 0.2f, 4, true))
        return fail("height-range tool did not paint");
    const auto heightLeaves = height.collect_leaf_triangles();
    if (heightLeaves.size() != 1 || heightLeaves.front().sourceTriangle != 0 ||
        heightLeaves.front().state != 4)
        return fail("height-range tool selected geometry outside its Z interval");

    ManualSupportOrcaScaffold heightPreview;
    heightPreview.load_mesh(
        {{0, 0, -1}, {1, 0, 1}, {0, 1, 1}},
        {{0, 1, 2}}, {{-1, -1, -1}}, {{0, 0, 1}});
    const auto clippedHeightPreview =
        heightPreview.collect_height_range_preview(0.0f, 0.25f);
    if (clippedHeightPreview.empty())
        return fail("height-range preview did not intersect a crossing triangle");
    for (const auto& leaf : clippedHeightPreview) {
        for (const auto& vertex : leaf.vertices) {
            if (vertex.z() < -1e-5f || vertex.z() > 0.25001f)
                return fail("height-range preview leaked outside the configured Z band");
        }
    }

    // Height-range selection recursively subdivides boundary triangles. Orca
    // compacts uniform child subtrees from the leaves upward; without that
    // recursion a single tall triangle retains thousands of redundant leaves
    // and each subsequent stroke becomes progressively slower.
    ManualSupportOrcaScaffold compactHeight;
    compactHeight.load_mesh(
        {{0, 0, -8}, {8, 0, 8}, {0, 8, 8}},
        {{0, 1, 2}}, {{-1, -1, -1}}, {{0, 0, 1}});
    if (!compactHeight.paint_height_range(0.0f, 1.0f, 5, true))
        return fail("height-range compaction setup did not paint");
    const auto compactHeightState = compactHeight.snapshot_state();
    if (compactHeightState.leafLabels.size() > 256)
        return fail("height-range painting retained redundant uniform split subtrees");

    // Repeated narrow-band paint / full erase must reuse Orca-style free
    // triangle and vertex slots instead of growing storage on every cycle.
    std::vector<QVector3D> reuseVertices{{0, 0, -8}, {8, 0, 8}, {0, 8, 8}};
    std::vector<std::array<int, 3>> reuseTriangles{{0, 1, 2}};
    std::vector<std::array<int, 3>> reuseNeighbors{{-1, -1, -1}};
    std::vector<QVector3D> reuseNormals{{0, 0, 1}};
    for (int facet = 0; facet < 1024; ++facet) {
        const int first = static_cast<int>(reuseVertices.size());
        const float x = static_cast<float>(facet % 32);
        const float y = static_cast<float>(facet / 32);
        reuseVertices.insert(reuseVertices.end(),
                             {{x, y, 100}, {x + 0.25f, y, 100},
                              {x, y + 0.25f, 100}});
        reuseTriangles.push_back({first, first + 1, first + 2});
        reuseNeighbors.push_back({-1, -1, -1});
        reuseNormals.push_back({0, 0, 1});
    }
    ManualSupportOrcaScaffold reuseHeight;
    reuseHeight.load_mesh(reuseVertices, reuseTriangles,
                          reuseNeighbors, reuseNormals);
    std::size_t stableTriangleStorage = 0;
    std::size_t stableVertexStorage = 0;
    for (int cycle = 0; cycle < 30; ++cycle) {
        if (!reuseHeight.paint_height_range(
                0.0f, 1.0f, cycle % 2 == 0 ? 5 : 6, true))
            return fail("height-range reuse stress paint failed");
        if (cycle == 0) {
            stableTriangleStorage = reuseHeight.triangle_storage_size();
            stableVertexStorage = reuseHeight.vertex_storage_size();
        } else if (reuseHeight.triangle_storage_size() != stableTriangleStorage ||
                   reuseHeight.vertex_storage_size() != stableVertexStorage ||
                   reuseHeight.invalid_triangle_count() != 0 ||
                   reuseHeight.free_vertex_count() != 0) {
            return fail("height-range reuse allowed split storage to grow");
        }
        if (!reuseHeight.paint_height_range(-8.0f, 16.0f, 0, true))
            return fail("height-range reuse stress erase failed");
        if (reuseHeight.invalid_triangle_count() == 0 ||
            reuseHeight.free_vertex_count() == 0)
            return fail("height-range erase did not release reusable split storage");
    }

    // A split tree dominated by invalid children must be compacted back to
    // the original mesh, with all child and midpoint indices remapped safely.
    if (!compactHeight.paint_height_range(-8.0f, 16.0f, 0, true))
        return fail("height-range garbage collection setup erase failed");
    if (compactHeight.triangle_storage_size() != 1 ||
        compactHeight.vertex_storage_size() != 3 ||
        compactHeight.invalid_triangle_count() != 0 ||
        compactHeight.free_vertex_count() != 0)
        return fail("height-range garbage collection did not restore original storage");

    ManualSupportOrcaScaffold gaps;
    gaps.load_mesh(
        {{0, 0, 0}, {1, 0, 0}, {0, 0.1f, 0}, {0, -4, 0}, {0, 2, 0}},
        {{1, 0, 3}, {0, 1, 2}, {1, 4, 2}},
        {{1, -1, -1}, {0, 2, -1}, {1, -1, -1}},
        {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}});
    if (!gaps.paint_triangle(0, {0.3f, -0.5f, 0.0f}, 1) ||
        !gaps.paint_triangle(2, {0.3f, 0.5f, 0.0f}, 1))
        return fail("gap-fill setup failed");
    const auto gapPreview = gaps.collect_gap_fill_preview(0.2f);
    if (gapPreview.size() != 1 || gapPreview.front().state != 1 ||
        gaps.collect_leaf_triangles().size() != 2)
        return fail("gap preview did not expose the same non-mutating patch candidate");
    if (!gaps.fill_small_gaps(0.2f) || gaps.collect_leaf_triangles().size() != 3)
        return fail("gap fill did not inherit the surrounding filament");
    if (!gaps.remap_labels({0, 2, 1}) || labelsOf(gaps) != std::set<std::uint32_t>{2})
        return fail("filament remapping did not update formal labels");

    ManualSupportOrcaScaffold coloredGap;
    coloredGap.load_mesh(
        {{0, 0, 0}, {1, 0, 0}, {0, 0.1f, 0}, {0, -4, 0}, {0, 2, 0}},
        {{1, 0, 3}, {0, 1, 2}, {1, 4, 2}},
        {{1, -1, -1}, {0, 2, -1}, {1, -1, -1}},
        {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}});
    if (!coloredGap.paint_triangle(0, {0.3f, -0.5f, 0.0f}, 1) ||
        !coloredGap.paint_triangle(1, {0.3f, 0.02f, 0.0f}, 2) ||
        !coloredGap.paint_triangle(2, {0.3f, 0.5f, 0.0f}, 1))
        return fail("colored gap-fill setup failed");
    const auto coloredPreview = coloredGap.collect_gap_fill_preview(0.2f);
    if (coloredPreview.size() != 1 || coloredPreview.front().state != 1 ||
        !coloredGap.fill_small_gaps(0.2f) ||
        labelsOf(coloredGap) != std::set<std::uint32_t>{1})
        return fail("gap fill did not merge a small colored patch like Orca");

    // Fill must traverse the actual post-split leaf graph. A mixed root is not
    // a reason to stop at the single pointed leaf.
    ManualSupportOrcaScaffold splitFill;
    splitFill.load_mesh(
        {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}},
        {{0, 1, 2}, {1, 3, 2}},
        {{1, -1, -1}, {0, -1, -1}},
        {{0, 0, 1}, {0, 0, 1}});
    splitFill.set_triangle_splitting_enabled(true);
    splitFill.set_cursor_radius(0.16f);
    splitFill.set_active_paint_state(1);
    const QPoint splitStamp(10, 10);
    splitFill.update_external_hit(
        {true, splitStamp, 0, 0, {0.32f, 0.32f, 0.0f}, {0, 0, 10}});
    if (!splitFill.on_mouse_left_down({splitStamp}) ||
        !splitFill.on_mouse_left_up({splitStamp}))
        return fail("split-fill setup brush did not produce formal leaves");
    const auto splitPreview = splitFill.collect_fill_preview(
        0, {0.04f, 0.82f, 0.0f}, 30.0f, true);
    if (splitPreview.size() <= 1)
        return fail("fill stopped at one leaf inside a mixed split root");
    if (!splitFill.paint_fill(0, {0.04f, 0.82f, 0.0f}, 2, 30.0f, true))
        return fail("leaf-level fill did not update its connected region");

    // Gap fill must likewise see a small unlabeled leaf component embedded in
    // one split original triangle.
    ManualSupportOrcaScaffold splitGap;
    splitGap.load_mesh(
        {{0, 0, 0}, {2, 0, 0}, {0, 2, 0}},
        {{0, 1, 2}}, {{-1, -1, -1}}, {{0, 0, 1}});
    if (!splitGap.paint_triangle(0, {0.1f, 0.1f, 0.0f}, 1))
        return fail("split-gap setup could not paint the source triangle");
    splitGap.set_triangle_splitting_enabled(true);
    splitGap.set_cursor_radius(0.12f);
    const QPoint eraseStamp(20, 20);
    splitGap.update_external_hit(
        {true, eraseStamp, 0, 0, {0.5f, 0.5f, 0.0f}, {0, 0, 10}});
    ManualSupportOrcaScaffold::MouseInput eraseInput{eraseStamp};
    eraseInput.shiftDown = true;
    if (!splitGap.on_mouse_left_down(eraseInput) ||
        !splitGap.on_mouse_left_up(eraseInput))
        return fail("split-gap setup brush did not erase a formal leaf patch");
    const auto gapState = splitGap.snapshot_state();
    if (std::find(gapState.leafLabels.begin(), gapState.leafLabels.end(), 0) ==
        gapState.leafLabels.end())
        return fail("split-gap setup contains no unlabeled leaf component");
    if (splitGap.collect_gap_fill_preview(0.2f).empty())
        return fail("split-gap preview did not find the formal leaf patch");
    if (!splitGap.fill_small_gaps(0.2f) ||
        splitGap.collect_leaf_triangles().size() != 1)
        return fail("gap fill did not close a small split-leaf component");

    // Formal colors are a complete replacement presentation. Unpainted leaves
    // remain label 0 so ModelInstanceDBSync can render one coherent surface.
    const std::vector<GeomTriangle> sourceSurface{
        {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}},
        {{1, 0, 0}, {1, 1, 0}, {0, 1, 0}}};
    ManualSupportOrcaScaffold formal;
    formal.load_mesh(
        {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}},
        {{0, 1, 2}, {1, 3, 2}},
        {{1, -1, -1}, {0, -1, -1}},
        {{0, 0, 1}, {0, 0, 1}});
    if (!formal.paint_triangle(0, {0.2f, 0.2f, 0.0f}, 3))
        return fail("formal projection setup did not paint its source facet");
    std::string encoded;
    if (!ModelSurfaceColorCodec::encode(formal.snapshot_state(), &encoded))
        return fail("formal projection setup could not encode state");
    SurfaceColorRenderProjectionInput projectionInput;
    projectionInput.sourceTriangles = sourceSurface;
    projectionInput.encodedState = std::move(encoded);
    projectionInput.topologyFingerprint =
        ModelSurfaceColorCodec::topologyFingerprint(sourceSurface);
    projectionInput.indexedTriangleCount = 2;
    const auto projection = buildSurfaceColorRenderProjection(
        std::move(projectionInput));
    if (!projection.valid || projection.labels.size() != 2)
        return fail("formal projection did not retain the complete surface");
    std::set<int> sourceFacets;
    std::set<std::uint32_t> projectedLabels;
    sourceFacets.insert(projection.sourceFacets.begin(), projection.sourceFacets.end());
    projectedLabels.insert(projection.labels.begin(), projection.labels.end());
    if (sourceFacets != std::set<int>({0, 1}) ||
        projectedLabels != std::set<std::uint32_t>({0, 3}))
        return fail("formal projection lost unpainted geometry or source mapping");

    const auto emptyProjection = packSurfaceColorRenderProjection(
        {}, {0, 1}, SurfaceColorMatrix4{
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 0, 1});
    if (!emptyProjection.valid || !emptyProjection.labels.empty() ||
        emptyProjection.cellOffsets != std::vector<std::int64_t>({0}))
        return fail("empty surface presentation was not represented as a valid clear");

    return 0;
}
