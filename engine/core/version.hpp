#pragma once
#include <string_view>

namespace civitas::core {

inline constexpr std::string_view kEngineName = "civitas";
inline constexpr std::string_view kEngineVersion = "1.0.0";
inline constexpr std::string_view kProjectSchemaV1 = "civitas.city/v1";
inline constexpr std::string_view kScenarioSchemaV1 = "civitas.scenario/v1";
inline constexpr std::string_view kResultSchemaV1 = "civitas.result/v1";
inline constexpr std::string_view kCheckpointSchemaV1 = "civitas.checkpoint/v1";
inline constexpr std::string_view kRunManifestSchemaV1 = "civitas.run/v1";
inline constexpr int kStateFormatVersion = 1;

} // namespace civitas::core
