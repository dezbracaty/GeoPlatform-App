#include "ToolpathPreviewDB.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

namespace {

std::filesystem::path testPath(const char* suffix)
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
        (std::string("libslicer_artifact_ownership_") + std::to_string(stamp) + suffix);
}

bool writeFile(const std::filesystem::path& path)
{
    std::ofstream stream(path);
    stream << "G1 X0 Y0\n";
    return stream.good();
}

} // namespace

int main()
{
    const auto temporary = testPath("_temporary.gcode");
    const auto temporaryPackage = testPath("_temporary.gcode.3mf");
    if (!writeFile(temporary) || !writeFile(temporaryPackage)) {
        std::cerr << "failed to create temporary artifact fixture\n";
        return 1;
    }
    {
        auto preview = std::make_shared<GeoPlatform::ToolpathPreviewDB>();
        GeoPlatform::ToolpathPreviewData data;
        data.printGCodePath = temporary.string();
        data.printGCodeOwnership = GeoPlatform::ToolpathArtifactOwnership::GeneratedTemporary;
        data.printGCode3mfPath = temporaryPackage.string();
        data.printGCode3mfOwnership = GeoPlatform::ToolpathArtifactOwnership::GeneratedTemporary;
        preview->setPreviewData(std::move(data));
        preview->releasePrintOutputArtifacts();
    }
    if (std::filesystem::exists(temporary) || std::filesystem::exists(temporaryPackage)) {
        std::cerr << "generated temporary print outputs were not removed\n";
        return 2;
    }

    const auto clearedTemporary = testPath("_cleared_temporary.gcode");
    if (!writeFile(clearedTemporary)) {
        std::cerr << "failed to create cleared temporary artifact fixture\n";
        return 3;
    }
    {
        auto preview = std::make_shared<GeoPlatform::ToolpathPreviewDB>();
        GeoPlatform::ToolpathPreviewData data;
        data.printGCodePath = clearedTemporary.string();
        data.printGCodeOwnership = GeoPlatform::ToolpathArtifactOwnership::GeneratedTemporary;
        preview->setPreviewData(std::move(data));
        preview->clearPreviewData();
    }
    if (std::filesystem::exists(clearedTemporary)) {
        std::cerr << "cleared temporary artifact was not removed\n";
        return 4;
    }

    const auto replacedTemporary = testPath("_replaced_temporary.gcode");
    if (!writeFile(replacedTemporary)) {
        std::cerr << "failed to create replaced temporary artifact fixture\n";
        return 5;
    }
    {
        auto preview = std::make_shared<GeoPlatform::ToolpathPreviewDB>();
        GeoPlatform::ToolpathPreviewData temporaryData;
        temporaryData.printGCodePath = replacedTemporary.string();
        temporaryData.printGCodeOwnership = GeoPlatform::ToolpathArtifactOwnership::GeneratedTemporary;
        preview->setPreviewData(std::move(temporaryData));
        preview->setPreviewData({});
    }
    if (std::filesystem::exists(replacedTemporary)) {
        std::cerr << "replaced temporary artifact was not removed\n";
        return 6;
    }

    const auto external = testPath("_external.gcode");
    const auto externalPackage = testPath("_external.gcode.3mf");
    if (!writeFile(external) || !writeFile(externalPackage)) {
        std::cerr << "failed to create external artifact fixture\n";
        return 7;
    }
    {
        auto preview = std::make_shared<GeoPlatform::ToolpathPreviewDB>();
        GeoPlatform::ToolpathPreviewData data;
        data.printGCodePath = external.string();
        data.printGCodeOwnership = GeoPlatform::ToolpathArtifactOwnership::External;
        data.printGCode3mfPath = externalPackage.string();
        data.printGCode3mfOwnership = GeoPlatform::ToolpathArtifactOwnership::External;
        preview->setPreviewData(std::move(data));
    }
    if (!std::filesystem::exists(external) || !std::filesystem::exists(externalPackage)) {
        std::cerr << "external print output was deleted\n";
        return 8;
    }
    std::error_code error;
    std::filesystem::remove(external, error);
    std::filesystem::remove(externalPackage, error);
    return 0;
}
