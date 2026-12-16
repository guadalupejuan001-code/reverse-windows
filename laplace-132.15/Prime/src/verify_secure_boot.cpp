#include "qssd_uefi_secure_boot.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using SecureBoot = reverse_windows::QssdUefiSecureBoot;

SecureBoot::Bytes read_file(const std::filesystem::path& path,std::size_t limit) {
    const auto size = std::filesystem::file_size(path);
    if (!size || size > limit) throw std::runtime_error("El tamaño del archivo está fuera de rango.");
    SecureBoot::Bytes data(static_cast<std::size_t>(size));
    std::ifstream stream(path,std::ios::binary);
    if (!stream.read(reinterpret_cast<char*>(data.data()),static_cast<std::streamsize>(size)) ||
        stream.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("No se pudo leer el archivo completo.");
    return data;
}
}

int main(int argc,char** argv) try {
    if (argc != 3) {
        std::cerr << "Uso: reverse_windows_verify_secure_boot PERFIL.rwsb IMAGEN.efi\n";
        return 2;
    }
    const auto policy = SecureBoot::parse(read_file(argv[1],SecureBoot::max_profile_bytes));
    if (!policy) throw std::runtime_error("Perfil de Secure Boot inválido.");
    switch (policy->verify(read_file(argv[2],32U << 20))) {
        case SecureBoot::Result::allowed: std::cout << "Imagen autorizada\n"; return 0;
        case SecureBoot::Result::invalid_image: std::cerr << "Imagen o firma inválida\n"; break;
        case SecureBoot::Result::revoked: std::cerr << "Imagen o certificado revocado\n"; break;
        case SecureBoot::Result::untrusted: std::cerr << "Imagen sin una autorización en db\n"; break;
        case SecureBoot::Result::unsupported: std::cerr << "Formato de firma sin soporte\n"; break;
    }
    return 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 2;
}
