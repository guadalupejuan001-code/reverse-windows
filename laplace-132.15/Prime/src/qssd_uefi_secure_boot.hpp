#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "qssd_uefi_pe_measurement.hpp"

#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pkcs7.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#endif

namespace reverse_windows {

class QssdUefiSecureBoot {
public:
    using Bytes = std::vector<std::uint8_t>;
    static constexpr std::size_t max_database_bytes = 256 * 1024;
    static constexpr std::size_t max_profile_bytes = 24 + 4 * max_database_bytes;
    static constexpr bool supported =
#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
        true;
#else
        false;
#endif

    enum class Result { allowed, invalid_image, revoked, untrusted, unsupported };

    static std::optional<QssdUefiSecureBoot> parse(const Bytes& bytes) {
#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
        ClearErrors clear_errors;
        constexpr std::array<std::uint8_t,8> magic{'R','W','S','E','C','0','0','1'};
        constexpr std::size_t header_size = 24;
        if (bytes.size() < header_size || bytes.size() > max_profile_bytes ||
            !std::equal(magic.begin(),magic.end(),bytes.begin())) return std::nullopt;

        QssdUefiSecureBoot profile;
        std::size_t offset = header_size;
        for (unsigned index = 0; index < profile.databases_.size(); ++index) {
            const auto length = read_le(bytes.data() + magic.size() + index * 4,4);
            if (!length || length > max_database_bytes || length > bytes.size() - offset)
                return std::nullopt;
            const auto* begin = bytes.data() + offset;
            auto entries = read_database(begin,length,index < 2);
            if (!entries || (index == 0 && entries->certificates.size() != 1))
                return std::nullopt;
            profile.databases_[index].assign(begin,begin + length);
            if (index == 2) profile.trusted_ = std::move(*entries);
            if (index == 3) profile.revoked_ = std::move(*entries);
            offset += length;
        }
        if (offset != bytes.size()) return std::nullopt;
        return profile;
#else
        (void)bytes;
        return std::nullopt;
#endif
    }

    // In firmware variable order: PK, KEK, db, dbx.
    const std::array<Bytes,4>& databases() const { return databases_; }

    Result verify(const Bytes& image) const {
#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
        ClearErrors clear_errors;
        QssdUefiPeCertificateTable table;
        const auto digest = qssd_uefi_measure_pe(image,&table);
        if (!digest) return Result::invalid_image;
        if (contains_digest(revoked_,*digest)) return Result::revoked;
        if (table.byte_count > 16 * 1024 * 1024) return Result::unsupported;
        bool allowed = contains_digest(trusted_,*digest);

        const auto end = table.offset + table.byte_count;
        for (auto offset = table.offset; offset < end;) {
            constexpr unsigned certificate_header_size = 8;
            const auto* record = image.data() + offset;
            if (end - offset < certificate_header_size) return Result::invalid_image;
            const auto length = read_le(record,4);
            if (length <= certificate_header_size || length > end - offset)
                return Result::invalid_image;
            const auto padding = (8 - length % 8) % 8;
            if (padding > end - offset - length ||
                !zeroes(record + length,record + length + padding)) return Result::invalid_image;
            if (read_le(record + 4,2) != 0x0200 || read_le(record + 6,2) != 0x0002)
                return Result::unsupported;

            const auto result = verify_signature(record + certificate_header_size,
                                                 length - certificate_header_size,*digest);
            if (result != Result::allowed && result != Result::untrusted) return result;
            allowed = allowed || result == Result::allowed;
            offset += length + padding;
        }
        return allowed ? Result::allowed : Result::untrusted;
#else
        (void)image;
        return Result::unsupported;
#endif
    }

private:
    QssdUefiSecureBoot() = default;
    std::array<Bytes,4> databases_;

#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
    struct ClearErrors { ~ClearErrors() { ERR_clear_error(); } };
    using Certificate = std::shared_ptr<X509>;
    using Signed = std::unique_ptr<PKCS7,decltype(&PKCS7_free)>;
    using Store = std::unique_ptr<X509_STORE,decltype(&X509_STORE_free)>;
    using StoreContext = std::unique_ptr<X509_STORE_CTX,decltype(&X509_STORE_CTX_free)>;
    using Bio = std::unique_ptr<BIO,decltype(&BIO_free)>;
    using Object = std::unique_ptr<ASN1_OBJECT,decltype(&ASN1_OBJECT_free)>;
    using Guid = std::array<std::uint8_t,16>;

