#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#if defined(PRIME_HAVE_OPENSSL)
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pkcs7.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#endif

namespace reverse_windows {

// Verification of EFI_VARIABLE_AUTHENTICATION_2 for private variables.
// Firmware-owned trust variables are handled by the platform's policy.
class QssdUefiAuth2 final {
 public:
    using Guid = std::array<std::uint8_t,16>;
    using Principal = std::array<std::uint8_t,32>;
    struct Update {
        std::uint64_t timestamp;
        Principal principal;
        std::size_t value_offset;
    };
    static constexpr bool supported =
#if defined(PRIME_HAVE_OPENSSL)
        true;
#else
        false;
#endif

    static std::optional<Update> verify(std::u16string_view name,const Guid& guid,std::uint32_t attributes,
                                        const std::vector<std::uint8_t>& data) {
#if defined(PRIME_HAVE_OPENSSL)
        struct ClearErrors { ~ClearErrors() { ERR_clear_error(); } } clear_errors;
        const auto packet = parse(data);
        if (!packet) return std::nullopt;
        auto p7 = decode(data.data()+descriptor_size,packet->cert_bytes);
        if (!p7 || !PKCS7_type_is_signed(p7.get()) || !p7->d.sign || !p7->d.sign->contents ||
            !PKCS7_get_detached(p7.get()) ||
            !PKCS7_type_is_data(p7->d.sign->contents)) return std::nullopt;
        const auto* infos = PKCS7_get_signer_info(p7.get());
        if (!infos || sk_PKCS7_SIGNER_INFO_num(infos) != 1) return std::nullopt;
        const auto* info = sk_PKCS7_SIGNER_INFO_value(infos,0);
        if (!info || !info->digest_alg || sk_X509_ATTRIBUTE_num(info->auth_attr) > 0 ||
            sk_X509_ATTRIBUTE_num(info->unauth_attr) > 0) return std::nullopt;
        const auto digest = OBJ_obj2nid(info->digest_alg->algorithm);
        if (digest != NID_sha256 && digest != NID_sha384 && digest != NID_sha512) return std::nullopt;
        const auto* certs = p7->d.sign->cert;
        if (!certs || sk_X509_num(certs) <= 0 || sk_X509_num(certs) > 16) return std::nullopt;
        Signers signers(PKCS7_get0_signers(p7.get(),nullptr,0),free_signer_stack);
        if (!signers || sk_X509_num(signers.get()) != 1) return std::nullopt;
        auto* signer = sk_X509_value(signers.get(),0);
        const auto root = verified_anchor(signer,p7->d.sign->cert,packet->signed_at);
        if (!root) return std::nullopt;

        // UEFI signs these exact little-endian bytes, with no UTF-16 terminator.
        std::vector<std::uint8_t> input;
        input.reserve(name.size()*2 + guid.size() + 4 + 16 + data.size()-packet->value_offset);
        for (const auto c : name) {
            input.push_back(static_cast<std::uint8_t>(c));
            input.push_back(static_cast<std::uint8_t>(c >> 8));
        }
        input.insert(input.end(),guid.begin(),guid.end());
        for (unsigned i=0;i<4;++i) input.push_back(static_cast<std::uint8_t>(attributes >> (i * 8)));
        input.insert(input.end(),data.begin(),data.begin()+16);
        input.insert(input.end(),data.begin()+packet->value_offset,data.end());
        Bio content(BIO_new_mem_buf(input.data(),static_cast<int>(input.size())),BIO_free);
        // Chain verification is performed separately with the firmware's verified anchor
        // above. PKCS7_verify then checks the signer's signature over the detached input.
        if (!content || PKCS7_verify(p7.get(),nullptr,nullptr,content.get(),nullptr,
                                     PKCS7_BINARY | PKCS7_NOVERIFY) != 1) return std::nullopt;
        const auto principal = fingerprint(signer,*root);
        if (!principal) return std::nullopt;
        return Update{packet->timestamp,*principal,packet->value_offset};
#else
        (void)name; (void)guid; (void)attributes; (void)data;
        return std::nullopt;
#endif
    }
 private:
#if defined(PRIME_HAVE_OPENSSL)
    using Signed = std::unique_ptr<PKCS7,decltype(&PKCS7_free)>;
    using Bio = std::unique_ptr<BIO,decltype(&BIO_free)>;
    using Signers = std::unique_ptr<STACK_OF(X509),void(*)(STACK_OF(X509)*)>;
    static void free_signer_stack(STACK_OF(X509)* stack) { sk_X509_free(stack); }
    static constexpr std::size_t descriptor_size=40;
    static constexpr Guid pkcs7_guid{0x9d,0xd2,0xaf,0x4a,0xdf,0x68,0xee,0x49,
                                     0x8a,0xa9,0x34,0x7d,0x37,0x56,0x65,0xa7};
    struct Packet { std::uint64_t timestamp; std::time_t signed_at; std::size_t cert_bytes,value_offset; };
    static std::uint32_t le(const std::uint8_t* p,unsigned n) {
        std::uint32_t value=0;
        for (unsigned i=0;i<n;++i) value |= std::uint32_t(p[i]) << (i*8);
        return value;
    }
    static std::uint64_t timestamp(const std::uint8_t* date) {
        const auto year=le(date,2), month=date[2]+0U, day=date[3]+0U;
        constexpr std::array<unsigned,12> days{31,28,31,30,31,30,31,31,30,31,30,31};
        if (year < 1900 || year > 9999 || month < 1 || month > 12 || day < 1 ||
            day > days[month-1]+(month==2 && year%4==0 && (year%100!=0 || year%400==0)) ||
            date[4] > 23 || date[5] > 59 || date[6] > 59 ||
            std::any_of(date+7,date+16,[](auto b){ return b != 0; })) return 0;
        return (((((std::uint64_t(year)*100+month)*100+day)*100+date[4])*100+date[5])*100+date[6]);
    }
    static std::optional<Packet> parse(const std::vector<std::uint8_t>& data) {
        if (data.size() < descriptor_size+1) return std::nullopt;
        const auto cert_size=le(data.data()+16,4);
        const auto stamp=timestamp(data.data());
        if (!stamp || cert_size<=24 || cert_size>data.size()-16 ||
            le(data.data()+20,2)!=0x0200 || le(data.data()+22,2)!=0x0ef1 ||
            !std::equal(pkcs7_guid.begin(),pkcs7_guid.end(),data.begin()+24)) return std::nullopt;
        std::tm date{};
        date.tm_year=static_cast<int>(le(data.data(),2))-1900;
        date.tm_mon=data[2]-1;
        date.tm_mday=data[3];
        date.tm_hour=data[4];
        date.tm_min=data[5];
        date.tm_sec=data[6];
        const auto signed_at=::timegm(&date);
        if (signed_at == std::time_t(-1)) return std::nullopt;
        return Packet{stamp,signed_at,cert_size-24,16+cert_size};
    }
    static Signed read_der(const std::uint8_t* data,std::size_t bytes) {
        const auto* cursor=data;
        Signed value(d2i_PKCS7(nullptr,&cursor,static_cast<long>(bytes)),PKCS7_free);
        if (cursor != data+bytes) value.reset();
        return value;
    }
    static void der_length(std::vector<std::uint8_t>& out,std::size_t len) {
        if (len < 128) {
            out.push_back(static_cast<std::uint8_t>(len));
            return;
        }
        std::array<std::uint8_t,sizeof(len)> bytes{};
        auto cursor=bytes.end();
        for (;len;len>>=8) *--cursor=static_cast<std::uint8_t>(len);
        out.push_back(static_cast<std::uint8_t>(0x80 | (bytes.end()-cursor)));
        out.insert(out.end(),cursor,bytes.end());
    }
    static Signed decode(const std::uint8_t* data,std::size_t len) {
        auto value=read_der(data,len);
        if (value) return value;
        ERR_clear_error();
        // The firmware format also permits a bare SignedData without ContentInfo.
        std::vector<std::uint8_t> content{0x06,9,0x2a,0x86,0x48,0x86,0xf7,0x0d,1,7,2,0xa0};
        der_length(content,len);
        std::vector<std::uint8_t> wrapped{0x30};
        der_length(wrapped,content.size()+len);
        wrapped.insert(wrapped.end(),content.begin(),content.end());
        wrapped.insert(wrapped.end(),data,data+len);
        return read_der(wrapped.data(),wrapped.size());
    }
    static bool has_parent(X509* certificate,STACK_OF(X509)* chain) {
        for (int i=0;i<sk_X509_num(chain);++i) {
            auto* issuer=sk_X509_value(chain,i);
            if (X509_cmp(issuer,certificate) == 0 || X509_check_issued(issuer,certificate) != X509_V_OK) continue;
            auto* issuer_key=X509_get0_pubkey(issuer);
            if (issuer_key && X509_verify(certificate,issuer_key) == 1) return true;
        }
        return false;
    }
    static std::optional<X509*> verified_anchor(X509* signer,STACK_OF(X509)* chain,std::time_t signed_at) {
        X509* anchor=nullptr;
        const auto count=sk_X509_num(chain);
        for (int i=0;i<count;++i) {
            auto* candidate=sk_X509_value(chain,i);
            // UEFI private variables pin the highest issuer included by the signer.
            // That explicit anchor can be a CA below a public root.
            if (has_parent(candidate,chain)) continue;
            std::unique_ptr<X509_STORE,decltype(&X509_STORE_free)> store(X509_STORE_new(),X509_STORE_free);
            std::unique_ptr<X509_STORE_CTX,decltype(&X509_STORE_CTX_free)> context(X509_STORE_CTX_new(),X509_STORE_CTX_free);
            if (!store || !context || X509_STORE_add_cert(store.get(),candidate)!=1 ||
                X509_STORE_CTX_init(context.get(),store.get(),signer,chain)!=1) return std::nullopt;
            auto* params=X509_STORE_CTX_get0_param(context.get());
            X509_VERIFY_PARAM_set_auth_level(params,2);
            // Evaluate the chain at the timestamp covered by the signature.
            // The variable store separately enforces that updates move time forward.
            X509_VERIFY_PARAM_set_time(params,signed_at);
            if (X509_VERIFY_PARAM_set_flags(params,X509_V_FLAG_PARTIAL_CHAIN) != 1) return std::nullopt;
            if (X509_verify_cert(context.get()) != 1) continue;
            if (anchor && X509_cmp(anchor,candidate) != 0) return std::nullopt;
            anchor=candidate;
        }
        return anchor ? std::optional<X509*>(anchor) : std::nullopt;
    }
    static std::optional<Principal> fingerprint(X509* signer,X509* anchor) {
        const auto* subject=X509_get_subject_name(signer);
        const auto index=X509_NAME_get_index_by_NID(subject,NID_commonName,-1);
        if (index < 0 || X509_NAME_get_index_by_NID(subject,NID_commonName,index) >= 0) return std::nullopt;
        const auto* name=X509_NAME_ENTRY_get_data(X509_NAME_get_entry(subject,index));
        const auto name_bytes=ASN1_STRING_length(name);
        const auto tbs_bytes=i2d_re_X509_tbs(anchor,nullptr);
        if (name_bytes <= 0 || name_bytes > 1024 || tbs_bytes <= 0) return std::nullopt;
        std::vector<std::uint8_t> cert(static_cast<std::size_t>(tbs_bytes));
        auto* cert_data=cert.data();
        if (i2d_re_X509_tbs(anchor,&cert_data) != tbs_bytes) return std::nullopt;
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        const std::array<std::uint8_t,2> name_size{std::uint8_t(name_bytes),std::uint8_t(name_bytes >> 8)};
        Principal result{};
        unsigned length=0;
        if (!hash || EVP_DigestInit_ex(hash.get(),EVP_sha256(),nullptr)!=1 ||
            EVP_DigestUpdate(hash.get(),name_size.data(),name_size.size())!=1 ||
            EVP_DigestUpdate(hash.get(),ASN1_STRING_get0_data(name),name_bytes)!=1 ||
            EVP_DigestUpdate(hash.get(),cert.data(),cert.size())!=1 ||
            EVP_DigestFinal_ex(hash.get(),result.data(),&length)!=1 || length!=result.size()) return std::nullopt;
        return result;
    }
#endif
};

} // namespace reverse_windows
