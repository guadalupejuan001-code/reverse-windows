#include <cstdint>
#include <cstddef>
extern "C" std::uint64_t sum64(const std::uint8_t* p, std::size_t n){
  std::uint64_t h=1469598103934665603ULL;
  while(n--)h=(h^*p++)*1099511628211ULL;
  return h;
}
