#include "qssd_uefi_variables.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
using Variables = reverse_windows::QssdUefiVariables;
using Bytes = std::vector<std::uint8_t>;
constexpr auto attributes = Variables::nonvolatile | Variables::boot | Variables::runtime;
const Variables::Key control{
    {0xbe,0x39,0x09,0xe2,0xd4,0x32,0xbe,0x41,0xa1,0x50,0x89,0x7f,0x85,0xd4,0x98,0x29},
    u"MemoryOverwriteRequestControl"
};
const Variables::Key lock{
    {0xcf,0x3c,0x98,0xbb,0x1d,0x15,0xe1,0x40,0xa0,0x7b,0x4a,0x17,0xbe,0x16,0x82,0x92},
    u"MemoryOverwriteRequestControlLock"
};
const Bytes fixture_key{1,2,3,4,5,6,7,8};
const Bytes different_key{1,2,3,4,5,6,7,9};

void need(bool condition,const char* detail) {
    if (!condition) throw std::runtime_error(detail);
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto name = (std::filesystem::temp_directory_path() / "prime-efi-mor-XXXXXX").string();
        need(::mkdtemp(name.data()),"temporary MOR directory");
        path = name;
    }
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path,ignored);
    }
};

bool contains(Variables& vars,const Variables::Key& key,std::uint8_t expected) {
    Variables::Value value{};
    return vars.read(key,true,value) == Variables::success &&
           value.attributes == attributes && value.data == Bytes{expected} && !value.auth;
}
} // namespace

int main() try {
    const Directory directory;
    const auto backing = directory.path / "variables.rqvd";
    {
        Variables scratch;
        scratch.begin_boot();
        Variables::Value value{};
        need(scratch.read(control,false,value) == Variables::missing &&
             scratch.set(control,attributes,{1},false) == Variables::unsupported,
             "MOR is available only with durable UEFI storage");
    }
    {
        Variables vars(backing);
        vars.begin_boot();
        need(contains(vars,control,0) && contains(vars,lock,0),"new MOR variables start unlocked");
        auto prior = Variables::Key{};
        unsigned found = 0;
        while (vars.next(prior,true,prior) == Variables::success)
            found += (prior.name == control.name || prior.name == lock.name);
        need(found == 2,"both MOR variables enumerate at runtime");
        need(vars.set(control,attributes | Variables::append,{1},false) == Variables::invalid &&
             vars.set(control,attributes,{1,2},false) == Variables::invalid &&
             vars.set(lock,attributes | Variables::append,{1},false) == Variables::invalid &&
             vars.set(lock,attributes,{2},false) == Variables::invalid,
             "MOR refuses unexpected attributes and lengths");
        need(vars.set(control,0,{},true) == Variables::protected_variable &&
             vars.set(lock,0,{},true) == Variables::protected_variable,
             "firmware MOR entries cannot be deleted");
        need(vars.set(control,attributes,{0xff},true) == Variables::success && contains(vars,control,0x11),
             "request persists and reserved bits remain clear");
        need(vars.set(lock,attributes,{1},true) == Variables::success && contains(vars,lock,1),
             "one-byte lock reports lock without key");
        need(vars.set(control,attributes,{0},true) == Variables::access_denied &&
             vars.set(control,0,{},true) == Variables::access_denied &&
             vars.set(lock,attributes,{0},true) == Variables::access_denied &&
             vars.set(lock,attributes,fixture_key,true) == Variables::access_denied &&
             contains(vars,control,0x11),
             "unkeyed lock prevents modification, deletion, and unlock");
    }
    {
        Variables vars(backing);
        vars.begin_boot();
        need(contains(vars,lock,0) && contains(vars,control,0x10),
             "reset completes the persisted request and preserves the autodetect setting");
        need(vars.set(lock,attributes,fixture_key,true) == Variables::success && contains(vars,lock,2),
             "keyed lock exposes a single state byte, not the key");
        need(vars.set(lock,attributes,{0},true) == Variables::access_denied &&
             vars.set(control,attributes,{0},true) == Variables::access_denied && contains(vars,lock,2),
             "changing control still requires a matching key");
        need(vars.set(lock,attributes,fixture_key,true) == Variables::success && contains(vars,lock,0) &&
             vars.set(control,attributes,{0},true) == Variables::success,
             "correct key unlocks the variable");
        need(vars.set(lock,attributes,fixture_key,true) == Variables::success &&
             vars.set(lock,attributes,different_key,true) == Variables::access_denied && contains(vars,lock,1) &&
             vars.set(lock,attributes,fixture_key,true) == Variables::access_denied,
             "wrong key locks out further attempts until reset");
        vars.begin_boot();
        need(contains(vars,lock,0) && contains(vars,control,0),"the next boot releases the lock state");
    }
    {
        reverse_windows::QssdDisk disk(backing);
        Bytes payload(4096);
        need(disk.read_bytes(0,payload.data(),payload.size()),"read persisted UEFI store");
        need(std::search(payload.begin(),payload.end(),fixture_key.begin(),fixture_key.end()) == payload.end(),
             "MOR credential is not written into the UEFI variable store");
    }
    std::cout << "UEFI_MOR_PASS attributes=1 durable=1 reserved_bits=1 lock=1 keyed=1 retry=1 reset=1\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
