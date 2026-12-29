#pragma once

#include <TransDBTypes.hpp>
#include <QString>

// Application-owned DB type values. Preserve assigned and retired numeric slots.
namespace AppDBTypes {
    inline constexpr trans::TypeID UNKNOWN{0};
    // 1 was the removed GeometryDB. Keep the numeric slot unused so stored
    // type identifiers are never silently reinterpreted.
    inline constexpr trans::TypeID MATERIAL_DB{2};
    inline constexpr trans::TypeID TEXTURE_DB{3};
    inline constexpr trans::TypeID CAMERA_DB{4};
    inline constexpr trans::TypeID LIGHT_DB{5};
    inline constexpr trans::TypeID SCENE_DB{6};

    // Actor DB types
    inline constexpr trans::TypeID ACTOR_DB{10};
    // 11-14 are retired primitive actor IDs. Do not reuse.
    // 15 was the removed legacy printable-mesh type. Keep the slot unused so stored type
    // identifiers are never silently reinterpreted.
    // 16 is reserved after removal of the legacy triangle-highlight mesh type.
    // Keep the numeric slot unused so stored type identifiers are never
    // silently reinterpreted.
    inline constexpr trans::TypeID PRINT_BED_DB{17};
    inline constexpr trans::TypeID TOOLPATH_PREVIEW_DB{18};
    inline constexpr trans::TypeID SLICING_CONFIG_DB{19};
    inline constexpr trans::TypeID DEBUG_ACTOR_DB{20};  // 调试可视化 Actor
    // 21 was another removed legacy mesh type. Keep the numeric slot unused so stored
    // type identifiers are never silently reinterpreted.
    inline constexpr trans::TypeID MANUAL_SUPPORT_DB{22}; // 模型拥有的手动支撑状态与派生结果
    // 23 was the removed ManualSupportStateDB. State now belongs to the
    // ManualSupportDB aggregate; keep the numeric slot unused.
    // 24 was the removed PartPlateDB. Keep the numeric slot unused so stored
    // type identifiers are never silently reinterpreted.
    inline constexpr trans::TypeID MODEL_SURFACE_COLOR_DB{25}; // 模型拥有的正式表面颜色数据
    inline constexpr trans::TypeID TRANSIENT_POLY_DATA_ACTOR_DB{26}; // 通用临时 PolyData 渲染对象
    inline constexpr trans::TypeID PRINT_BED_TEMPLATE_DB{27}; // 不可渲染、可复用的打印床定义
    inline constexpr trans::TypeID GLB_DB{28}; // 保留完整 GLB 资产的可打印模型
    inline constexpr trans::TypeID CUT_PREVIEW_DB{29}; // 切割工具会话期间的临时渲染投影
    inline constexpr trans::TypeID MODEL_OBJECT_DB{30}; // 逻辑模型定义，不直接渲染
    inline constexpr trans::TypeID MODEL_PART_DB{31}; // Object 内独立局部网格
    inline constexpr trans::TypeID MODEL_INSTANCE_DB{32}; // Object 在场景中的一次摆放
    inline constexpr trans::TypeID MODEL_GEOMETRY_DB{33}; // Part 拥有的正式几何资源

    inline constexpr trans::TypeID SNAP_PREVIEW_DB{34}; // 视口内临时吸附高亮，使用后端无关点线数据
    inline constexpr trans::TypeID FIBER_MASK_DB{35}; // Model-owned regional fiber parameters (not printable geometry)

    // GeoPlatform specific types
    inline constexpr trans::TypeID POINT_DATA_DB{100};
    inline constexpr trans::TypeID BATCH_DATA_DB{101};

    // Window and UI management types
    inline constexpr trans::TypeID WINDOW_DB{150};
    inline constexpr trans::TypeID THEME_DB{151}; // Application-owned runtime presentation state

    // Scene environment types
    inline constexpr trans::TypeID SKYBOX_DB{180};

    // Widget DB types
    inline constexpr trans::TypeID WIDGET_DB{200};
    // 201 and 202 are retired viewport widget IDs. Do not reuse.
    inline constexpr trans::TypeID MEASUREMENT_DB{203};
    inline constexpr trans::TypeID ANNOTATION_DB{204};
    inline constexpr trans::TypeID GRID_DB{205};
    inline constexpr trans::TypeID MODEL_ORIENTATION_WIDGET_DB{206};
    inline constexpr trans::TypeID MODEL_SCALE_WIDGET_DB{207};
    inline constexpr trans::TypeID MODEL_TRANSLATE_WIDGET_DB{208};
    inline constexpr trans::TypeID CUT_PLANE_WIDGET_DB{209};
    inline constexpr trans::TypeID SELECTION_BOX_WIDGET_DB{210};
} // namespace AppDBTypes

