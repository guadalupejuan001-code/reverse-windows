#include "qssd_uefi_variables.hpp"

#include <ctime>
#include <iostream>
#include <stdexcept>

namespace {
using Variables = reverse_windows::QssdUefiVariables;
constexpr unsigned authenticated = 0x27;
constexpr Variables::Guid vendor{0xc3,0x98,0xd1,0xd2,0xf3,0x9c,0x41,0x6a,
                                  0x9e,0x27,0xe8,0x45,0xaf,0x5a,0x8b,0xac};
const Variables::Key key{vendor,u"PrimeVerifiedVariable"}, old_key{vendor,u"OrdinaryVariable"};

void need(bool condition,const char* detail) {
    if (!condition) throw std::runtime_error(detail);
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto name = (std::filesystem::temp_directory_path() / "prime-efi-auth-XXXXXX").string();
        need(::mkdtemp(name.data()),"temporary variable directory");
        path = name;
    }
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path,ignored);
    }
};

struct Signer {
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> secret;
    std::unique_ptr<X509,decltype(&X509_free)> certificate;

    explicit Signer(long serial)
        : secret(EVP_PKEY_Q_keygen(nullptr,nullptr,"RSA",2048),EVP_PKEY_free),
          certificate(X509_new(),X509_free) {
        auto* cert=certificate.get();
        need(secret && cert &&
             X509_set_version(cert,2)==1 && ASN1_INTEGER_set(X509_get_serialNumber(cert),serial)==1 &&
             X509_gmtime_adj(X509_getm_notBefore(cert),-60)!=nullptr &&
             X509_gmtime_adj(X509_getm_notAfter(cert),86400)!=nullptr &&
             X509_set_pubkey(cert,secret.get())==1,"create test certificate");
        auto* subject=X509_get_subject_name(cert);
        const unsigned char name[]="Prime test signer";
        need(subject && X509_NAME_add_entry_by_NID(subject,NID_commonName,MBSTRING_ASC,name,-1,-1,0)==1 &&
             X509_set_issuer_name(cert,subject)==1 && X509_sign(cert,secret.get(),EVP_sha256())>0,
             "sign test certificate");
    }
};

void put(std::vector<std::uint8_t>& out,std::uint64_t number,unsigned width) {
    for (unsigned i=0;i<width;++i) out.push_back(static_cast<std::uint8_t>(number >> (i*8)));
}

std::vector<std::uint8_t> packet(const Signer& signer,std::time_t seconds,std::string_view message,bool bare=false) {
    std::tm utc{};
    need(::gmtime_r(&seconds,&utc),"fixture UTC time");
    std::vector<std::uint8_t> timestamp;
    put(timestamp,utc.tm_year+1900,2);
    for (const auto field : {utc.tm_mon+1,utc.tm_mday,utc.tm_hour,utc.tm_min,utc.tm_sec})
        put(timestamp,field,1);
    put(timestamp,0,9);

    std::vector<std::uint8_t> signed_bytes;
    for (const auto unit : key.name) put(signed_bytes,unit,2);
    signed_bytes.insert(signed_bytes.end(),key.vendor.begin(),key.vendor.end());
    put(signed_bytes,authenticated,4);
    signed_bytes.insert(signed_bytes.end(),timestamp.begin(),timestamp.end());
    signed_bytes.insert(signed_bytes.end(),message.begin(),message.end());
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(
        BIO_new_mem_buf(signed_bytes.data(),static_cast<int>(signed_bytes.size())),BIO_free);
    constexpr auto flags=PKCS7_BINARY|PKCS7_DETACHED|PKCS7_NOATTR;
    std::unique_ptr<PKCS7,decltype(&PKCS7_free)> pkcs7(
        PKCS7_sign(signer.certificate.get(),signer.secret.get(),nullptr,bio.get(),flags),PKCS7_free);
    need(bool(pkcs7),"produce test PKCS#7");
    const auto size=bare ? i2d_PKCS7_SIGNED(pkcs7->d.sign,nullptr) : i2d_PKCS7(pkcs7.get(),nullptr);
    need(size>0,"encoded test signature length");
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(size));
    auto* cursor=encoded.data();
    need((bare ? i2d_PKCS7_SIGNED(pkcs7->d.sign,&cursor) : i2d_PKCS7(pkcs7.get(),&cursor))==size,
         "encode test signature");

    constexpr Variables::Guid cert_type{0x9d,0xd2,0xaf,0x4a,0xdf,0x68,0xee,0x49,
                                        0x8a,0xa9,0x34,0x7d,0x37,0x56,0x65,0xa7};
    auto update=timestamp;
    put(update,encoded.size()+24,4);
    put(update,0x0200,2);
    put(update,0x0ef1,2);
    update.insert(update.end(),cert_type.begin(),cert_type.end());
    update.insert(update.end(),encoded.begin(),encoded.end());
    update.insert(update.end(),message.begin(),message.end());
    return update;
}

bool contains(Variables& vars,const Variables::Key& variable,std::uint32_t attributes,std::string_view data) {
    Variables::Value value{};
    return vars.read(variable,true,value)==Variables::success && value.attributes==attributes &&
           std::string_view(reinterpret_cast<const char*>(value.data.data()),value.data.size())==data;
}
} // namespace

int main() try {
    const Directory directory;
    const auto backing=directory.path / "variables.rqvd";
    const Signer enrolled(1), foreign(2);
    const auto now=std::time(nullptr);
    const auto initial=packet(enrolled,now,"first");
    const auto update=packet(enrolled,now+1,"second",true);
    const auto other=packet(foreign,now+2,"foreign");
    const auto deletion=packet(enrolled,now+3,{});
    auto tampered=update;
    tampered.back()^=1;
    {
        Variables vars(backing);
        vars.begin_boot();
        need(vars.set(old_key,7,{'a'},false)==Variables::success,"write ordinary old-format variable");
    }
    {
        Variables vars(backing);
        vars.begin_boot();
        need(contains(vars,old_key,7,"a"),"old QSSD variable format reloads");
        need(vars.set(key,authenticated,initial,false)==Variables::success &&
             contains(vars,key,authenticated,"first"),"signed enrollment stores only the signed payload");
        need(vars.set(key,authenticated,initial,false)==Variables::security_violation,"timestamp replay is rejected");
        need(vars.set(key,7,{},false)==Variables::security_violation,"unsigned deletion is rejected");
        need(vars.set(key,authenticated,tampered,false)==Variables::security_violation,"tampered payload is rejected");
    }
    {
        Variables vars(backing);
        vars.begin_boot();
        need(contains(vars,old_key,7,"a") && contains(vars,key,authenticated,"first"),
             "NV migration keeps both classes of variable");
        need(vars.set(key,authenticated,initial,true)==Variables::security_violation,"replayed timestamp stays invalid on reopen");
        need(vars.set(key,authenticated,other,true)==Variables::security_violation,"different certificate with same CN is rejected");
        need(vars.set(key,authenticated,update,true)==Variables::success &&
             contains(vars,key,authenticated,"second"),"bare PKCS#7 signed update works at runtime");
        need(vars.set(key,authenticated,deletion,true)==Variables::success,"signed deletion succeeds");
    }
    Variables vars(backing);
    vars.begin_boot();
    Variables::Value value{};
    need(vars.read(key,true,value)==Variables::missing && contains(vars,old_key,7,"a"),"deletion persists independently");
    std::cout << "UEFI_AUTH2_PASS valid=1 bare=1 metadata=1 tamper=1 anchor=1 replay=1 durable=1 delete=1\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
