#pragma once

#include <AppDBTypes.hpp>

#include <ModelInstanceDB.hpp>
#include <WindowDB.hpp>
#include <array>

namespace GeoPlatform::Rendering {

inline constexpr std::array platePreviewTypes{
    AppDBTypes::PRINT_BED_DB, AppDBTypes::MODEL_INSTANCE_DB, AppDBTypes::TOOLPATH_PREVIEW_DB
};

inline bool includesPlatePreviewObject(const WindowDB::PlatePreview& view,
                                       const AutoRegisterDB& object) {
    if (view.scope == WindowDB::PlatePreviewScope::Unrestricted) return true;
    if (object.getTypeID() == AppDBTypes::TOOLPATH_PREVIEW_DB)
        return object.getDBInstanceID() == view.toolpathId;
    if (view.scope != WindowDB::PlatePreviewScope::Single || !view.bedId.isValid()) return true;
    if (object.getTypeID() == AppDBTypes::PRINT_BED_DB)
        return object.getDBInstanceID() == view.bedId;
    if (const auto* model = dynamic_cast<const ModelInstanceDB*>(&object))
        return model->getParentPrintBedDBId() == view.bedId;
    return true;
}

}