    static constexpr Guid x509_guid{0xa1,0x59,0xc0,0xa5,0xe4,0x94,0xa7,0x4a,
                                    0x87,0xb5,0xab,0x15,0x5c,0x2b,0xf0,0x72};
    static constexpr Guid sha256_guid{0x26,0x16,0xc4,0xc1,0x4c,0x50,0x92,0x40,
                                      0xac,0xa9,0x41,0xf9,0x36,0x93,0x43,0x28};

    struct Database {
        std::vector<QssdUefiDigest> digests;
        std::vector<Certificate> certificates;
    };

    struct DerValue {
        const std::uint8_t* data;
        std::size_t size;
    };

    static std::size_t read_le(const std::uint8_t* bytes,unsigned count) {
        std::size_t value = 0;
        for (unsigned i = 0; i < count; ++i) value |= std::size_t(bytes[i]) << (i * 8);
        return value;
    }

    static bool zeroes(const std::uint8_t* begin,const std::uint8_t* end) {
        return std::all_of(begin,end,[](std::uint8_t x) { return x == 0; });
    }

    static std::optional<Database> read_database(const std::uint8_t* data,std::size_t size,
                                                  bool certificates_only) {
        constexpr std::size_t header_size = 28, owner_size = 16;
        Database database;
        for (std::size_t offset = 0; offset < size;) {
            const auto* list = data + offset;
            if (size - offset < header_size) return std::nullopt;
            const auto list_size = read_le(list + 16,4);
            const auto signature_header_size = read_le(list + 20,4);
            const auto entry_size = read_le(list + 24,4);
            if (list_size > size - offset || list_size <= header_size ||
                signature_header_size != 0 || entry_size <= owner_size ||
                (list_size - header_size) % entry_size) return std::nullopt;

            const bool x509 = std::equal(x509_guid.begin(),x509_guid.end(),list);
            const bool sha256 = std::equal(sha256_guid.begin(),sha256_guid.end(),list);
            const auto value_size = entry_size - owner_size;
            if (!x509 && (!sha256 || certificates_only || value_size != QssdUefiDigest{}.size()))
                return std::nullopt;

            for (std::size_t at = header_size; at < list_size; at += entry_size) {
                const auto* value = list + at + owner_size;
                if (x509) {
                    auto certificate = read_certificate(value,value_size);
                    if (!certificate) return std::nullopt;
                    database.certificates.push_back(std::move(certificate));
                } else {
                    QssdUefiDigest digest{};
                    std::copy_n(value,digest.size(),digest.begin());
                    database.digests.push_back(digest);
                }
            }
            offset += list_size;
        }
        return database;
    }

    static Certificate read_certificate(const std::uint8_t* bytes,std::size_t size) {
        const auto* cursor = bytes;
        Certificate certificate(d2i_X509(nullptr,&cursor,static_cast<long>(size)),X509_free);
        if (!certificate || cursor != bytes + size || !X509_get0_pubkey(certificate.get())) return {};
        // Re-encode the TBS as DER instead of accepting a cached input encoding.
        if (i2d_re_X509_tbs(certificate.get(),nullptr) <= 0 ||
            i2d_X509(certificate.get(),nullptr) != static_cast<int>(size)) return {};
        Bytes canonical(size);
        auto* output = canonical.data();
        if (i2d_X509(certificate.get(),&output) != static_cast<int>(size) ||
            !std::equal(canonical.begin(),canonical.end(),bytes)) return {};
        return certificate;
    }

    static bool contains_digest(const Database& database,const QssdUefiDigest& digest) {
        return std::find(database.digests.begin(),database.digests.end(),digest) != database.digests.end();
    }

    // Consume a definite, canonical DER TLV with a one-byte tag.
    static std::optional<DerValue> take_der(DerValue& input,std::uint8_t tag) {
        if (input.size < 2 || input.data[0] != tag) return std::nullopt;
        const auto marker = input.data[1];
        std::size_t header = 2;
        std::size_t value_size = marker;
        if (marker & 0x80) {
            const unsigned length_bytes = marker & 0x7fU;
            if (!length_bytes || length_bytes > sizeof(std::size_t) ||
                length_bytes > input.size - header || !input.data[header]) return std::nullopt;
            value_size = 0;
            for (unsigned i = 0; i < length_bytes; ++i)
                value_size = (value_size << 8) | input.data[header++];
            if (value_size < 128) return std::nullopt;
        }
        if (value_size > input.size - header) return std::nullopt;
        const DerValue value{input.data + header,value_size};
        input.data += header + value_size;
        input.size -= header + value_size;
        return value;
    }

