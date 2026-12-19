#pragma once
#include "Copy.hpp"
#include "core.hpp"
#include <optional>
namespace d2::ui::v1 {
constexpr std::optional<Key> errorText(core::ErrorCode code) {
    using E = core::ErrorCode;
    switch (code) {
        case E::Ok: return std::nullopt;
        case E::InputInvalid: return Key::InputInvalid;
        case E::UnsupportedFormat: return Key::UnsupportedFormat;
        case E::RangeRequired: return Key::RangeRequired;
        case E::TooShort: return Key::TooShort;
        case E::ReadShort: return Key::ReadShort;
        case E::SourceChanged: return Key::SourceChanged;
        case E::InvalidPcm: return Key::InvalidPcm;
        case E::PeakOverRange: return Key::PeakOverRange;
        case E::Silent: return Key::Silent;
        case E::NoCandidate: return Key::NoCandidate;
        case E::LimitedMaterial: return Key::LimitedMaterial;
        case E::PartialResult: return Key::PartialResult;
        case E::TargetMissing: return Key::TargetMissing;
        case E::TargetSilent: return Key::TargetSilent;
        case E::TargetNoEvents: return Key::TargetNoEvents;
        case E::CatalogMissing: return Key::CatalogMissing;
        case E::CatalogInvalid: return Key::CatalogInvalid;
        case E::NoAlternative: return Key::NoAlternative;
        case E::FidelityInvalid: return Key::FidelityInvalid;
        case E::TimingInvalid: return Key::TimingInvalid;
        case E::DeviceLost: return Key::DeviceLost;
        case E::ExportIo: return Key::ExportIo;
        case E::DiskFull: return Key::DiskFull;
        case E::Cancelled: return Key::Cancelled;
        case E::StaleResult: return Key::StaleResult;
        case E::NotFound: return Key::NotFound;
    }
    return Key::Unknown;
}
}
