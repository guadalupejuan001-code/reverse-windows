#pragma once

#include "qssd_uefi_variables.hpp"

#include <string_view>

namespace reverse_windows {

// Microsoft Hardware Security Testability Specification v3, published by
// the virtual platform implementer. Only independently verified checks may
// contribute a bit to SecurityFeaturesVerified.
class QssdUefiHsti final {
public:
    using Guid = QssdUefiVariables::Guid;
    static constexpr Guid adapter_guid{0x03,0x14,0xdd,0xe5,0x22,0xd6,0x4e,0xc2,
                                       0x84,0x88,0xc7,0x1b,0x17,0xf5,0xe8,0x02};
    static constexpr Guid security_guid{0xc7,0x72,0xe2,0x6b,0x20,0x13,0xcd,0x4c,
                                        0x90,0x17,0xd4,0x61,0x2c,0x01,0x2b,0x25};
    static constexpr std::uint32_t version = 3, role = 3, features_size = 2;
    static constexpr std::size_t feature_size_offset = 520;
    static constexpr std::size_t required_offset = feature_size_offset + 4;
    static constexpr std::size_t implemented_offset = required_offset + features_size;
    static constexpr std::size_t verified_offset = implemented_offset + features_size;
    static constexpr std::size_t errors_offset = verified_offset + features_size;

    static std::vector<std::uint8_t> report(const QssdUefiVariables& variables) {
        QssdUefiVariables::Value secure_boot{}, setup_mode{};
        const auto secure = variables.read({QssdUefiVariables::global_guid,u"SecureBoot"},false,secure_boot);
        const auto setup = variables.read({QssdUefiVariables::global_guid,u"SetupMode"},false,setup_mode);
        std::u16string errors;
        std::uint8_t implemented = 0;
        // Prime bit 0 checks authenticated image admission with provisioned keys.
        // Read the policy flags to detect disabled configurations without
        // inferring that a policy reported as enabled is actually enforced.
        if (secure == QssdUefiVariables::success && setup == QssdUefiVariables::success &&
            secure_boot.data.size() == 1 && setup_mode.data.size() == 1 &&
            (!secure_boot.data[0] || setup_mode.data[0])) {
            implemented |= 1;
            errors += u"0x525701 UEFI Secure Boot is disabled or remains in Setup Mode\r\n";
        } else {
            errors += u"0x525701 UEFI authenticated image admission is not independently verified\r\n";
        }
        errors += u"0x525702 Measured Boot and platform key provisioning are not verified by this provider\r\n";
        errors += u"0x525703 Platform DMA isolation is not verified by this provider\r\n";

        std::vector<std::uint8_t> data(errors_offset + (errors.size() + 1) * 2);
        put(data,0,version,4);
        put(data,4,role,4);
        constexpr std::u16string_view implementation = u"REVERSE Windows Prime virtual platform HSTI v1";
        for (std::size_t i = 0; i < implementation.size(); ++i) put(data,8 + i * 2,implementation[i],2);
        put(data,feature_size_offset,features_size,4);
        data[implemented_offset] = implemented;
        for (std::size_t i = 0; i < errors.size(); ++i) put(data,errors_offset + i * 2,errors[i],2);
        return data;
    }

private:
    static void put(std::vector<std::uint8_t>& data,std::size_t offset,std::uint32_t value,unsigned width) {
        for (unsigned i = 0; i < width; ++i) data[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
    }
};

} // namespace reverse_windows