    static bool oid_is(const ASN1_OBJECT* value,const char* text) {
        if (!value) return false;
        const Object expected(OBJ_txt2obj(text,1),ASN1_OBJECT_free);
        return expected && OBJ_cmp(value,expected.get()) == 0;
    }

    static std::optional<DerValue> indirect_data(const PKCS7& packet,const QssdUefiDigest& digest) {
        const auto* content = packet.d.sign->contents;
        if (!content || !oid_is(content->type,"1.3.6.1.4.1.311.2.1.4") ||
            !content->d.other || content->d.other->type != V_ASN1_SEQUENCE) return std::nullopt;
        const auto* sequence = content->d.other->value.sequence;
        if (!sequence || ASN1_STRING_length(sequence) <= 0) return std::nullopt;
        DerValue encoded{ASN1_STRING_get0_data(sequence),
                         static_cast<std::size_t>(ASN1_STRING_length(sequence))};
        auto fields = take_der(encoded,0x30);
        if (!fields || encoded.size) return std::nullopt;
        const auto signed_bytes = *fields;
        auto image_attribute = take_der(*fields,0x30);
        if (!image_attribute || !fields->size) return std::nullopt;
        const auto type = take_der(*image_attribute,0x06);
        constexpr std::array<std::uint8_t,10> pe_image_data{
            0x2b,0x06,0x01,0x04,0x01,0x82,0x37,0x02,0x01,0x0f};
        if (!type || type->size != pe_image_data.size() ||
            !std::equal(pe_image_data.begin(),pe_image_data.end(),type->data)) return std::nullopt;

        const auto* cursor = fields->data;
        std::unique_ptr<X509_SIG,decltype(&X509_SIG_free)> digest_info(
            d2i_X509_SIG(nullptr,&cursor,static_cast<long>(fields->size)),X509_SIG_free);
        if (!digest_info || cursor != fields->data + fields->size) return std::nullopt;
        const X509_ALGOR* algorithm = nullptr;
        const ASN1_OCTET_STRING* claimed = nullptr;
        X509_SIG_get0(digest_info.get(),&algorithm,&claimed);
        if (!algorithm || OBJ_obj2nid(algorithm->algorithm) != NID_sha256 ||
            !claimed || ASN1_STRING_length(claimed) != static_cast<int>(digest.size()) ||
            !std::equal(digest.begin(),digest.end(),ASN1_STRING_get0_data(claimed))) return std::nullopt;
        return signed_bytes;
    }

    static bool unique_signed_attribute(const PKCS7_SIGNER_INFO& info,int nid) {
        const auto index = X509at_get_attr_by_NID(info.auth_attr,nid,-1);
        return index >= 0 && X509_ATTRIBUTE_count(X509at_get_attr(info.auth_attr,index)) == 1 &&
            X509at_get_attr_by_NID(info.auth_attr,nid,index) < 0;
    }

    static bool can_sign_code(X509* signer) {
        const auto flags = X509_get_extension_flags(signer);
        return !(flags & EXFLAG_INVALID) &&
            (!(flags & EXFLAG_KUSAGE) || (X509_get_key_usage(signer) & KU_DIGITAL_SIGNATURE)) &&
            (!(flags & EXFLAG_XKUSAGE) || (X509_get_extended_key_usage(signer) & XKU_CODE_SIGN));
    }

