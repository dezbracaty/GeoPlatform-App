#pragma once

#include <ModelInstanceDB.hpp>
#include <WindowDB.hpp>
#include <array>

namespace GeoPlatform::Rendering {

inline constexpr std::array platePreviewTypes{
    TypeID::PRINT_BED_DB, TypeID::MODEL_INSTANCE_DB, TypeID::TOOLPATH_PREVIEW_DB
};

inline bool includesPlatePreviewObject(const WindowDB::PlatePreview& view,
                                       const AutoRegisterDB& object) {
    if (view.scope == WindowDB::PlatePreviewScope::Unrestricted) return true;
    if (object.getTypeID() == TypeID::TOOLPATH_PREVIEW_DB)
        return object.getDBInstanceID() == view.toolpathId;
    if (view.scope != WindowDB::PlatePreviewScope::Single || !view.bedId.isValid()) return true;
    if (object.getTypeID() == TypeID::PRINT_BED_DB)
        return object.getDBInstanceID() == view.bedId;
    if (const auto* model = dynamic_cast<const ModelInstanceDB*>(&object))
        return model->getParentPrintBedDBId() == view.bedId;
    return true;
}

}
