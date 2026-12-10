#include "sha256.hpp"
#include <stdexcept>
#include <string>

using raftdb::workflow::sha256;

static std::string hex(const std::array<std::uint8_t,32>& digest) {
 constexpr char digits[]="0123456789abcdef";
 std::string result;
 for (const auto byte : digest) { result+=digits[byte>>4]; result+=digits[byte&15]; }
 return result;
}

int main() {
 if (hex(sha256(""))!="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
  throw std::runtime_error("SHA-256 empty vector mismatch");
 if (hex(sha256("abc"))!="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
  throw std::runtime_error("SHA-256 abc vector mismatch");
 if (hex(sha256(std::string(1000000,'a')))!="cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0")
  throw std::runtime_error("SHA-256 million-byte vector mismatch");
}