    static std::optional<bool> trusted_by(X509* signer,STACK_OF(X509)* chain,const Certificate& anchor,
                                          bool revocation) {
        Store store(X509_STORE_new(),X509_STORE_free);
        StoreContext context(X509_STORE_CTX_new(),X509_STORE_CTX_free);
        if (!store || !context || X509_STORE_add_cert(store.get(),anchor.get()) != 1 ||
            X509_STORE_CTX_init(context.get(),store.get(),signer,chain) != 1) return std::nullopt;
        auto* parameters = X509_STORE_CTX_get0_param(context.get());
        X509_VERIFY_PARAM_set_auth_level(parameters,revocation ? 0 : 2);
        // UEFI uses provisioned trust and revocation without an authenticated wall clock.
        if (X509_VERIFY_PARAM_set_flags(parameters,
            X509_V_FLAG_PARTIAL_CHAIN | X509_V_FLAG_NO_CHECK_TIME) != 1) return std::nullopt;
        const auto verified = X509_verify_cert(context.get());
        if (verified < 0) return std::nullopt;
        return verified == 1;
    }

    Result verify_signature(const std::uint8_t* data,std::size_t size,
                            const QssdUefiDigest& digest) const {
        // In addition to the outer alignment padding, some signers include padding in dwLength.
        constexpr std::size_t certificate_limit = 4 * 1024 * 1024;
        if (size > certificate_limit) return Result::unsupported;
        const auto* cursor = data;
        Signed packet(d2i_PKCS7(nullptr,&cursor,static_cast<long>(size)),PKCS7_free);
        if (!packet || data + size - cursor > 7 || !zeroes(cursor,data + size) ||
            !PKCS7_type_is_signed(packet.get()) || !packet->d.sign || PKCS7_get_detached(packet.get()))
            return Result::invalid_image;
        const auto content = indirect_data(*packet,digest);
        if (!content) return Result::invalid_image;
        const auto* infos = PKCS7_get_signer_info(packet.get());
        const auto count = sk_PKCS7_SIGNER_INFO_num(infos);
        if (count != 1) return Result::unsupported;
        auto* info = sk_PKCS7_SIGNER_INFO_value(infos,0);
        auto* chain = packet->d.sign->cert;
        if (!info || !chain || sk_X509_num(chain) <= 0 || sk_X509_num(chain) > 32 ||
            !unique_signed_attribute(*info,NID_pkcs9_contentType) ||
            !unique_signed_attribute(*info,NID_pkcs9_messageDigest)) return Result::invalid_image;
        const auto* content_type = PKCS7_get_signed_attribute(info,NID_pkcs9_contentType);
        if (!content_type || content_type->type != V_ASN1_OBJECT || !content_type->value.object ||
            OBJ_cmp(content_type->value.object,packet->d.sign->contents->type) != 0)
            return Result::invalid_image;
        const auto signing_digest = info->digest_alg ? OBJ_obj2nid(info->digest_alg->algorithm) : NID_undef;
        if (signing_digest != NID_sha256 && signing_digest != NID_sha384 && signing_digest != NID_sha512)
            return Result::unsupported;
        for (int i = 0; i < sk_X509_ATTRIBUTE_num(info->unauth_attr); ++i) {
            auto* attr = sk_X509_ATTRIBUTE_value(info->unauth_attr,i);
            if (oid_is(X509_ATTRIBUTE_get0_object(attr),"1.3.6.1.4.1.311.2.4.1"))
                return Result::unsupported;
        }
        auto* signer = PKCS7_cert_from_signer_info(packet.get(),info);
        if (!signer || !can_sign_code(signer)) return Result::invalid_image;
        // Verify the Authenticode signature over its exact sequence contents. Trust is
        // evaluated separately so only db/dbx, never the host CA store, determine policy.
        const Bio input(BIO_new_mem_buf(content->data,static_cast<int>(content->size)),BIO_free);
        if (!input || PKCS7_verify(packet.get(),nullptr,nullptr,input.get(),nullptr,
                                   PKCS7_BINARY | PKCS7_NOVERIFY) != 1) return Result::invalid_image;
        for (const auto& anchor : revoked_.certificates) {
            for (int i = 0; i < sk_X509_num(chain); ++i)
                if (X509_cmp(sk_X509_value(chain,i),anchor.get()) == 0) return Result::revoked;
            const auto blocked = trusted_by(signer,chain,anchor,true);
            if (!blocked) return Result::invalid_image;
            if (*blocked) return Result::revoked;
        }
        for (const auto& anchor : trusted_.certificates) {
            const auto trusted = trusted_by(signer,chain,anchor,false);
            if (!trusted) return Result::invalid_image;
            if (*trusted) return Result::allowed;
        }
        return Result::untrusted;
    }

    Database trusted_;
    Database revoked_;
#endif
};

} // namespace reverse_windows
