#include "qssd_uefi_secure_boot.hpp"

#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {

using Policy = reverse_windows::QssdUefiSecureBoot;
using Bytes = Policy::Bytes;
using Digest = reverse_windows::QssdUefiDigest;
using Result = Policy::Result;
using Certificate = std::unique_ptr<X509,decltype(&X509_free)>;
using Key = std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;

void need(bool yes,const char* message) {
    if (!yes) throw std::runtime_error(message);
}

void little_endian(Bytes& bytes,std::size_t at,std::uint32_t value,unsigned count) {
    for (unsigned i = 0; i < count; ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

constexpr unsigned certificate_entry = 0x98 + 112 + 4 * 8;

Bytes pe_fixture() {
    Bytes image(1024);
    little_endian(image,0,0x5a4d,2);
    little_endian(image,0x3c,0x80,4);
    little_endian(image,0x80,0x4550,4);
    little_endian(image,0x84,0x8664,2);
    little_endian(image,0x86,1,2);
    little_endian(image,0x94,0xf0,2);
    little_endian(image,0x98,0x20b,2);
    little_endian(image,0x98 + 16,0x1000,4);
    little_endian(image,0x98 + 32,4096,4);
    little_endian(image,0x98 + 36,512,4);
    little_endian(image,0x98 + 56,8192,4);
    little_endian(image,0x98 + 60,512,4);
    little_endian(image,0x98 + 68,10,2);
    little_endian(image,0x98 + 108,16,4);
    const auto section = 0x98 + 0xf0;
    std::memcpy(image.data() + section,".text",5);
    little_endian(image,section + 8,512,4);
    little_endian(image,section + 12,4096,4);
    little_endian(image,section + 16,512,4);
    little_endian(image,section + 20,512,4);
    little_endian(image,section + 36,0x60000020,4);
    image[512] = 0xc3;
    return image;
}

void extension(X509* certificate,int nid,const char* value) {
    std::unique_ptr<X509_EXTENSION,decltype(&X509_EXTENSION_free)> added(
        X509V3_EXT_conf_nid(nullptr,nullptr,nid,value),X509_EXTENSION_free);
    need(added && X509_add_ext(certificate,added.get(),-1) == 1,"fixture extension");
}

Certificate make_certificate(EVP_PKEY* key,int serial_number,const char* name,const char* purpose) {
    Certificate certificate(X509_new(),X509_free);
    need(certificate && X509_set_version(certificate.get(),2) == 1 &&
        ASN1_INTEGER_set(X509_get_serialNumber(certificate.get()),serial_number) == 1 &&
        X509_gmtime_adj(X509_getm_notBefore(certificate.get()),0) &&
        X509_gmtime_adj(X509_getm_notAfter(certificate.get()),86400) &&
        X509_set_pubkey(certificate.get(),key) == 1,"fixture key");
    auto* subject = X509_get_subject_name(certificate.get());
    need(X509_NAME_add_entry_by_txt(subject,"CN",MBSTRING_ASC,
             reinterpret_cast<const unsigned char*>(name),-1,-1,0) == 1 &&
         X509_set_issuer_name(certificate.get(),subject) == 1,"fixture name");
    extension(certificate.get(),NID_key_usage,"critical,digitalSignature");
    extension(certificate.get(),NID_ext_key_usage,purpose);
    need(X509_sign(certificate.get(),key,EVP_sha256()) > 0,"fixture certificate sign");
    return certificate;
}

Bytes certificate_bytes(X509* cert) {
    const auto size = i2d_X509(cert,nullptr);
    need(size > 0,"fixture DER size");
    Bytes bytes(static_cast<std::size_t>(size));
    auto* cursor = bytes.data();
    need(i2d_X509(cert,&cursor) == size,"fixture DER certificate");
    return bytes;
}

Bytes make_signed_image(Bytes image,const Digest& digest,X509* cert,EVP_PKEY* key) {
    Bytes content{
        0x30,0x41,                       // SpcIndirectDataContent sequence.
        0x30,0x0c,0x06,0x0a,             // SpcPeImageData attribute type.
        0x2b,0x06,0x01,0x04,0x01,0x82,0x37,0x02,0x01,0x0f,
        0x30,0x31,0x30,0x0d,0x06,0x09,   // DigestInfo, SHA-256.
        0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x01,0x05,0x00,0x04,0x20};
    content.insert(content.end(),digest.begin(),digest.end());
    constexpr const char* content_oid = "1.3.6.1.4.1.311.2.1.4";
    std::unique_ptr<PKCS7,decltype(&PKCS7_free)> packet(
        PKCS7_sign(nullptr,nullptr,nullptr,nullptr,PKCS7_PARTIAL | PKCS7_BINARY),PKCS7_free);
    need(static_cast<bool>(packet),"fixture PKCS7");
    auto* signer = PKCS7_sign_add_signer(packet.get(),cert,key,EVP_sha256(),PKCS7_BINARY);
    need(signer && PKCS7_add_signed_attribute(signer,NID_pkcs9_contentType,V_ASN1_OBJECT,
        OBJ_txt2obj(content_oid,1)) == 1,"fixture signer");
    std::unique_ptr<BIO,decltype(&BIO_free)> input(BIO_new_mem_buf(content.data() + 2,
        static_cast<int>(content.size() - 2)),BIO_free);
    need(input && PKCS7_final(packet.get(),input.get(),PKCS7_BINARY) == 1,"fixture PKCS7 sign");
    std::unique_ptr<PKCS7,decltype(&PKCS7_free)> wrapped(PKCS7_new(),PKCS7_free);
    wrapped->type = OBJ_txt2obj(content_oid,1);
    wrapped->d.other = ASN1_TYPE_new();
    auto* sequence = ASN1_STRING_type_new(V_ASN1_SEQUENCE);
    need(wrapped->type && wrapped->d.other && sequence &&
        ASN1_STRING_set(sequence,content.data(),static_cast<int>(content.size())) == 1,"fixture PKCS7 content");
    ASN1_TYPE_set(wrapped->d.other,V_ASN1_SEQUENCE,sequence);
    need(PKCS7_set_content(packet.get(),wrapped.release()) == 1,"fixture wrap PKCS7 signed data");
    const auto packet_size = i2d_PKCS7(packet.get(),nullptr);
    need(packet_size > 0,"fixture PKCS7 size");
    const auto start = image.size();
    const auto record_size = static_cast<std::size_t>(packet_size) + 8;
    const auto rounded = (record_size + 7) & ~std::size_t(7);
    image.resize(start + rounded);
    little_endian(image,certificate_entry,start,4);
    little_endian(image,certificate_entry + 4,rounded,4);
    little_endian(image,start,record_size,4);
    little_endian(image,start + 4,0x0200,2);
    little_endian(image,start + 6,0x0002,2);
    auto* output = image.data() + start + 8;
    need(i2d_PKCS7(packet.get(),&output) == packet_size,"fixture PKCS7 serialize");
    return image;
}

Bytes signature_list(const Bytes& value,bool x509) {
    constexpr std::array<std::uint8_t,16> x509_guid{0xa1,0x59,0xc0,0xa5,0xe4,0x94,0xa7,0x4a,
                                                  0x87,0xb5,0xab,0x15,0x5c,0x2b,0xf0,0x72};
    constexpr std::array<std::uint8_t,16> sha256_guid{0x26,0x16,0xc4,0xc1,0x4c,0x50,0x92,0x40,
                                                    0xac,0xa9,0x41,0xf9,0x36,0x93,0x43,0x28};
    const auto& guid = x509 ? x509_guid : sha256_guid;
    Bytes bytes(44 + value.size());
    std::copy(guid.begin(),guid.end(),bytes.begin());
    little_endian(bytes,16,bytes.size(),4);
    little_endian(bytes,24,16 + value.size(),4);
    std::copy(value.begin(),value.end(),bytes.begin() + 44);
    return bytes;
}

Bytes make_profile(const Bytes& owner,const Bytes& db,const Bytes& dbx) {
    const std::array<Bytes,4> lists{owner,owner,db,dbx};
    Bytes profile{'R','W','S','E','C','0','0','1'};
    profile.resize(24);
    for (unsigned i = 0; i < lists.size(); ++i) {
        little_endian(profile,8 + i * 4,lists[i].size(),4);
        profile.insert(profile.end(),lists[i].begin(),lists[i].end());
    }
    return profile;
}

void tests() {
    Key key(EVP_RSA_gen(2048),EVP_PKEY_free);
    need(static_cast<bool>(key),"fixture key generation");
    const auto signer = make_certificate(key.get(),1,"Prime fixture code signer","codeSigning");
    const auto other = make_certificate(key.get(),2,"Prime fixture owner","codeSigning");
    const auto wrong_usage = make_certificate(key.get(),3,"Prime fixture server key","serverAuth");
    const auto owner = signature_list(certificate_bytes(other.get()),true);
    const auto signer_list = signature_list(certificate_bytes(signer.get()),true);
    const auto wrong_usage_list = signature_list(certificate_bytes(wrong_usage.get()),true);
    const auto unsigned_image = pe_fixture();
    const auto digest = reverse_windows::qssd_uefi_measure_pe(unsigned_image);
    need(digest.has_value(),"fixture PE digest");
    const auto matching_hash = signature_list(Bytes(digest->begin(),digest->end()),false);
    const auto unrelated_hash = signature_list(Bytes(32,0xfa),false);
    const auto signed_image = make_signed_image(unsigned_image,*digest,signer.get(),key.get());

    const auto bytes = make_profile(owner,signer_list,unrelated_hash);
    const auto trusted = Policy::parse(bytes);
    need(trusted && trusted->verify(signed_image) == Result::allowed,"db signer allowed");
    need(trusted->verify(unsigned_image) == Result::untrusted,"unsigned image denied");
    need(trusted->databases()[2] == signer_list,"exact variable bytes retained");

    const auto hash_policy = Policy::parse(make_profile(owner,matching_hash,unrelated_hash));
    need(hash_policy && hash_policy->verify(unsigned_image) == Result::allowed,"db image digest allowed");
    const auto unrelated_policy = Policy::parse(make_profile(owner,owner,unrelated_hash));
    need(unrelated_policy && unrelated_policy->verify(signed_image) == Result::untrusted,"untrusted signature rejected");

    const auto revoked_by_cert = Policy::parse(make_profile(owner,matching_hash,signer_list));
    need(revoked_by_cert && revoked_by_cert->verify(signed_image) == Result::revoked,"dbx signer overrides db hash");
    const auto revoked_by_hash = Policy::parse(make_profile(owner,signer_list,matching_hash));
    need(revoked_by_hash && revoked_by_hash->verify(signed_image) == Result::revoked,"dbx hash overrides db signer");
    const auto bad_usage_policy = Policy::parse(make_profile(owner,wrong_usage_list,unrelated_hash));
    need(bad_usage_policy && bad_usage_policy->verify(
        make_signed_image(unsigned_image,*digest,wrong_usage.get(),key.get())) == Result::invalid_image,
        "certificate without code signing usage denied");

    auto modified = signed_image;
    modified[512] ^= 1;
    need(trusted->verify(modified) == Result::invalid_image,"signed image modification denied");
    modified = signed_image;
    little_endian(modified,unsigned_image.size() + 6,0x0ef1,2);
    need(trusted->verify(modified) == Result::unsupported,"unsupported image certificate denied");
    modified = bytes;
    modified.push_back(0);
    need(!Policy::parse(modified),"profile trailing byte rejected");
    modified = bytes;
    little_endian(modified,24 + 24,0,4);
    need(!Policy::parse(modified),"invalid ESL entry size rejected");
    modified = unrelated_hash;
    modified[0] ^= 1;
    need(!Policy::parse(make_profile(owner,signer_list,modified)),"unknown revocation type rejected");
    need(!Policy::parse(make_profile(owner,signer_list,{})),"empty dbx rejected");
}

} // namespace

int main(int argc,char** argv) {
    try {
        tests();
        if (argc == 2) {
            std::ifstream file(argv[1],std::ios::binary);
            const Bytes bytes{std::istreambuf_iterator<char>(file),{}};
            need(Policy::parse(bytes).has_value(),"retained Secure Boot profile rejected");
        }
        std::cout << "QSSD_UEFI_SECURE_BOOT_PASS trusted=1 unsigned_denied=1 tamper_denied=1 "
                     "dbx_hash=1 dbx_certificate=1 image_hash=1 unsupported_denied=1 parsed_profile=" << (argc == 2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