/**
 * @brief trans::TypeID 辅助函数
 */
inline QString typeIdToString(trans::TypeID typeId) {
    switch (typeId.getValue()) {
        case AppDBTypes::UNKNOWN.getValue():
            return "UNKNOWN";
        case AppDBTypes::MATERIAL_DB.getValue():
            return "MATERIAL_DB";
        case AppDBTypes::TEXTURE_DB.getValue():
            return "TEXTURE_DB";
        case AppDBTypes::CAMERA_DB.getValue():
            return "CAMERA_DB";
        case AppDBTypes::LIGHT_DB.getValue():
            return "LIGHT_DB";
        case AppDBTypes::SCENE_DB.getValue():
            return "SCENE_DB";
        case AppDBTypes::ACTOR_DB.getValue():
            return "ACTOR_DB";
        case AppDBTypes::GLB_DB.getValue():
            return "GLB_DB";
        case AppDBTypes::CUT_PREVIEW_DB.getValue():
            return "CUT_PREVIEW_DB";
        case AppDBTypes::MODEL_OBJECT_DB.getValue():
            return "MODEL_OBJECT_DB";
        case AppDBTypes::MODEL_PART_DB.getValue():
            return "MODEL_PART_DB";
        case AppDBTypes::MODEL_INSTANCE_DB.getValue():
            return "MODEL_INSTANCE_DB";
        case AppDBTypes::MODEL_GEOMETRY_DB.getValue():
            return "MODEL_GEOMETRY_DB";
        case AppDBTypes::PRINT_BED_DB.getValue():
            return "PRINT_BED_DB";
        case AppDBTypes::PRINT_BED_TEMPLATE_DB.getValue():
            return "PRINT_BED_TEMPLATE_DB";
        case AppDBTypes::TOOLPATH_PREVIEW_DB.getValue():
            return "TOOLPATH_PREVIEW_DB";
        case AppDBTypes::SLICING_CONFIG_DB.getValue():
            return "SLICING_CONFIG_DB";
        case AppDBTypes::DEBUG_ACTOR_DB.getValue():
            return "DEBUG_ACTOR_DB";
        case AppDBTypes::FIBER_MASK_DB.getValue():
            return "FIBER_MASK_DB";
        case AppDBTypes::MANUAL_SUPPORT_DB.getValue():
            return "MANUAL_SUPPORT_DB";
        case AppDBTypes::MODEL_SURFACE_COLOR_DB.getValue():
            return "MODEL_SURFACE_COLOR_DB";
        case AppDBTypes::SNAP_PREVIEW_DB.getValue():
            return "SNAP_PREVIEW_DB";
        case AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB.getValue():
            return "TRANSIENT_POLY_DATA_ACTOR_DB";
        case AppDBTypes::POINT_DATA_DB.getValue():
            return "POINT_DATA_DB";
        case AppDBTypes::BATCH_DATA_DB.getValue():
            return "BATCH_DATA_DB";
        case AppDBTypes::WINDOW_DB.getValue():
            return "WINDOW_DB";
        case AppDBTypes::THEME_DB.getValue():
            return "THEME_DB";
        case AppDBTypes::SKYBOX_DB.getValue():
            return "SKYBOX_DB";
        case AppDBTypes::WIDGET_DB.getValue():
            return "WIDGET_DB";
        case AppDBTypes::MEASUREMENT_DB.getValue():
            return "MEASUREMENT_DB";
        case AppDBTypes::ANNOTATION_DB.getValue():
            return "ANNOTATION_DB";
        case AppDBTypes::GRID_DB.getValue():
            return "GRID_DB";
        case AppDBTypes::MODEL_ORIENTATION_WIDGET_DB.getValue():
            return "MODEL_ORIENTATION_WIDGET_DB";
        case AppDBTypes::MODEL_SCALE_WIDGET_DB.getValue():
            return "MODEL_SCALE_WIDGET_DB";
        case AppDBTypes::MODEL_TRANSLATE_WIDGET_DB.getValue():
            return "MODEL_TRANSLATE_WIDGET_DB";
        case AppDBTypes::CUT_PLANE_WIDGET_DB.getValue():
            return "CUT_PLANE_WIDGET_DB";
        case AppDBTypes::SELECTION_BOX_WIDGET_DB.getValue():
            return "SELECTION_BOX_WIDGET_DB";
        default:
            return "UNKNOWN";
    }
}

/** Actor/model family helpers. Keep type-category decisions centralized. */
constexpr bool isModelInstanceType(trans::TypeID type) noexcept {
    return type == AppDBTypes::MODEL_INSTANCE_DB;
}

constexpr bool isPrintableModelType(trans::TypeID type) noexcept {
    return isModelInstanceType(type);
}
