#ifndef SMATCHET_SECURE_RANDOM_H
#define SMATCHET_SECURE_RANDOM_H

#include <cstddef>
#include <string>

namespace smatchet {

/// `byteCount` bytes from the operating system's cryptographic generator, as lowercase hex (two characters per
/// byte). For tokens and names that nobody may predict.
std::string SecureRandomHex(std::size_t byteCount);

} // namespace smatchet

#endif // SMATCHET_SECURE_RANDOM_H
