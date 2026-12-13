// Consent sector in a newly generated test disk for the disposable Android AVD.
#include "qssd_disk.hpp"
int main(int argc,char** argv) {
    using reverse_windows::QssdDisk;
    if(argc!=2 || std::filesystem::exists(argv[1])) return 2;
    QssdDisk::create_bytes(argv[1],2000000000000ULL);
    QssdDisk disk(argv[1]);
    std::uint8_t marker[512]="PRIME-TEST-ONLY-b899b02e-15dc-4b72-9c7c-f918af32e1e7";
    return disk.write(0,1,marker) && disk.flush() ? 0 : 1;
}
