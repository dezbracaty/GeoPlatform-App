#include "FilamentRenderableResource.hpp"
#include "FilamentRenderTypes.hpp"
#include "FilamentSceneAdapter.hpp"
#include "IFilamentDBSync.hpp"

#include <QSize>

#include <concepts>
#include <type_traits>
#include <utility>

int main() {
    using namespace GeoPlatform::Rendering;
    static_assert(std::is_abstract_v<IFilamentDBSync>);
    static_assert(std::same_as<
                  decltype(std::declval<IFilamentDBSync&>().synchronize(
                      std::declval<const QSize&>())),
                  void>);
    static_assert(!std::is_base_of_v<
                  IFilamentDBSync,
                  FilamentRenderableResource>);
    static_assert(!std::is_copy_constructible_v<FilamentSceneAdapter>);

    FilamentMaterialDescriptor material;
    if (material.roughness != 1.0f || material.metallic != 0.0f ||
        material.unlit || material.refractive) {
        return 1;
    }
    FilamentSceneAdapter::PickIdentitySnapshot pick;
    return pick.sceneGeneration == 0 && pick.identities.empty() ? 0 : 3;
}
