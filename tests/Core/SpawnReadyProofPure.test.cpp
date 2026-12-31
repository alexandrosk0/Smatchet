// The proof a spawned instance gives its parent (SpawnReadyProofPure.h): the keyed hash itself against the
// published HMAC-SHA256 vectors, and what the proof depends on.

#include "SpawnReadyProofPure.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::spawn::HmacSha256Hex;
using smatchet::spawn::IsSpawnNonce;
using smatchet::spawn::IsSpawnReadyProof;
using smatchet::spawn::SpawnReadyProof;

TEST_CASE("HmacSha256Hex matches the RFC 4231 test vectors") {
    CHECK(HmacSha256Hex(std::string(20, '\x0b'), "Hi There") ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(HmacSha256Hex("Jefe", "what do ya want for nothing?") ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    CHECK(HmacSha256Hex(std::string(20, '\xaa'), std::string(50, '\xdd')) ==
          "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    // A key longer than one block is hashed first.
    CHECK(HmacSha256Hex(std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First") ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

TEST_CASE("spawn nonce: exactly 32 lowercase hex digits") {
    CHECK(IsSpawnNonce("0123456789abcdef0123456789abcdef"));
    CHECK_FALSE(IsSpawnNonce(""));
    CHECK_FALSE(IsSpawnNonce("0123456789abcdef0123456789abcde"));   // one short
    CHECK_FALSE(IsSpawnNonce("0123456789abcdef0123456789abcdef0")); // one long
    CHECK_FALSE(IsSpawnNonce("0123456789ABCDEF0123456789abcdef"));  // upper case
    CHECK_FALSE(IsSpawnNonce("0123456789abcdef0123456789abcdeg"));
    CHECK_FALSE(IsSpawnNonce(std::string("0123456789abcdef0123456789abcde\n")));
}

TEST_CASE("spawn proof: depends on the token, the nonce, the port and the connection, and exists only for valid ones") {
    const std::string token = "00112233445566778899aabbccddeeff";
    const std::string nonce = "0123456789abcdef0123456789abcdef";
    const std::string other = "fedcba9876543210fedcba9876543210";
    const std::string peer = "127.0.0.1";
    const std::string listen = "127.0.0.1";
    const std::string proof = SpawnReadyProof(token, nonce, listen, 8765, peer, 50000);
    REQUIRE(proof.size() == 64U);
    CHECK(proof == SpawnReadyProof(token, nonce, listen, 8765, peer, 50000));
    CHECK(proof != SpawnReadyProof(other, nonce, listen, 8765, peer, 50000));
    CHECK(proof != SpawnReadyProof(token, other, listen, 8765, peer, 50000));
    CHECK(proof != SpawnReadyProof(token, nonce, listen, 8766, peer, 50000));
    // An answer given on one connection does not verify on another.
    CHECK(proof != SpawnReadyProof(token, nonce, listen, 8765, peer, 50001));
    CHECK(proof != SpawnReadyProof(token, nonce, listen, 8765, "127.0.0.2", 50000));
    // Nor on a connection to another address of the same listener.
    CHECK(proof != SpawnReadyProof(token, nonce, "127.0.0.2", 8765, peer, 50000));
    CHECK(SpawnReadyProof(token, nonce, "", 8765, peer, 50000).empty());
    // The fields cannot run into each other.
    CHECK(SpawnReadyProof(token, nonce, listen, 876, peer, 50000) !=
          SpawnReadyProof(token, nonce, listen, 8765, peer, 50000));
    CHECK(SpawnReadyProof(token, nonce, listen, 8765, "127.0.0.1\n5", 50000).empty());

    CHECK(SpawnReadyProof("", nonce, listen, 8765, peer, 50000).empty());
    CHECK(SpawnReadyProof(token, "not-a-nonce", listen, 8765, peer, 50000).empty());
    CHECK(SpawnReadyProof(token, nonce, listen, 0, peer, 50000).empty());
    CHECK(SpawnReadyProof(token, nonce, listen, 65536, peer, 50000).empty());
    CHECK(SpawnReadyProof(token, nonce, listen, 8765, "", 50000).empty());
    CHECK(SpawnReadyProof(token, nonce, listen, 8765, std::string(65, '1'), 50000).empty());
    CHECK(SpawnReadyProof(token, nonce, listen, 8765, peer, 0).empty());
    CHECK(SpawnReadyProof(token, nonce, listen, 8765, peer, 65536).empty());

    CHECK(IsSpawnReadyProof(proof, token, nonce, listen, 8765, peer, 50000));
    CHECK_FALSE(IsSpawnReadyProof(proof, token, nonce, listen, 8766, peer, 50000));
    CHECK_FALSE(IsSpawnReadyProof(proof, token, nonce, listen, 8765, peer, 50001));
    CHECK_FALSE(IsSpawnReadyProof(proof, other, nonce, listen, 8765, peer, 50000));
    CHECK_FALSE(IsSpawnReadyProof(proof.substr(0, 63), token, nonce, listen, 8765, peer, 50000));
    CHECK_FALSE(IsSpawnReadyProof("", token, nonce, listen, 8765, peer, 50000));
    CHECK_FALSE(IsSpawnReadyProof("", "", nonce, listen, 8765, peer, 50000)); // no token: nothing verifies
    std::string flipped = proof;
    flipped[63] = flipped[63] == '0' ? '1' : '0';
    CHECK_FALSE(IsSpawnReadyProof(flipped, token, nonce, listen, 8765, peer, 50000));
}
